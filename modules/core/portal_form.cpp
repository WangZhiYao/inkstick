#include "portal_form.h"

#include <cstddef>
#include <cstdint>
#include <utility>

#include "portal_json.h"

namespace {

int hexDigit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Decodes one application/x-www-form-urlencoded component ('+' -> space,
// %XX -> byte). Rejects malformed escapes and embedded NUL bytes (raw or
// percent-decoded).
bool decodeComponent(std::string_view raw, std::string &out)
{
    out.clear();
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        const char c = raw[i];
        if (c == '+') {
            out.push_back(' ');
            continue;
        }
        if (c == '%') {
            if (i + 2 >= raw.size()) return false;
            const int hi = hexDigit(raw[i + 1]);
            const int lo = hexDigit(raw[i + 2]);
            if (hi < 0 || lo < 0) return false;
            const char decoded = static_cast<char>((hi << 4) | lo);
            if (decoded == '\0') return false;
            out.push_back(decoded);
            i += 2;
            continue;
        }
        if (c == '\0') return false;  // raw NUL in the request body
        out.push_back(c);
    }
    return true;
}

// Length of a valid UTF-8 sequence starting at `i`, or 0 when invalid
// (overlong, surrogate, out of range or truncated).
size_t utf8SequenceLength(std::string_view text, size_t i)
{
    const auto byte = [&text](size_t at) -> unsigned char {
        return static_cast<unsigned char>(text[at]);
    };
    const unsigned char c0 = byte(i);
    if (c0 < 0x80) return 1;
    if (c0 >= 0xC2 && c0 <= 0xDF) {
        if (i + 1 >= text.size()) return 0;
        const unsigned char c1 = byte(i + 1);
        return (c1 >= 0x80 && c1 <= 0xBF) ? 2 : 0;
    }
    if (c0 >= 0xE0 && c0 <= 0xEF) {
        if (i + 2 >= text.size()) return 0;
        const unsigned char c1 = byte(i + 1);
        const unsigned char c2 = byte(i + 2);
        if (c2 < 0x80 || c2 > 0xBF) return 0;
        if (c0 == 0xE0) return (c1 >= 0xA0 && c1 <= 0xBF) ? 3 : 0;
        if (c0 == 0xED) return (c1 >= 0x80 && c1 <= 0x9F) ? 3 : 0;
        return (c1 >= 0x80 && c1 <= 0xBF) ? 3 : 0;
    }
    if (c0 >= 0xF0 && c0 <= 0xF4) {
        if (i + 3 >= text.size()) return 0;
        const unsigned char c1 = byte(i + 1);
        const unsigned char c2 = byte(i + 2);
        const unsigned char c3 = byte(i + 3);
        if (c2 < 0x80 || c2 > 0xBF || c3 < 0x80 || c3 > 0xBF) return 0;
        if (c0 == 0xF0) return (c1 >= 0x90 && c1 <= 0xBF) ? 4 : 0;
        if (c0 == 0xF4) return (c1 >= 0x80 && c1 <= 0x8F) ? 4 : 0;
        return (c1 >= 0x80 && c1 <= 0xBF) ? 4 : 0;
    }
    return 0;
}

void appendUnicodeEscape(std::string &out, unsigned char byte)
{
    static constexpr char kHex[] = "0123456789abcdef";
    out += "\\u00";
    out.push_back(kHex[(byte >> 4) & 0x0F]);
    out.push_back(kHex[byte & 0x0F]);
}

}  // namespace

namespace portal_form {

bool parse(std::string_view body, Fields &fields)
{
    fields.clear();
    if (body.empty()) return true;

    // Split on '&'. Empty segments are ignored (tolerated trailing '&', like
    // URLSearchParams); a field without '=' is a key with an empty value.
    // Keys and values are percent-decoded, so decoded '&'/'=' stay data.
    // Matching in find() is exact on the decoded key; duplicate keys are all
    // kept and find() returns the first occurrence (first wins).
    size_t start = 0;
    while (start <= body.size()) {
        const size_t amp = body.find('&', start);
        const size_t end = (amp == std::string_view::npos) ? body.size() : amp;
        const std::string_view segment = body.substr(start, end - start);
        if (!segment.empty()) {
            const size_t eq = segment.find('=');
            const std::string_view raw_key =
                (eq == std::string_view::npos) ? segment : segment.substr(0, eq);
            const std::string_view raw_value =
                (eq == std::string_view::npos) ? std::string_view() : segment.substr(eq + 1);
            std::string key;
            std::string value;
            if (!decodeComponent(raw_key, key) || !decodeComponent(raw_value, value)) {
                fields.clear();
                return false;
            }
            fields.emplace_back(std::move(key), std::move(value));
        }
        if (amp == std::string_view::npos) break;
        start = amp + 1;
    }
    return true;
}

bool find(const Fields &fields, std::string_view key, std::string &out)
{
    for (const auto &field : fields) {
        if (field.first == key) {
            out = field.second;
            return true;
        }
    }
    return false;
}

bool validSsid(const std::string &ssid)
{
    if (ssid.empty() || ssid.size() > 32) return false;
    return ssid.find('\0') == std::string::npos;
}

bool validPassword(const std::string &password)
{
    if (password.empty()) return true;  // open network
    if (password.size() < 8 || password.size() > 64) return false;
    return password.find('\0') == std::string::npos;
}

}  // namespace portal_form

namespace portal_json {

std::string escape(std::string_view text)
{
    std::string out;
    out.reserve(text.size() + 8);
    size_t i = 0;
    while (i < text.size()) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        switch (c) {
        case '"': out += "\\\""; ++i; continue;
        case '\\': out += "\\\\"; ++i; continue;
        case '\b': out += "\\b"; ++i; continue;
        case '\f': out += "\\f"; ++i; continue;
        case '\n': out += "\\n"; ++i; continue;
        case '\r': out += "\\r"; ++i; continue;
        case '\t': out += "\\t"; ++i; continue;
        default: break;
        }
        if (c < 0x20 || c == 0x7F) {
            appendUnicodeEscape(out, c);
            ++i;
            continue;
        }
        if (c < 0x80) {
            out.push_back(static_cast<char>(c));
            ++i;
            continue;
        }
        // Non-ASCII: keep valid UTF-8 intact (so a non-ASCII SSID selected from
        // /scan round-trips byte-for-byte); escape invalid bytes as \u00XX.
        const size_t seq_len = utf8SequenceLength(text, i);
        if (seq_len > 0) {
            out.append(text.data() + i, seq_len);
            i += seq_len;
        } else {
            appendUnicodeEscape(out, c);
            ++i;
        }
    }
    return out;
}

std::string status(const WifiInfo &info)
{
    std::string out = "{\"phase\":\"";
    out += wifi_phase_name(info.phase);
    out += "\",\"ap_active\":";
    out += info.ap_active ? "true" : "false";
    out += ",\"ap_ssid\":\"";
    out += escape(info.ap_ssid);
    out += "\",\"ssid\":\"";
    out += escape(info.ssid);
    out += "\",\"ip\":\"";
    out += escape(info.ip);
    out += "\",\"error\":\"";
    out += escape(info.error);
    out += "\"}";
    return out;
}

}  // namespace portal_json
