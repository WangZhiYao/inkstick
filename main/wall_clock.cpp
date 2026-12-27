#include "wall_clock.h"

#include <limits>

namespace {

constexpr int kFirstPlausibleYear = 2025;
constexpr int kLegacyDemoYear = 2026;
constexpr int kLegacyDemoLastDay = 7;
constexpr int kDayStartHour = 5;
constexpr int kDayEndHour = 18;  // exclusive: 18:00 is already night
constexpr int kArrivalHour = 23;
constexpr int kHoursPerDay = 24;
constexpr int kMinutesPerHour = 60;
constexpr int kMinutesPerDay = kHoursPerDay * kMinutesPerHour;
constexpr int64_t kMicrosPerMinute = 60LL * 1000000LL;
constexpr int64_t kMicrosPerMenuBucket =
    static_cast<int64_t>(wall_clock::kMenuRefreshMinutes) * kMicrosPerMinute;

bool isLeapYear(int year)
{
    return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

void advanceDay(int &year, int &month, int &day)
{
    ++day;
    if (day > wall_clock::daysInMonth(year, month)) {
        day = 1;
        ++month;
        if (month > 12) {
            month = 1;
            ++year;
        }
    }
}

void retreatDay(int &year, int &month, int &day)
{
    --day;
    if (day < 1) {
        --month;
        if (month < 1) {
            month = 12;
            --year;
        }
        day = wall_clock::daysInMonth(year, month);
    }
}

}  // namespace

namespace wall_clock {

int daysInMonth(int year, int month)
{
    switch (month) {
    case 1:
    case 3:
    case 5:
    case 7:
    case 8:
    case 10:
    case 12:
        return 31;
    case 4:
    case 6:
    case 9:
    case 11:
        return 30;
    case 2:
        return isLeapYear(year) ? 29 : 28;
    default:
        return 0;
    }
}

LocalTime toLocal(const RtcTime &utc, int offset_minutes)
{
    LocalTime local;
    local.year = utc.year;
    local.month = utc.month;
    local.day = utc.day;
    local.second = utc.second;

    int total_minutes = utc.hour * kMinutesPerHour + utc.minute + offset_minutes;
    int day_delta = 0;
    while (total_minutes >= kMinutesPerDay) {
        total_minutes -= kMinutesPerDay;
        ++day_delta;
    }
    while (total_minutes < 0) {
        total_minutes += kMinutesPerDay;
        --day_delta;
    }
    while (day_delta > 0) {
        advanceDay(local.year, local.month, local.day);
        --day_delta;
    }
    while (day_delta < 0) {
        retreatDay(local.year, local.month, local.day);
        ++day_delta;
    }
    local.hour = total_minutes / kMinutesPerHour;
    local.minute = total_minutes % kMinutesPerHour;
    return local;
}

int weekdayIndex(int year, int month, int day)
{
    // Sakamoto's algorithm, 0 = Sunday. Only called with valid dates; reject
    // anything outside the Gregorian calendar defensively.
    if (month < 1 || month > 12 || day < 1 || day > daysInMonth(year, month)) {
        return 0;
    }
    static constexpr int kMonthTable[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    int y = year;
    if (month < 3) {
        --y;
    }
    const int w = (y + y / 4 - y / 100 + y / 400 + kMonthTable[month - 1] + day) % 7;
    return w < 0 ? w + 7 : w;
}

int dayOfYear(int year, int month, int day)
{
    if (month < 1 || month > 12 || day < 1 || day > daysInMonth(year, month)) {
        return 0;
    }
    int total = day;
    for (int m = 1; m < month; ++m) {
        total += daysInMonth(year, m);
    }
    return total;
}

int isoWeekNumber(int year, int month, int day)
{
    if (month < 1 || month > 12 || day < 1 || day > daysInMonth(year, month)) {
        return 0;
    }
    const int doy = dayOfYear(year, month, day);
    const int sunday_based = weekdayIndex(year, month, day);
    const int iso_weekday = sunday_based == 0 ? 7 : sunday_based;
    // The ISO week belongs to the year containing its Thursday.
    int thursday_doy = doy + (4 - iso_weekday);
    if (thursday_doy < 1) {
        thursday_doy += (isLeapYear(year - 1) ? 366 : 365);
    } else if (thursday_doy > (isLeapYear(year) ? 366 : 365)) {
        thursday_doy -= (isLeapYear(year) ? 366 : 365);
    }
    return (thursday_doy - 1) / 7 + 1;
}

const char *weekdayNameUpper(int weekday_index)
{
    static constexpr const char *kNames[7] = {
        "SUNDAY", "MONDAY", "TUESDAY", "WEDNESDAY", "THURSDAY", "FRIDAY", "SATURDAY",
    };
    if (weekday_index < 0 || weekday_index > 6) return "?";
    return kNames[weekday_index];
}

bool isSentinelTime(const RtcTime &utc)
{
    return utc.year < kFirstPlausibleYear;
}

bool isLegacyDemoWindow(const RtcTime &utc)
{
    return utc.year == kLegacyDemoYear && utc.month == 1 && utc.day >= 1 &&
           utc.day <= kLegacyDemoLastDay;
}

bool arrivalUnlocked(const LocalTime &local, bool valid)
{
    return valid && local.hour == kArrivalHour;
}

int deckStartHour(const LocalTime &local, bool valid)
{
    if (!valid || local.hour < 0 || local.hour >= kHoursPerDay) {
        return 0;
    }
    return local.hour;
}

bool powerOffIsDay(const LocalTime &local, bool valid)
{
    return valid && local.hour >= kDayStartHour && local.hour < kDayEndHour;
}

int menuRefreshKey(const LocalTime &local, bool valid, int64_t uptime_us)
{
    if (valid) {
        if (local.hour < 0 || local.hour >= kHoursPerDay || local.minute < 0 ||
            local.minute >= kMinutesPerHour) {
            return 0;
        }
        return (local.hour * kMinutesPerHour + local.minute) / kMenuRefreshMinutes;
    }

    // No trustworthy local time: repaint MENU on 5-minute uptime buckets so
    // battery/WiFi status still refreshes while the RTC is invalid.
    if (uptime_us <= 0) {
        return 0;
    }
    const int64_t bucket = uptime_us / kMicrosPerMenuBucket;
    if (bucket > std::numeric_limits<int>::max()) {
        return std::numeric_limits<int>::max();
    }
    return static_cast<int>(bucket);
}

int dashboardRefreshKey(const LocalTime &local, bool valid, int refresh_minutes,
                       int64_t uptime_us)
{
    int interval = refresh_minutes;
    if (interval <= 0) interval = kDefaultTimeRefreshMinutes;
    if (valid) {
        if (local.hour < 0 || local.hour >= kHoursPerDay || local.minute < 0 ||
            local.minute >= kMinutesPerHour) {
            return 0;
        }
        return (local.hour * kMinutesPerHour + local.minute) / interval;
    }
    if (uptime_us <= 0) return 0;
    const int64_t bucket_us = static_cast<int64_t>(interval) * kMicrosPerMinute;
    const int64_t bucket = uptime_us / bucket_us;
    if (bucket > std::numeric_limits<int>::max()) {
        return std::numeric_limits<int>::max();
    }
    return static_cast<int>(bucket);
}

ClockSnapshot makeSnapshot(const RtcTime &utc, bool read_ok, bool time_trusted,
                           int64_t uptime_us, bool sntp_synced, int offset_minutes)
{
    ClockSnapshot snapshot;
    snapshot.sntp_synced = sntp_synced;

    // Explicit validity: the RTC read must succeed, the value must not be the
    // far-past sentinel, and it must either be marked trusted (SNTP synced and
    // persisted in NVS) or lie outside the old 2026-01-01..07 demo window.
    const bool valid = read_ok && !isSentinelTime(utc) &&
                       (time_trusted || !isLegacyDemoWindow(utc));
    snapshot.valid = valid;

    if (read_ok) {
        // Retain the raw RTC value for diagnostics even when untrusted; when
        // the read itself failed there is no meaningful UTC value to expose.
        snapshot.utc = utc;
    }

    // Derived fields are safe defaults whenever the time is not valid, so
    // callers can render "--" and keep HOUR 24 locked / power-off night.
    snapshot.local = valid ? toLocal(utc, offset_minutes) : LocalTime{};
    snapshot.arrival_unlocked = arrivalUnlocked(snapshot.local, valid);
    snapshot.deck_start_hour = deckStartHour(snapshot.local, valid);
    snapshot.power_off_day = powerOffIsDay(snapshot.local, valid);
    snapshot.menu_refresh_key = menuRefreshKey(snapshot.local, valid, uptime_us);
    return snapshot;
}

}  // namespace wall_clock
