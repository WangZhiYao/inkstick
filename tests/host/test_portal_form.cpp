// Host tests for the pure form helpers kept from the old portal:
//   portal_form: application/x-www-form-urlencoded parser + validators
#include <cstdint>
#include <cstdio>
#include <sstream>
#include <string>
#include <vector>

#include "portal_form.h"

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

    if (g_failures == 0) {
        std::printf("PASS test_portal_form (%d checks)\n", g_checks);
        return 0;
    }
    std::printf("FAILED test_portal_form: %d/%d checks failed\n", g_failures, g_checks);
    return 1;
}
