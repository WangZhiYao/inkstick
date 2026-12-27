#include "time_settings.h"

#include <climits>
#include <cstdio>
#include <cstdlib>

namespace {

bool parseStrictInt(const std::string &text, int &out)
{
    if (text.empty()) return false;
    size_t i = 0;
    bool negative = false;
    if (text[i] == '+' || text[i] == '-') {
        negative = text[i] == '-';
        ++i;
    }
    if (i >= text.size()) return false;
    long long value = 0;
    for (; i < text.size(); ++i) {
        const char c = text[i];
        if (c < '0' || c > '9') return false;
        value = value * 10 + (c - '0');
        if (value > INT_MAX) return false;
    }
    out = static_cast<int>(negative ? -value : value);
    return true;
}

}  // namespace

namespace time_settings {

bool validOffset(int offset_minutes)
{
    if (offset_minutes < kMinUtcOffsetMinutes || offset_minutes > kMaxUtcOffsetMinutes) {
        return false;
    }
    return offset_minutes % kUtcOffsetStepMinutes == 0;
}

bool validRefresh(int refresh_minutes)
{
    for (int i = 0; i < kTimeRefreshOptionCount; ++i) {
        if (kTimeRefreshOptions[i] == refresh_minutes) return true;
    }
    return false;
}

bool validServer(const std::string &server, bool allow_empty)
{
    if (server.empty()) return allow_empty;
    if (server.size() > kMaxNtpServerBytes) return false;
    const auto is_alnum = [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
               (c >= 'A' && c <= 'Z');
    };
    if (!is_alnum(server.front())) return false;
    for (const char c : server) {
        if (is_alnum(c) || c == '.' || c == '-' || c == '_') continue;
        return false;
    }
    return true;
}

std::string trim(std::string_view text)
{
    size_t start = 0;
    size_t end = text.size();
    while (start < end) {
        const char c = text[start];
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') break;
        ++start;
    }
    while (end > start) {
        const char c = text[end - 1];
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') break;
        --end;
    }
    return std::string(text.substr(start, end - start));
}

bool validate(const TimeConfig &config, std::string &error)
{
    if (!validOffset(config.utc_offset_minutes)) {
        error = kTimeErrorOffset;
        return false;
    }
    if (!validServer(config.ntp_server1, false) ||
        !validServer(config.ntp_server2, true)) {
        error = kTimeErrorNtp;
        return false;
    }
    if (!validRefresh(config.refresh_minutes)) {
        error = kTimeErrorRefresh;
        return false;
    }
    error.clear();
    return true;
}

bool parseForm(const portal_form::Fields &fields, TimeConfig &out, std::string &error)
{
    TimeConfig parsed;
    std::string offset_text;
    std::string refresh_text;
    std::string ntp1;
    std::string ntp2;

    if (!portal_form::find(fields, "offset", offset_text)) {
        error = kTimeErrorOffset;
        return false;
    }
    offset_text = trim(offset_text);
    if (!parseStrictInt(offset_text, parsed.utc_offset_minutes) ||
        !validOffset(parsed.utc_offset_minutes)) {
        error = kTimeErrorOffset;
        return false;
    }

    if (!portal_form::find(fields, "ntp1", ntp1)) {
        error = kTimeErrorNtp;
        return false;
    }
    parsed.ntp_server1 = trim(ntp1);
    if (!validServer(parsed.ntp_server1, false)) {
        error = kTimeErrorNtp;
        return false;
    }

    if (portal_form::find(fields, "ntp2", ntp2)) {
        parsed.ntp_server2 = trim(ntp2);
    } else {
        parsed.ntp_server2.clear();
    }
    if (!validServer(parsed.ntp_server2, true)) {
        error = kTimeErrorNtp;
        return false;
    }

    if (!portal_form::find(fields, "refresh", refresh_text)) {
        error = kTimeErrorRefresh;
        return false;
    }
    refresh_text = trim(refresh_text);
    if (!parseStrictInt(refresh_text, parsed.refresh_minutes) ||
        !validRefresh(parsed.refresh_minutes)) {
        error = kTimeErrorRefresh;
        return false;
    }

    out = parsed;
    error.clear();
    return true;
}

std::string formatOffset(int offset_minutes)
{
    const bool negative = offset_minutes < 0;
    const int magnitude = negative ? -offset_minutes : offset_minutes;
    char buffer[24];
    std::snprintf(buffer, sizeof(buffer), "UTC%c%02d:%02d", negative ? '-' : '+',
                  magnitude / 60, magnitude % 60);
    return std::string(buffer);
}

std::string formatRefresh(int refresh_minutes)
{
    char buffer[24];
    std::snprintf(buffer, sizeof(buffer), "%d MIN", refresh_minutes);
    return std::string(buffer);
}

}  // namespace time_settings
