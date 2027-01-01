#include "lan_protocol.h"

#include <climits>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "wifi_types.h"

namespace {

constexpr char kHexLowerDigits[] = "0123456789abcdef";

void appendJsonEscaped(std::string &out, std::string_view value)
{
    out.push_back('"');
    for (const char raw : value) {
        const unsigned char c = static_cast<unsigned char>(raw);
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char escaped[8];
                std::snprintf(escaped, sizeof(escaped), "\\u%04x", c);
                out += escaped;
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    out.push_back('"');
}

int hexValue(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool isJsonWhitespace(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool isDigit(char c)
{
    return c >= '0' && c <= '9';
}

void appendUtf8(std::string &out, uint32_t code_point)
{
    if (code_point <= 0x7F) {
        out.push_back(static_cast<char>(code_point));
    } else if (code_point <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (code_point >> 6)));
        out.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
    } else if (code_point <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (code_point >> 12)));
        out.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (code_point >> 18)));
        out.push_back(static_cast<char>(0x80 | ((code_point >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
    }
}

// Small strict JSON reader for the time-config object. Unknown fields are
// validated as JSON and skipped; the four known fields must be present with the
// exact expected types (integer numbers or strings, no coercion).
class JsonParser {
public:
    explicit JsonParser(std::string_view text) : text_(text) {}

    void skipWs()
    {
        while (pos_ < text_.size() && isJsonWhitespace(text_[pos_])) ++pos_;
    }

    bool parseTimeConfigObject(TimeConfig &out, std::string &error)
    {
        error = kLanErrorInvalidRequest;
        if (!expect('{')) return false;
        skipWs();
        bool has_offset = false;
        bool has_ntp1 = false;
        bool has_ntp2 = false;
        bool has_refresh = false;
        long long offset = 0;
        long long refresh = 0;
        std::string ntp1;
        std::string ntp2;
        if (pos_ < text_.size() && text_[pos_] == '}') {
            ++pos_;
            skipWs();
            return false;  // missing all fields
        }
        for (;;) {
            skipWs();
            if (pos_ >= text_.size()) return false;
            std::string key;
            if (!parseString(key)) return false;
            if (!expect(':')) return false;
            if (key == "utc_offset_minutes") {
                if (has_offset || !parseInteger(offset)) return false;
                has_offset = true;
            } else if (key == "ntp_server1") {
                if (has_ntp1 || !parseString(ntp1)) return false;
                has_ntp1 = true;
            } else if (key == "ntp_server2") {
                if (has_ntp2 || !parseString(ntp2)) return false;
                has_ntp2 = true;
            } else if (key == "refresh_minutes") {
                if (has_refresh || !parseInteger(refresh)) return false;
                has_refresh = true;
            } else {
                if (!skipValue(0)) return false;
            }
            skipWs();
            if (pos_ >= text_.size()) return false;
            if (text_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (text_[pos_] == '}') {
                ++pos_;
                break;
            }
            return false;
        }
        skipWs();
        if (pos_ != text_.size()) return false;
        if (!has_offset || !has_ntp1 || !has_ntp2 || !has_refresh) return false;

        // Validation order matches time_settings::validate: offset -> NTP ->
        // refresh, so the first invalid field wins.
        if (offset < INT_MIN || offset > INT_MAX ||
            !time_settings::validOffset(static_cast<int>(offset))) {
            error = kTimeErrorOffset;
            return false;
        }
        if (!time_settings::validServer(ntp1, false) ||
            !time_settings::validServer(ntp2, true)) {
            error = kTimeErrorNtp;
            return false;
        }
        if (refresh < INT_MIN || refresh > INT_MAX ||
            !time_settings::validRefresh(static_cast<int>(refresh))) {
            error = kTimeErrorRefresh;
            return false;
        }
        TimeConfig parsed;
        parsed.utc_offset_minutes = static_cast<int>(offset);
        parsed.ntp_server1 = std::move(ntp1);
        parsed.ntp_server2 = std::move(ntp2);
        parsed.refresh_minutes = static_cast<int>(refresh);
        out = std::move(parsed);
        error.clear();
        return true;
    }

private:
    bool expect(char c)
    {
        skipWs();
        if (pos_ >= text_.size() || text_[pos_] != c) return false;
        ++pos_;
        return true;
    }

    bool parseHex4(uint32_t &out)
    {
        if (pos_ + 4 > text_.size()) return false;
        uint32_t value = 0;
        for (int i = 0; i < 4; ++i) {
            const int digit = hexValue(text_[pos_ + static_cast<size_t>(i)]);
            if (digit < 0) return false;
            value = (value << 4) | static_cast<uint32_t>(digit);
        }
        pos_ += 4;
        out = value;
        return true;
    }

    bool parseString(std::string &out)
    {
        out.clear();
        skipWs();
        if (pos_ >= text_.size() || text_[pos_] != '"') return false;
        ++pos_;
        while (pos_ < text_.size()) {
            const unsigned char c = static_cast<unsigned char>(text_[pos_++]);
            if (c == '"') return true;
            if (c == '\\') {
                if (pos_ >= text_.size()) return false;
                const char escape = text_[pos_++];
                switch (escape) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    uint32_t code_point = 0;
                    if (!parseHex4(code_point)) return false;
                    if (code_point >= 0xD800 && code_point <= 0xDBFF) {
                        if (pos_ + 2 > text_.size() || text_[pos_] != '\\' ||
                            text_[pos_ + 1] != 'u') {
                            return false;
                        }
                        pos_ += 2;
                        uint32_t low = 0;
                        if (!parseHex4(low) || low < 0xDC00 || low > 0xDFFF) return false;
                        code_point =
                            0x10000 + ((code_point - 0xD800) << 10) + (low - 0xDC00);
                    } else if (code_point >= 0xDC00 && code_point <= 0xDFFF) {
                        return false;
                    }
                    appendUtf8(out, code_point);
                    break;
                }
                default: return false;
                }
            } else if (c < 0x20) {
                return false;
            } else {
                out.push_back(static_cast<char>(c));
            }
        }
        return false;
    }

    bool parseInteger(long long &out)
    {
        skipWs();
        if (pos_ >= text_.size()) return false;
        bool negative = false;
        if (text_[pos_] == '-') {
            negative = true;
            ++pos_;
        }
        if (pos_ >= text_.size()) return false;
        const size_t digits_begin = pos_;
        if (text_[pos_] == '0') {
            ++pos_;
            if (pos_ < text_.size() && isDigit(text_[pos_])) return false;
        } else if (text_[pos_] >= '1' && text_[pos_] <= '9') {
            while (pos_ < text_.size() && isDigit(text_[pos_])) ++pos_;
        } else {
            return false;
        }
        // No fraction/exponent for integer fields; leave the character so the
        // caller's object grammar rejects it as INVALID REQUEST.
        if (pos_ < text_.size() &&
            (text_[pos_] == '.' || text_[pos_] == 'e' || text_[pos_] == 'E')) {
            return false;
        }
        unsigned long long magnitude = 0;
        for (size_t i = digits_begin; i < pos_; ++i) {
            const unsigned digit = static_cast<unsigned>(text_[i] - '0');
            if (magnitude > (static_cast<unsigned long long>(LLONG_MAX) - digit) / 10ULL) {
                return false;
            }
            magnitude = magnitude * 10ULL + digit;
        }
        if (negative) {
            if (magnitude > static_cast<unsigned long long>(LLONG_MAX) + 1ULL) return false;
            if (magnitude == static_cast<unsigned long long>(LLONG_MAX) + 1ULL) {
                out = LLONG_MIN;
            } else {
                out = -static_cast<long long>(magnitude);
            }
        } else {
            out = static_cast<long long>(magnitude);
        }
        return true;
    }

    bool skipNumber()
    {
        skipWs();
        if (pos_ >= text_.size()) return false;
        if (text_[pos_] == '-') ++pos_;
        if (pos_ >= text_.size()) return false;
        if (text_[pos_] == '0') {
            ++pos_;
            if (pos_ < text_.size() && isDigit(text_[pos_])) return false;
        } else if (text_[pos_] >= '1' && text_[pos_] <= '9') {
            while (pos_ < text_.size() && isDigit(text_[pos_])) ++pos_;
        } else {
            return false;
        }
        if (pos_ < text_.size() && text_[pos_] == '.') {
            ++pos_;
            if (pos_ >= text_.size() || !isDigit(text_[pos_])) return false;
            while (pos_ < text_.size() && isDigit(text_[pos_])) ++pos_;
        }
        if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) ++pos_;
            if (pos_ >= text_.size() || !isDigit(text_[pos_])) return false;
            while (pos_ < text_.size() && isDigit(text_[pos_])) ++pos_;
        }
        return true;
    }

    bool consumeLiteral(std::string_view literal)
    {
        if (pos_ + literal.size() > text_.size()) return false;
        if (text_.substr(pos_, literal.size()) != literal) return false;
        pos_ += literal.size();
        return true;
    }

    bool skipValue(int depth)
    {
        if (depth > 16) return false;
        skipWs();
        if (pos_ >= text_.size()) return false;
        const char c = text_[pos_];
        if (c == '"') {
            std::string ignored;
            return parseString(ignored);
        }
        if (c == '{') {
            ++pos_;
            skipWs();
            if (pos_ < text_.size() && text_[pos_] == '}') {
                ++pos_;
                return true;
            }
            for (;;) {
                std::string key;
                if (!parseString(key)) return false;
                if (!expect(':')) return false;
                if (!skipValue(depth + 1)) return false;
                skipWs();
                if (pos_ >= text_.size()) return false;
                if (text_[pos_] == ',') {
                    ++pos_;
                    continue;
                }
                if (text_[pos_] == '}') {
                    ++pos_;
                    return true;
                }
                return false;
            }
        }
        if (c == '[') {
            ++pos_;
            skipWs();
            if (pos_ < text_.size() && text_[pos_] == ']') {
                ++pos_;
                return true;
            }
            for (;;) {
                if (!skipValue(depth + 1)) return false;
                skipWs();
                if (pos_ >= text_.size()) return false;
                if (text_[pos_] == ',') {
                    ++pos_;
                    continue;
                }
                if (text_[pos_] == ']') {
                    ++pos_;
                    return true;
                }
                return false;
            }
        }
        if (c == '-' || isDigit(c)) return skipNumber();
        if (consumeLiteral("true")) return true;
        if (consumeLiteral("false")) return true;
        if (consumeLiteral("null")) return true;
        return false;
    }

    std::string_view text_;
    size_t pos_ = 0;
};

}  // namespace

std::string formatLanDeviceId(const uint8_t mac[6])
{
    std::string out = kDeviceIdPrefix;
    out.reserve(out.size() + 12);
    for (int i = 0; i < 6; ++i) {
        out.push_back(kHexLowerDigits[(mac[i] >> 4) & 0x0F]);
        out.push_back(kHexLowerDigits[mac[i] & 0x0F]);
    }
    return out;
}

std::string lanErrorJson(std::string_view error)
{
    std::string out = "{\"ok\":false,\"error\":";
    appendJsonEscaped(out, error);
    out.push_back('}');
    return out;
}

std::string lanStatusJson(const LanStatus &status)
{
    const LanObservation &observed = status.observed;
    std::string out;
    out.reserve(256);

    out += "{\"device_id\":";
    appendJsonEscaped(out, status.identity.device_id);
    out += ",\"model\":";
    appendJsonEscaped(
        out, status.identity.model.empty() ? std::string_view(kLanModel)
                                           : std::string_view(status.identity.model));
    out += ",\"fw\":";
    appendJsonEscaped(out, status.identity.fw);
    out += ",\"uptime_s\":";
    out += std::to_string(observed.uptime_s);

    out += ",\"wifi\":{\"connected\":";
    out += observed.wifi_connected ? "true" : "false";
    out += ",\"ssid\":";
    if (observed.ssid.empty()) {
        out += "null";
    } else {
        appendJsonEscaped(out, observed.ssid);
    }
    out += ",\"ip\":";
    if (!observed.wifi_connected || observed.ip.empty()) {
        out += "null";
    } else {
        appendJsonEscaped(out, observed.ip);
    }
    out += ",\"rssi\":";
    if (observed.wifi_connected && observed.rssi_ok) {
        out += std::to_string(observed.rssi);
    } else {
        out += "null";
    }

    out += "},\"battery\":{\"ok\":";
    out += observed.battery_ok ? "true" : "false";
    out += ",\"percent\":";
    if (observed.battery_ok && observed.battery_percent_ok) {
        out += std::to_string(observed.battery_percent);
    } else {
        out += "null";
    }
    out += ",\"charging\":";
    out += observed.charging ? "true" : "false";
    out += ",\"external_power\":";
    out += observed.external_power ? "true" : "false";
    out += "}}";
    return out;
}

std::string lanTimeConfigJson(const TimeConfig &config)
{
    std::string out;
    out.reserve(160);
    out += "{\"utc_offset_minutes\":";
    out += std::to_string(config.utc_offset_minutes);
    out += ",\"ntp_server1\":";
    appendJsonEscaped(out, config.ntp_server1);
    out += ",\"ntp_server2\":";
    appendJsonEscaped(out, config.ntp_server2);
    out += ",\"refresh_minutes\":";
    out += std::to_string(config.refresh_minutes);
    out.push_back('}');
    return out;
}

bool parseLanTimeConfigJson(std::string_view body, TimeConfig &out, std::string &error)
{
    if (body.size() > kLanMaxBodyBytes) {
        error = kLanErrorInvalidRequest;
        return false;
    }
    JsonParser parser(body);
    return parser.parseTimeConfigObject(out, error);
}

bool isValidLanToken(std::string_view token)
{
    if (token.size() != kLanTokenLength) return false;
    for (const char c : token) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

bool constantTimeEquals(std::string_view a, std::string_view b)
{
    const size_t max_len = a.size() > b.size() ? a.size() : b.size();
    size_t diff = a.size() ^ b.size();
    for (size_t i = 0; i < max_len; ++i) {
        const unsigned char ca = i < a.size() ? static_cast<unsigned char>(a[i]) : 0U;
        const unsigned char cb = i < b.size() ? static_cast<unsigned char>(b[i]) : 0U;
        diff |= static_cast<size_t>(ca ^ cb);
    }
    volatile size_t result = diff;
    return result == 0;
}

bool authorizeLanRequest(std::string_view presented, std::string_view stored)
{
    const bool presented_ok = isValidLanToken(presented);
    const bool stored_ok = isValidLanToken(stored);
    const bool equal = constantTimeEquals(presented, stored);
    return presented_ok && stored_ok && equal;
}

LanTokenCache::~LanTokenCache()
{
    clear();
}

void LanTokenCache::refresh(const std::string &token)
{
    std::lock_guard<std::mutex> lock(mutex_);
    for (char &c : token_) c = '\0';
    token_.clear();
    if (isValidLanToken(token)) {
        token_ = token;
    }
}

void LanTokenCache::clear()
{
    std::lock_guard<std::mutex> lock(mutex_);
    for (char &c : token_) c = '\0';
    token_.clear();
}

bool LanTokenCache::hasToken() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return !token_.empty();
}

bool LanTokenCache::authorize(std::string_view presented) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return authorizeLanRequest(presented, token_);
}

std::vector<LanTxtItem> buildLanTxt(const LanIdentity &identity)
{
    std::vector<LanTxtItem> items;
    items.reserve(4);
    items.push_back(LanTxtItem{"device_id", identity.device_id});
    items.push_back(LanTxtItem{"model", identity.model.empty() ? std::string(kLanModel)
                                                               : identity.model});
    items.push_back(LanTxtItem{"fw", identity.fw});
    items.push_back(LanTxtItem{"proto", std::string(kLanProto)});
    return items;
}
