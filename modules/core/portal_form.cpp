#include "portal_form.h"

#include <cstddef>
#include <cstdint>
#include <utility>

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
