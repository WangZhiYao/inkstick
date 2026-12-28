#pragma once

#include <string>
#include <string_view>

#include "portal_form.h"

// User-configurable clock/time-page settings shared by Clock (offset + NTP),
// the DASHBOARD page (offset + refresh interval) and the TIME portal form.
//
// The PCF8563 still stores UTC. `utc_offset_minutes` is a fixed UTC offset in
// 15-minute steps (no DST database on the device): e.g. UTC+08:00 = 480,
// UTC+05:30 = 330, UTC-05:00 = -300.

constexpr int kDefaultUtcOffsetMinutes = 8 * 60;
constexpr int kMinUtcOffsetMinutes = -12 * 60;
constexpr int kMaxUtcOffsetMinutes = 14 * 60;
constexpr int kUtcOffsetStepMinutes = 15;
constexpr int kDefaultTimeRefreshMinutes = 5;
constexpr int kMaxNtpServerBytes = 63;

// Refresh intervals offered by the TIME portal (minutes).
constexpr int kTimeRefreshOptions[] = {1, 5, 15, 30, 60};
constexpr int kTimeRefreshOptionCount =
    static_cast<int>(sizeof(kTimeRefreshOptions) / sizeof(kTimeRefreshOptions[0]));

// User-facing errors shared by the portal JSON and the device screen/log.
constexpr char kTimeErrorOffset[] = "INVALID TIMEZONE";
constexpr char kTimeErrorNtp[] = "INVALID NTP SERVER";
constexpr char kTimeErrorRefresh[] = "INVALID REFRESH";
constexpr char kTimeErrorSave[] = "SETTINGS NOT SAVED";
constexpr char kTimeErrorBusy[] = "SAVE IN PROGRESS";
constexpr char kTimeErrorPortalClosed[] = "PORTAL CLOSED";
constexpr char kTimeErrorPayloadTooLarge[] = "REQUEST TOO LARGE";
constexpr char kTimeErrorEmptyRequest[] = "EMPTY REQUEST";
constexpr char kTimeErrorIncompleteRequest[] = "INCOMPLETE REQUEST";
constexpr char kTimeErrorInvalidRequest[] = "INVALID REQUEST";

struct TimeConfig {
    int utc_offset_minutes = kDefaultUtcOffsetMinutes;
    std::string ntp_server1 = "pool.ntp.org";
    std::string ntp_server2 = "ntp.aliyun.com";
    int refresh_minutes = kDefaultTimeRefreshMinutes;

    bool operator==(const TimeConfig &other) const
    {
        return utc_offset_minutes == other.utc_offset_minutes &&
               ntp_server1 == other.ntp_server1 &&
               ntp_server2 == other.ntp_server2 &&
               refresh_minutes == other.refresh_minutes;
    }
    bool operator!=(const TimeConfig &other) const { return !(*this == other); }
};

namespace time_settings {

// True when the offset is a 15-minute multiple inside [-12:00, +14:00].
bool validOffset(int offset_minutes);
// True for one of kTimeRefreshOptions.
bool validRefresh(int refresh_minutes);
// ASCII hostname/IP literal: 1..63 bytes, starts with a letter/digit, then
// letters/digits/'.'/'-'/'_'. An empty string is allowed only for the optional
// secondary server.
bool validServer(const std::string &server, bool allow_empty);

// Trims ASCII whitespace at both ends.
std::string trim(std::string_view text);

// Validates a complete config and fills `error` with one of the kTimeError*
// strings on failure.
bool validate(const TimeConfig &config, std::string &error);

// Parses the TIME portal form (`offset`, `ntp1`, `ntp2`, `refresh`). Values
// are trimmed; invalid/missing fields return false with a kTimeError* string.
bool parseForm(const portal_form::Fields &fields, TimeConfig &out, std::string &error);

// "UTC+08:00" / "UTC-05:30" / "UTC+00:00".
std::string formatOffset(int offset_minutes);
// "5 MIN".
std::string formatRefresh(int refresh_minutes);

}  // namespace time_settings
