#pragma once

#include <cstdint>

#include "time_settings.h"

// Pure wall-clock logic shared by the ESP adapter and host tests.
//
// The PCF8563 stores UTC. Time validity is explicit: an RTC read must succeed
// and the value must either be marked trusted (SNTP synced / NVS flag) or be a
// plausible battery-backed date. Invalid RTCs are seeded with a far-past
// sentinel (2000-01-01) so an offline device can never drift into "valid".

struct RtcTime {
    int year = 0;
    int month = 0;
    int day = 0;
    int hour = 0;
    int minute = 0;
    int second = 0;
};

struct LocalTime {
    int year = 0;
    int month = 0;
    int day = 0;
    int hour = 0;
    int minute = 0;
    int second = 0;
};

struct ClockSnapshot {
    bool valid = false;
    RtcTime utc;
    LocalTime local;
    bool sntp_synced = false;
    bool arrival_unlocked = false;
    int deck_start_hour = 0;
    bool power_off_day = false;
    int menu_refresh_key = 0;
};

namespace wall_clock {

constexpr int kMenuRefreshMinutes = 5;
// Seeded when the RTC is invalid or holds the legacy 2026-01-01 demo epoch.
constexpr RtcTime kDemoEpoch{2000, 1, 1, 0, 0, 0};

int daysInMonth(int year, int month);
// Converts UTC to local using a fixed offset in minutes (15-minute offset
// granularity is supported, e.g. UTC+05:30).
LocalTime toLocal(const RtcTime &utc, int offset_minutes = kDefaultUtcOffsetMinutes);

// 0 = Sunday .. 6 = Saturday for a valid Gregorian date (month 1..12).
int weekdayIndex(int year, int month, int day);
const char *weekdayNameUpper(int weekday_index);
// 1..366 for a valid Gregorian date; 0 for an invalid date.
int dayOfYear(int year, int month, int day);
// ISO 8601 week number (1..53) for a valid Gregorian date; 0 for an invalid date.
int isoWeekNumber(int year, int month, int day);

// Year < 2025 is the far-past sentinel / an implausible date.
bool isSentinelTime(const RtcTime &utc);
// Old firmware seeded 2026-01-01 (and could run for days without SNTP).
// Treat Jan 1-7 2026 as legacy demo unless the trusted flag is set.
bool isLegacyDemoWindow(const RtcTime &utc);

bool arrivalUnlocked(const LocalTime &local, bool valid);
int deckStartHour(const LocalTime &local, bool valid);
bool powerOffIsDay(const LocalTime &local, bool valid);
// 5-minute bucket for MENU refresh; falls back to uptime buckets while the
// RTC is invalid so battery/WiFi status still repaints every 5 minutes.
int menuRefreshKey(const LocalTime &local, bool valid, int64_t uptime_us);
// Configurable DASHBOARD-page refresh bucket: local-minute bucket when time is
// valid, otherwise an uptime bucket of the same length.
int dashboardRefreshKey(const LocalTime &local, bool valid, int refresh_minutes,
                       int64_t uptime_us);

ClockSnapshot makeSnapshot(const RtcTime &utc, bool read_ok, bool time_trusted,
                           int64_t uptime_us, bool sntp_synced,
                           int offset_minutes = kDefaultUtcOffsetMinutes);

}  // namespace wall_clock
