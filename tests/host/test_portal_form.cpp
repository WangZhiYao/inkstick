// Host tests for the pure captive-portal wire helpers:
//   portal_form: application/x-www-form-urlencoded parser + validators
//   portal_json: /status JSON escaping/building
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <sstream>
#include <string>
#include <vector>

#include "portal_form.h"
#include "portal_json.h"
#include "wifi_types.h"

namespace {

int g_checks = 0;
int g_failures = 0;

std::string show(const std::string &value)
{
    std::string out = "\"";
    for (const unsigned char c : value) {
        if (c == '"') {
            out += "\\\"";
        } else if (c == '\\') {
            out += "\\\\";
        } else if (c >= 0x20 && c < 0x7F) {
            out.push_back(static_cast<char>(c));
        } else {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\x%02x", c);
            out += buf;
        }
    }
    out += "\"";
    return out;
}

template <typename T> std::string show(const T &value)
{
    std::ostringstream os;
    os << value;
    return os.str();
}

void check(bool ok, const char *expr, const char *file, int line)
{
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAIL %s:%d: %s\n", file, line, expr);
    }
}

template <typename A, typename B>
void checkEq(const A &a, const B &b, const char *expr_a, const char *expr_b,
             const char *file, int line)
{
    ++g_checks;
    if (!(a == b)) {
        ++g_failures;
        std::printf("FAIL %s:%d: %s == %s\n  got:  %s\n  want: %s\n", file, line, expr_a,
                    expr_b, show(a).c_str(), show(b).c_str());
    }
}

#define CHECK(expr) check((expr), #expr, __FILE__, __LINE__)
#define CHECK_EQ(a, b) checkEq((a), (b), #a, #b, __FILE__, __LINE__)

std::string repeat(char c, size_t n)
{
    return std::string(n, c);
}

std::string hexRepeat(const char *hex, size_t times)
{
    std::string out;
    for (size_t i = 0; i < times; ++i) out += hex;
    return out;
}

bool isHex(char c)
{
    return std::isxdigit(static_cast<unsigned char>(c)) != 0;
}

// Validates the content of a JSON string literal (without the outer quotes):
// no raw control/DEL/quote/backslash, only legal escapes, valid UTF-8 for
// non-ASCII bytes. Mirrors what JSON.parse would accept.
bool validJsonStringContent(const std::string &s)
{
    for (size_t i = 0; i < s.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x20 || c == 0x7F || c == '"') return false;
        if (c == '\\') {
            if (i + 1 >= s.size()) return false;
            const char esc = s[i + 1];
            if (esc == '"' || esc == '\\' || esc == '/' || esc == 'b' || esc == 'f' ||
                esc == 'n' || esc == 'r' || esc == 't') {
                ++i;
                continue;
            }
            if (esc == 'u') {
                if (i + 5 >= s.size()) return false;
                for (int k = 0; k < 4; ++k) {
                    if (!isHex(s[i + 2 + static_cast<size_t>(k)])) return false;
                }
                i += 5;
                continue;
            }
            return false;
        }
        if (c < 0x80) continue;
        // Multi-byte UTF-8: decode the length and verify continuations.
        size_t len = 0;
        if (c >= 0xC2 && c <= 0xDF) {
            len = 2;
        } else if (c >= 0xE0 && c <= 0xEF) {
            len = 3;
        } else if (c >= 0xF0 && c <= 0xF4) {
            len = 4;
        } else {
            return false;
        }
        if (i + len > s.size()) return false;
        for (size_t k = 1; k < len; ++k) {
            const unsigned char cc = static_cast<unsigned char>(s[i + k]);
            if (cc < 0x80 || cc > 0xBF) return false;
        }
        i += len - 1;
    }
    return true;
}

// ---------------------------------------------------------------- form parsing

void testParseBasics()
{
    portal_form::Fields fields;

    CHECK(portal_form::parse("", fields));
    CHECK(fields.empty());

    CHECK(portal_form::parse("ssid=Home&pass=secret123", fields));
    CHECK_EQ(fields.size(), static_cast<size_t>(2));
    std::string out = "untouched";
    CHECK(portal_form::find(fields, "ssid", out));
    CHECK_EQ(out, std::string("Home"));
    CHECK(portal_form::find(fields, "pass", out));
    CHECK_EQ(out, std::string("secret123"));
    // Missing key must not modify out.
    out = "keep";
    CHECK(!portal_form::find(fields, "passs", out));
    CHECK_EQ(out, std::string("keep"));
    CHECK(!portal_form::find(fields, "ssi", out));
}

void testExactKeys()
{
    portal_form::Fields fields;
    CHECK(portal_form::parse("xssid=EVIL&ssid=Home&my_pass=zzz&pass=12345678", fields));
    std::string out;
    CHECK(portal_form::find(fields, "ssid", out));
    CHECK_EQ(out, std::string("Home"));
    CHECK(portal_form::find(fields, "xssid", out));
    CHECK_EQ(out, std::string("EVIL"));
    CHECK(portal_form::find(fields, "pass", out));
    CHECK_EQ(out, std::string("12345678"));
    CHECK(portal_form::find(fields, "my_pass", out));
    CHECK_EQ(out, std::string("zzz"));
    // A field with no '=' is a key with an empty value.
    CHECK(portal_form::parse("ssid&pass=12345678", fields));
    CHECK(portal_form::find(fields, "ssid", out));
    CHECK_EQ(out, std::string(""));
    CHECK(portal_form::find(fields, "pass", out));
    CHECK_EQ(out, std::string("12345678"));
}

void testEmptyAndDuplicates()
{
    portal_form::Fields fields;
    CHECK(portal_form::parse("ssid=", fields));
    std::string out;
    CHECK(portal_form::find(fields, "ssid", out));
    CHECK_EQ(out, std::string(""));

    // Empty segments (trailing/leading/repeated '&') are tolerated.
    CHECK(portal_form::parse("&ssid=Home&&pass=12345678&", fields));
    CHECK_EQ(fields.size(), static_cast<size_t>(2));
    CHECK(portal_form::find(fields, "ssid", out));
    CHECK_EQ(out, std::string("Home"));

    // Duplicate keys: first wins (documented in portal_form.cpp).
    CHECK(portal_form::parse("ssid=First&ssid=Second&pass=a&pass=b", fields));
    CHECK_EQ(fields.size(), static_cast<size_t>(4));
    CHECK(portal_form::find(fields, "ssid", out));
    CHECK_EQ(out, std::string("First"));
    CHECK(portal_form::find(fields, "pass", out));
    CHECK_EQ(out, std::string("a"));
}

void testDecoding()
{
    portal_form::Fields fields;
    std::string out;

    CHECK(portal_form::parse("ssid=My+Net+5&pass=a+b%2Bc", fields));
    CHECK(portal_form::find(fields, "ssid", out));
    CHECK_EQ(out, std::string("My Net 5"));
    CHECK(portal_form::find(fields, "pass", out));
    CHECK_EQ(out, std::string("a b+c"));

    // Percent escapes (upper/lower hex) and decoded '&'/'=' stay data.
    CHECK(portal_form::parse("ssid=Home%20Net&pass=a%26b%3Dc%2fd", fields));
    CHECK(portal_form::find(fields, "ssid", out));
    CHECK_EQ(out, std::string("Home Net"));
    CHECK(portal_form::find(fields, "pass", out));
    CHECK_EQ(out, std::string("a&b=c/d"));

    // Keys are decoded too, and matching is exact on the decoded key.
    CHECK(portal_form::parse("ss%69d=Home&%78ssid=EVIL", fields));
    CHECK(portal_form::find(fields, "ssid", out));
    CHECK_EQ(out, std::string("Home"));
    CHECK(portal_form::find(fields, "xssid", out));
    CHECK_EQ(out, std::string("EVIL"));

    // '=' inside a value is data (split on the first '=' only).
    CHECK(portal_form::parse("pass=a=b=c", fields));
    CHECK(portal_form::find(fields, "pass", out));
    CHECK_EQ(out, std::string("a=b=c"));
}

void testMalformedRejected()
{
    portal_form::Fields fields;

    // Malformed percent escapes.
    CHECK(!portal_form::parse("ssid=%", fields));
    CHECK(fields.empty());
    CHECK(!portal_form::parse("ssid=%2", fields));
    CHECK(!portal_form::parse("ssid=%GG", fields));
    CHECK(!portal_form::parse("ssid=%2G", fields));
    CHECK(!portal_form::parse("ssid=Home%ZZ", fields));
    CHECK(!portal_form::parse("ss%ZZd=Home", fields));
    CHECK(!portal_form::parse("ssid=Home&pass=1234%", fields));

    // Embedded NUL: percent-decoded or raw in key/value.
    CHECK(!portal_form::parse("ssid=%00", fields));
    CHECK(!portal_form::parse("ssid=Home%00", fields));
    CHECK(!portal_form::parse("ssid=%00Home", fields));
    CHECK(!portal_form::parse("%00=Home", fields));
    CHECK(!portal_form::parse("ssid=Home&pass=1234%005678", fields));
    const std::string raw_nul("ssid=Home\0pass=12345678", 25);
    CHECK(!portal_form::parse(raw_nul, fields));
    CHECK(fields.empty());

    // A malformed body must not leave partial fields behind.
    CHECK(portal_form::parse("ssid=Home", fields));
    CHECK_EQ(fields.size(), static_cast<size_t>(1));
    CHECK(!portal_form::parse("ssid=Home&pass=%", fields));
    CHECK(fields.empty());
}

void testBoundaryValuesParse()
{
    portal_form::Fields fields;
    std::string out;

    // Full 32-byte SSID and 64-byte PSK survive parsing untouched.
    const std::string ssid32 = "ABCDEFGHIJKLMNOPQRSTUVWXYZ012345";  // 32
    const std::string pass64 = hexRepeat("0123456789abcdef", 4);    // 64
    const std::string body = "ssid=" + ssid32 + "&pass=" + pass64;
    CHECK(portal_form::parse(body, fields));
    CHECK(portal_form::find(fields, "ssid", out));
    CHECK_EQ(out, ssid32);
    CHECK(portal_form::find(fields, "pass", out));
    CHECK_EQ(out, pass64);
}

// ---------------------------------------------------------------- validators

void testValidators()
{
    CHECK(!portal_form::validSsid(""));
    CHECK(portal_form::validSsid("a"));
    CHECK(portal_form::validSsid("HomeNet"));
    CHECK(portal_form::validSsid(repeat('a', 32)));
    CHECK(!portal_form::validSsid(repeat('a', 33)));
    CHECK(!portal_form::validSsid(std::string("a\0b", 3)));
    CHECK(portal_form::validSsid(std::string(32, ' ')));  // spaces are valid bytes
    CHECK(portal_form::validSsid("My Net"));
    CHECK(portal_form::validSsid(std::string(30, 'x')));  // 30 bytes

    CHECK(portal_form::validPassword(""));  // open network
    CHECK(!portal_form::validPassword("1234567"));
    CHECK(portal_form::validPassword("12345678"));
    CHECK(portal_form::validPassword(repeat('p', 63)));
    CHECK(portal_form::validPassword(hexRepeat("0123456789abcdef", 4)));  // 64 hex PSK
    CHECK(portal_form::validPassword(repeat('x', 64)));  // 8..64 bytes per header
    CHECK(!portal_form::validPassword(repeat('p', 65)));
    CHECK(!portal_form::validPassword(std::string("12345678\0", 9)));
    CHECK(!portal_form::validPassword(std::string("1234\0" "5678", 9)));
}

// ---------------------------------------------------------------------- JSON

void testJsonEscape()
{
    CHECK_EQ(portal_json::escape(""), std::string(""));
    CHECK_EQ(portal_json::escape("plain 123"), std::string("plain 123"));
    CHECK_EQ(portal_json::escape("a\"b\\c"), std::string("a\\\"b\\\\c"));
    CHECK_EQ(portal_json::escape("\b\f\n\r\t"), std::string("\\b\\f\\n\\r\\t"));
    CHECK_EQ(portal_json::escape(std::string("\x01\x1f", 2)), std::string("\\u0001\\u001f"));
    CHECK_EQ(portal_json::escape(std::string("\x7f", 1)), std::string("\\u007f"));
    CHECK_EQ(portal_json::escape(std::string("\0", 1)), std::string("\\u0000"));

    // Valid UTF-8 passes through unchanged (so non-ASCII SSIDs round-trip).
    CHECK_EQ(portal_json::escape("caf\xc3\xa9"), std::string("caf\xc3\xa9"));
    CHECK_EQ(portal_json::escape("\xe4\xb8\xad\xe6\x96\x87"), std::string("\xe4\xb8\xad\xe6\x96\x87"));
    CHECK_EQ(portal_json::escape("\xf0\x9f\x98\x80"), std::string("\xf0\x9f\x98\x80"));

    // Invalid UTF-8 bytes are escaped individually as \u00XX.
    CHECK_EQ(portal_json::escape("\xff"), std::string("\\u00ff"));
    CHECK_EQ(portal_json::escape("\x80"), std::string("\\u0080"));
    CHECK_EQ(portal_json::escape("\xc0\xaf"), std::string("\\u00c0\\u00af"));  // overlong
    CHECK_EQ(portal_json::escape("\xed\xa0\x80"), std::string("\\u00ed\\u00a0\\u0080"));  // surrogate
    CHECK_EQ(portal_json::escape("\xf4\x90\x80\x80"),
             std::string("\\u00f4\\u0090\\u0080\\u0080"));  // > U+10FFFF
    CHECK_EQ(portal_json::escape("\xe4\xb8"), std::string("\\u00e4\\u00b8"));  // truncated

    // Every possible byte produces valid JSON string content, with no raw
    // control/DEL bytes or raw quotes.
    std::string all_bytes;
    for (int b = 0; b < 256; ++b) {
        const std::string one(1, static_cast<char>(b));
        const std::string escaped = portal_json::escape(one);
        CHECK(validJsonStringContent(escaped));
        all_bytes.push_back(static_cast<char>(b));
    }
    const std::string all_escaped = portal_json::escape(all_bytes);
    CHECK(validJsonStringContent(all_escaped));
    for (const unsigned char c : all_escaped) {
        CHECK(c >= 0x20 && c != 0x7F);
    }
}

void testStatusJson()
{
    WifiInfo info;
    CHECK_EQ(portal_json::status(info),
             std::string("{\"phase\":\"not_configured\",\"ap_active\":false,\"ap_ssid\":\"\","
                         "\"ssid\":\"\",\"ip\":\"\",\"error\":\"\"}"));

    info.phase = WifiPhase::Connected;
    info.ap_active = false;
    info.ssid = "HomeNet";
    info.ip = "192.168.1.42";
    CHECK_EQ(portal_json::status(info),
             std::string("{\"phase\":\"connected\",\"ap_active\":false,\"ap_ssid\":\"\","
                         "\"ssid\":\"HomeNet\",\"ip\":\"192.168.1.42\",\"error\":\"\"}"));

    // Failed keeps ap_ssid + attempted ssid + error (the portal shows error).
    WifiInfo failed;
    failed.phase = WifiPhase::Failed;
    failed.ap_active = true;
    failed.ap_ssid = "INKSTICK-99151C";
    failed.ssid = "Bad\"Net\\1";
    failed.error = kWifiErrorConnect;
    CHECK_EQ(portal_json::status(failed),
             std::string("{\"phase\":\"failed\",\"ap_active\":true,"
                         "\"ap_ssid\":\"INKSTICK-99151C\",\"ssid\":\"Bad\\\"Net\\\\1\","
                         "\"ip\":\"\",\"error\":\"COULD NOT CONNECT\"}"));

    // Control bytes and invalid UTF-8 in SSID/error still produce valid JSON.
    WifiInfo weird;
    weird.phase = WifiPhase::Failed;
    weird.ap_active = true;
    weird.ap_ssid = "INKSTICK-ABCDEF";
    weird.ssid = std::string("A\nB\x01\"\\\xff\xc3\xa9", 9);
    weird.error = std::string("E\t\x7f", 3);
    const std::string json = portal_json::status(weird);
    CHECK(json.find("\"ssid\":\"A\\nB\\u0001\\\"\\\\\\u00ff\xc3\xa9\"") != std::string::npos);
    CHECK(json.find("\"error\":\"E\\t\\u007f\"") != std::string::npos);

    // Extract every string literal from the JSON output and validate it.
    for (size_t i = 0; i < json.size(); ++i) {
        CHECK(static_cast<unsigned char>(json[i]) >= 0x20);
        if (json[i] != '"') continue;
        // Find the matching closing quote honoring escapes.
        const size_t start = i + 1;
        size_t j = start;
        while (j < json.size()) {
            if (json[j] == '\\') {
                j += 2;
                continue;
            }
            if (json[j] == '"') break;
            ++j;
        }
        CHECK(j < json.size());
        CHECK(validJsonStringContent(json.substr(start, j - start)));
        i = j;
    }
}

}  // namespace

int main()
{
    testParseBasics();
    testExactKeys();
    testEmptyAndDuplicates();
    testDecoding();
    testMalformedRejected();
    testBoundaryValuesParse();
    testValidators();
    testJsonEscape();
    testStatusJson();

    if (g_failures == 0) {
        std::printf("PASS test_portal_form (%d checks)\n", g_checks);
        return 0;
    }
    std::printf("FAILED test_portal_form: %d/%d checks failed\n", g_failures, g_checks);
    return 1;
}
