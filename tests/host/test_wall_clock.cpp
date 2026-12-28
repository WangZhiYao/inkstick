// Host tests for the pure wall-clock rules (no ESP-IDF dependencies).
//
// Build & run:
//   ZIG_GLOBAL_CACHE_DIR=/tmp/zig-cache ZIG_LOCAL_CACHE_DIR=/tmp/zig-cache
//   g++ -std=c++17 -Wall -Wextra -Werror -I main -I tests/host/stubs
//   tests/host/test_wall_clock.cpp modules/clock/wall_clock.cpp -o /tmp/test_wall_clock
//   && /tmp/test_wall_clock

#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>

#include "wall_clock.h"

namespace {

int g_checks = 0;
int g_failures = 0;

template <typename T, typename U>
void checkEq(const T &actual, const U &expected, const char *actual_expr,
             const char *expected_expr, int line)
{
    ++g_checks;
    if (!(actual == expected)) {
        ++g_failures;
        std::printf(
            "FAIL test_wall_clock.cpp:%d: %s == %s (actual %lld, expected %lld)\n",
            line, actual_expr, expected_expr, static_cast<long long>(actual),
            static_cast<long long>(expected));
    }
}

#define CHECK(expr)                                                            \
    do {                                                                       \
        ++g_checks;                                                            \
        if (!(expr)) {                                                         \
            ++g_failures;                                                      \
            std::printf("FAIL test_wall_clock.cpp:%d: %s\n", __LINE__, #expr); \
        }                                                                      \
    } while (0)

#define CHECK_EQ(actual, expected) \
    checkEq((actual), (expected), #actual, #expected, __LINE__)

RtcTime makeUtc(int year, int month, int day, int hour, int minute, int second = 0)
{
    return RtcTime{year, month, day, hour, minute, second};
}

LocalTime makeLocal(int year, int month, int day, int hour, int minute,
                    int second = 0)
{
    return LocalTime{year, month, day, hour, minute, second};
}

ClockSnapshot makeSnap(const RtcTime &utc, bool read_ok, bool trusted,
                       int64_t uptime_us, bool synced = false)
{
    return wall_clock::makeSnapshot(utc, read_ok, trusted, uptime_us, synced);
}

void expectLocal(const RtcTime &utc, const LocalTime &expected,
                 int offset_minutes = kDefaultUtcOffsetMinutes)
{
    const LocalTime got = wall_clock::toLocal(utc, offset_minutes);
    CHECK_EQ(got.year, expected.year);
    CHECK_EQ(got.month, expected.month);
    CHECK_EQ(got.day, expected.day);
    CHECK_EQ(got.hour, expected.hour);
    CHECK_EQ(got.minute, expected.minute);
    CHECK_EQ(got.second, expected.second);
}

void testConstantsAndDaysInMonth()
{
    CHECK_EQ(kDefaultUtcOffsetMinutes, 480);
    CHECK_EQ(wall_clock::kMenuRefreshMinutes, 5);
    CHECK_EQ(wall_clock::kDemoEpoch.year, 2000);
    CHECK_EQ(wall_clock::kDemoEpoch.month, 1);
    CHECK_EQ(wall_clock::kDemoEpoch.day, 1);
    CHECK_EQ(wall_clock::kDemoEpoch.hour, 0);
    CHECK_EQ(wall_clock::kDemoEpoch.minute, 0);
    CHECK_EQ(wall_clock::kDemoEpoch.second, 0);

    CHECK_EQ(wall_clock::daysInMonth(2026, 1), 31);
    CHECK_EQ(wall_clock::daysInMonth(2026, 2), 28);
    CHECK_EQ(wall_clock::daysInMonth(2024, 2), 29);
    CHECK_EQ(wall_clock::daysInMonth(2000, 2), 29);
    CHECK_EQ(wall_clock::daysInMonth(1900, 2), 28);
    CHECK_EQ(wall_clock::daysInMonth(2100, 2), 28);
    CHECK_EQ(wall_clock::daysInMonth(2400, 2), 29);
    CHECK_EQ(wall_clock::daysInMonth(2026, 3), 31);
    CHECK_EQ(wall_clock::daysInMonth(2026, 4), 30);
    CHECK_EQ(wall_clock::daysInMonth(2026, 5), 31);
    CHECK_EQ(wall_clock::daysInMonth(2026, 6), 30);
    CHECK_EQ(wall_clock::daysInMonth(2026, 7), 31);
    CHECK_EQ(wall_clock::daysInMonth(2026, 8), 31);
    CHECK_EQ(wall_clock::daysInMonth(2026, 9), 30);
    CHECK_EQ(wall_clock::daysInMonth(2026, 10), 31);
    CHECK_EQ(wall_clock::daysInMonth(2026, 11), 30);
    CHECK_EQ(wall_clock::daysInMonth(2026, 12), 31);
    CHECK_EQ(wall_clock::daysInMonth(2026, 0), 0);
    CHECK_EQ(wall_clock::daysInMonth(2026, 13), 0);
    CHECK_EQ(wall_clock::daysInMonth(2026, -1), 0);
}

void testToLocal()
{
    // Same day, simple +8 shift.
    expectLocal(makeUtc(2026, 12, 26, 7, 15, 30), makeLocal(2026, 12, 26, 15, 15, 30));

    // Day rollover (20:30 UTC -> 04:30 next day local).
    expectLocal(makeUtc(2026, 12, 26, 20, 30, 0), makeLocal(2026, 12, 27, 4, 30, 0));
    expectLocal(makeUtc(2026, 12, 26, 23, 59, 59), makeLocal(2026, 12, 27, 7, 59, 59));

    // Month rollover.
    expectLocal(makeUtc(2026, 1, 31, 18, 0, 0), makeLocal(2026, 2, 1, 2, 0, 0));

    // Year rollover.
    expectLocal(makeUtc(2026, 12, 31, 20, 0, 0), makeLocal(2027, 1, 1, 4, 0, 0));
    expectLocal(makeUtc(2026, 12, 31, 16, 0, 0), makeLocal(2027, 1, 1, 0, 0, 0));

    // Leap-year February.
    expectLocal(makeUtc(2024, 2, 28, 20, 0, 0), makeLocal(2024, 2, 29, 4, 0, 0));
    expectLocal(makeUtc(2024, 2, 29, 20, 0, 0), makeLocal(2024, 3, 1, 4, 0, 0));
    expectLocal(makeUtc(2025, 2, 28, 20, 0, 0), makeLocal(2025, 3, 1, 4, 0, 0));

    // Explicit offsets, including zero and a negative (west-of-UTC) offset.
    expectLocal(makeUtc(2026, 12, 26, 20, 0, 0), makeLocal(2026, 12, 26, 20, 0, 0), 0);
    expectLocal(makeUtc(2026, 12, 26, 20, 0, 0), makeLocal(2026, 12, 26, 23, 0, 0), 180);
    expectLocal(makeUtc(2026, 12, 26, 3, 0, 0), makeLocal(2026, 12, 25, 19, 0, 0), -480);

    // Half-hour offsets and minute-level rollovers.
    expectLocal(makeUtc(2026, 12, 26, 20, 0, 0), makeLocal(2026, 12, 27, 1, 30, 0), 330);
    expectLocal(makeUtc(2026, 12, 26, 2, 0, 0), makeLocal(2026, 12, 25, 21, 0, 0), -300);
    expectLocal(makeUtc(2026, 12, 26, 23, 45, 0), makeLocal(2026, 12, 27, 0, 0, 0), 15);
    expectLocal(makeUtc(2026, 12, 26, 0, 10, 0), makeLocal(2026, 12, 25, 23, 55, 0), -15);
    expectLocal(makeUtc(2026, 12, 31, 23, 45, 0), makeLocal(2027, 1, 1, 0, 0, 0), 15);
}

void testWeekday()
{
    CHECK_EQ(wall_clock::weekdayIndex(2026, 12, 26), 6);  // Saturday
    CHECK_EQ(wall_clock::weekdayIndex(2026, 12, 27), 0);  // Sunday
    CHECK_EQ(wall_clock::weekdayIndex(2024, 2, 29), 4);   // Thursday
    CHECK_EQ(wall_clock::weekdayIndex(2000, 1, 1), 6);    // Saturday
    CHECK_EQ(wall_clock::weekdayIndex(2027, 1, 1), 5);    // Friday
    CHECK(wall_clock::weekdayIndex(2026, 0, 1) == 0);     // defensive fallback
    CHECK(wall_clock::weekdayIndex(2026, 2, 30) == 0);
    CHECK(std::string(wall_clock::weekdayNameUpper(6)) == "SATURDAY");
    CHECK(std::string(wall_clock::weekdayNameUpper(0)) == "SUNDAY");
    CHECK(std::string(wall_clock::weekdayNameUpper(99)) == "?");
}

void testDayOfYearAndIsoWeek()
{
    CHECK_EQ(wall_clock::dayOfYear(2026, 1, 1), 1);
    CHECK_EQ(wall_clock::dayOfYear(2026, 12, 26), 360);
    CHECK_EQ(wall_clock::dayOfYear(2024, 12, 31), 366);
    CHECK_EQ(wall_clock::dayOfYear(2026, 2, 30), 0);
    CHECK_EQ(wall_clock::dayOfYear(2026, 13, 1), 0);

    CHECK_EQ(wall_clock::isoWeekNumber(2026, 1, 1), 1);
    CHECK_EQ(wall_clock::isoWeekNumber(2026, 12, 26), 52);
    CHECK_EQ(wall_clock::isoWeekNumber(2026, 12, 31), 53);
    CHECK_EQ(wall_clock::isoWeekNumber(2027, 1, 1), 53);
    CHECK_EQ(wall_clock::isoWeekNumber(2027, 1, 4), 1);
    CHECK_EQ(wall_clock::isoWeekNumber(2024, 12, 30), 1);
    CHECK_EQ(wall_clock::isoWeekNumber(2021, 1, 1), 53);
    CHECK_EQ(wall_clock::isoWeekNumber(2023, 1, 1), 52);
    CHECK_EQ(wall_clock::isoWeekNumber(2026, 2, 30), 0);
}

void testArrivalUnlocked()
{
    CHECK(wall_clock::arrivalUnlocked(makeLocal(2026, 12, 26, 23, 0, 0), true));
    CHECK(wall_clock::arrivalUnlocked(makeLocal(2026, 12, 26, 23, 0, 1), true));
    CHECK(wall_clock::arrivalUnlocked(makeLocal(2026, 12, 26, 23, 59, 59), true));
    CHECK(!wall_clock::arrivalUnlocked(makeLocal(2026, 12, 26, 22, 59, 59), true));
    CHECK(!wall_clock::arrivalUnlocked(makeLocal(2026, 12, 27, 0, 0, 0), true));
    CHECK(!wall_clock::arrivalUnlocked(makeLocal(2026, 12, 26, 12, 0, 0), true));
    // Invalid time never unlocks, regardless of the local hour value.
    CHECK(!wall_clock::arrivalUnlocked(makeLocal(2026, 12, 26, 23, 0, 0), false));
    CHECK(!wall_clock::arrivalUnlocked(makeLocal(2026, 12, 26, 23, 30, 0), false));
}

void testDeckStartHour()
{
    CHECK_EQ(wall_clock::deckStartHour(makeLocal(2026, 12, 26, 0, 0, 0), true), 0);
    CHECK_EQ(wall_clock::deckStartHour(makeLocal(2026, 12, 26, 1, 0, 0), true), 1);
    CHECK_EQ(wall_clock::deckStartHour(makeLocal(2026, 12, 26, 12, 0, 0), true), 12);
    CHECK_EQ(wall_clock::deckStartHour(makeLocal(2026, 12, 26, 23, 59, 59), true), 23);
    // Invalid time opens the deck at HOUR 00 (same as the old current_hour()).
    CHECK_EQ(wall_clock::deckStartHour(makeLocal(2026, 12, 26, 13, 0, 0), false), 0);
    CHECK_EQ(wall_clock::deckStartHour(makeLocal(2026, 12, 26, 23, 0, 0), false), 0);
    CHECK_EQ(wall_clock::deckStartHour(makeLocal(2026, 12, 26, 24, 0, 0), true), 0);
    CHECK_EQ(wall_clock::deckStartHour(makeLocal(2026, 12, 26, -1, 0, 0), true), 0);
}

void testPowerOffIsDay()
{
    // 05:00-17:59 local is day; 18:00-04:59 local is night.
    CHECK(!wall_clock::powerOffIsDay(makeLocal(2026, 12, 26, 0, 0, 0), true));
    CHECK(!wall_clock::powerOffIsDay(makeLocal(2026, 12, 26, 4, 59, 59), true));
    CHECK(wall_clock::powerOffIsDay(makeLocal(2026, 12, 26, 5, 0, 0), true));
    CHECK(wall_clock::powerOffIsDay(makeLocal(2026, 12, 26, 12, 0, 0), true));
    CHECK(wall_clock::powerOffIsDay(makeLocal(2026, 12, 26, 17, 59, 59), true));
    CHECK(!wall_clock::powerOffIsDay(makeLocal(2026, 12, 26, 18, 0, 0), true));
    CHECK(!wall_clock::powerOffIsDay(makeLocal(2026, 12, 26, 23, 59, 59), true));
    // Invalid time falls back to the night page.
    CHECK(!wall_clock::powerOffIsDay(makeLocal(2026, 12, 26, 12, 0, 0), false));
    CHECK(!wall_clock::powerOffIsDay(makeLocal(2026, 12, 26, 5, 0, 0), false));
}

void testMenuRefreshKey()
{
    // Valid local time: 5-minute buckets of local hour/minute.
    CHECK_EQ(wall_clock::menuRefreshKey(makeLocal(2026, 12, 26, 0, 0, 0), true, 0), 0);
    CHECK_EQ(wall_clock::menuRefreshKey(makeLocal(2026, 12, 26, 0, 4, 59), true, 0), 0);
    CHECK_EQ(wall_clock::menuRefreshKey(makeLocal(2026, 12, 26, 0, 5, 0), true, 0), 1);
    CHECK_EQ(wall_clock::menuRefreshKey(makeLocal(2026, 12, 26, 0, 9, 59), true, 0), 1);
    CHECK_EQ(wall_clock::menuRefreshKey(makeLocal(2026, 12, 26, 0, 10, 0), true, 0), 2);
    CHECK_EQ(wall_clock::menuRefreshKey(makeLocal(2026, 12, 26, 12, 34, 0), true, 0), 150);
    CHECK_EQ(wall_clock::menuRefreshKey(makeLocal(2026, 12, 26, 23, 42, 0), true, 0), 284);
    CHECK_EQ(wall_clock::menuRefreshKey(makeLocal(2026, 12, 26, 23, 59, 59), true, 0), 287);
    // Valid time ignores uptime.
    CHECK_EQ(wall_clock::menuRefreshKey(makeLocal(2026, 12, 26, 12, 0, 0), true,
                                        static_cast<int64_t>(300) * 1000000),
             144);
    CHECK_EQ(wall_clock::menuRefreshKey(makeLocal(2026, 12, 26, 12, 0, 0), true,
                                        std::numeric_limits<int64_t>::max()),
             144);

    // Invalid time: falls back to 5-minute uptime buckets.
    const LocalTime ignored = makeLocal(2026, 12, 26, 23, 42, 0);
    CHECK_EQ(wall_clock::menuRefreshKey(ignored, false, 0), 0);
    CHECK_EQ(wall_clock::menuRefreshKey(ignored, false, 299999999), 0);
    CHECK_EQ(wall_clock::menuRefreshKey(ignored, false, 300000000), 1);
    CHECK_EQ(wall_clock::menuRefreshKey(ignored, false, 300000001), 1);
    CHECK_EQ(wall_clock::menuRefreshKey(ignored, false, 599999999), 1);
    CHECK_EQ(wall_clock::menuRefreshKey(ignored, false, 600000000), 2);
    CHECK_EQ(wall_clock::menuRefreshKey(ignored, false, 900000000), 3);
    CHECK_EQ(wall_clock::menuRefreshKey(ignored, false, -1), 0);
    CHECK_EQ(wall_clock::menuRefreshKey(ignored, false, -300000000), 0);
    // Extremely large uptime must saturate rather than overflow int.
    CHECK_EQ(wall_clock::menuRefreshKey(LocalTime{}, false,
                                        std::numeric_limits<int64_t>::max()),
             std::numeric_limits<int>::max());
}

void testDashboardRefreshKey()
{
    const LocalTime t = makeLocal(2026, 12, 26, 12, 34, 0);
    CHECK_EQ(wall_clock::dashboardRefreshKey(t, true, 1, 0), 754);
    CHECK_EQ(wall_clock::dashboardRefreshKey(t, true, 5, 0), 150);
    CHECK_EQ(wall_clock::dashboardRefreshKey(t, true, 15, 0), 50);
    CHECK_EQ(wall_clock::dashboardRefreshKey(t, true, 30, 0), 25);
    CHECK_EQ(wall_clock::dashboardRefreshKey(t, true, 60, 0), 12);
    CHECK_EQ(wall_clock::dashboardRefreshKey(makeLocal(2026, 12, 26, 12, 39, 59), true, 5, 0),
             151);
    CHECK_EQ(wall_clock::dashboardRefreshKey(makeLocal(2026, 12, 26, 12, 40, 0), true, 5, 0),
             152);
    CHECK_EQ(wall_clock::dashboardRefreshKey(makeLocal(2026, 12, 26, 12, 34, 0), true, 5,
                                            std::numeric_limits<int64_t>::max()),
             150);
    // Invalid time uses uptime buckets of the same length.
    CHECK_EQ(wall_clock::dashboardRefreshKey(LocalTime{}, false, 1, 0), 0);
    CHECK_EQ(wall_clock::dashboardRefreshKey(LocalTime{}, false, 1, 59999999), 0);
    CHECK_EQ(wall_clock::dashboardRefreshKey(LocalTime{}, false, 1, 60000000), 1);
    CHECK_EQ(wall_clock::dashboardRefreshKey(LocalTime{}, false, 5, 299999999), 0);
    CHECK_EQ(wall_clock::dashboardRefreshKey(LocalTime{}, false, 5, 300000000), 1);
    CHECK_EQ(wall_clock::dashboardRefreshKey(LocalTime{}, false, 15, -1), 0);
    // Invalid/zero interval falls back to the 5-minute default.
    CHECK_EQ(wall_clock::dashboardRefreshKey(t, true, 0, 0), 150);
    CHECK_EQ(wall_clock::dashboardRefreshKey(LocalTime{}, false, -3,
                                            std::numeric_limits<int64_t>::max()),
             std::numeric_limits<int>::max());
}

void testValidityPredicates()
{
    // Sentinel: year < 2025.
    CHECK(wall_clock::isSentinelTime(makeUtc(0, 0, 0, 0, 0, 0)));
    CHECK(wall_clock::isSentinelTime(makeUtc(1999, 12, 31, 23, 59, 59)));
    CHECK(wall_clock::isSentinelTime(makeUtc(2000, 1, 1, 0, 0, 0)));
    CHECK(wall_clock::isSentinelTime(makeUtc(2010, 1, 1, 0, 0, 0)));
    CHECK(wall_clock::isSentinelTime(makeUtc(2024, 12, 31, 23, 59, 59)));
    CHECK(!wall_clock::isSentinelTime(makeUtc(2025, 1, 1, 0, 0, 0)));
    CHECK(!wall_clock::isSentinelTime(makeUtc(2026, 1, 1, 0, 0, 0)));
    CHECK(!wall_clock::isSentinelTime(makeUtc(2099, 12, 31, 23, 59, 59)));
    CHECK(wall_clock::isSentinelTime(wall_clock::kDemoEpoch));
    CHECK(!wall_clock::isLegacyDemoWindow(wall_clock::kDemoEpoch));

    // Legacy demo window: 2026-01-01..07 inclusive.
    CHECK(wall_clock::isLegacyDemoWindow(makeUtc(2026, 1, 1, 0, 0, 0)));
    CHECK(wall_clock::isLegacyDemoWindow(makeUtc(2026, 1, 3, 12, 0, 0)));
    CHECK(wall_clock::isLegacyDemoWindow(makeUtc(2026, 1, 7, 23, 59, 59)));
    CHECK(!wall_clock::isLegacyDemoWindow(makeUtc(2026, 1, 8, 0, 0, 0)));
    CHECK(!wall_clock::isLegacyDemoWindow(makeUtc(2026, 1, 9, 0, 0, 0)));
    CHECK(!wall_clock::isLegacyDemoWindow(makeUtc(2026, 1, 31, 23, 59, 59)));
    CHECK(!wall_clock::isLegacyDemoWindow(makeUtc(2026, 2, 1, 0, 0, 0)));
    CHECK(!wall_clock::isLegacyDemoWindow(makeUtc(2025, 12, 31, 23, 59, 59)));
    CHECK(!wall_clock::isLegacyDemoWindow(makeUtc(2027, 1, 1, 0, 0, 0)));
    CHECK(!wall_clock::isLegacyDemoWindow(makeUtc(2026, 1, 0, 0, 0, 0)));
}

void testMakeSnapshotReadFailure()
{
    // A failed read must ignore stale UTC, trust and sntp_synced for validity,
    // zero the derived local fields, and use the uptime MENU fallback.
    const ClockSnapshot failed =
        makeSnap(makeUtc(2026, 12, 26, 15, 0, 0), false, true, 300000000, true);
    CHECK(!failed.valid);
    CHECK_EQ(failed.utc.year, 0);
    CHECK_EQ(failed.utc.month, 0);
    CHECK_EQ(failed.utc.day, 0);
    CHECK_EQ(failed.utc.hour, 0);
    CHECK_EQ(failed.local.year, 0);
    CHECK_EQ(failed.local.month, 0);
    CHECK_EQ(failed.local.day, 0);
    CHECK_EQ(failed.local.hour, 0);
    CHECK_EQ(failed.local.minute, 0);
    CHECK_EQ(failed.local.second, 0);
    CHECK(!failed.arrival_unlocked);
    CHECK_EQ(failed.deck_start_hour, 0);
    CHECK(!failed.power_off_day);
    CHECK_EQ(failed.menu_refresh_key, 1);
    CHECK(failed.sntp_synced);

    const ClockSnapshot failed_unsynced =
        makeSnap(makeUtc(2026, 12, 26, 15, 0, 0), false, false, 0, false);
    CHECK(!failed_unsynced.valid);
    CHECK_EQ(failed_unsynced.menu_refresh_key, 0);
    CHECK(!failed_unsynced.sntp_synced);
    CHECK(!failed_unsynced.arrival_unlocked);
    CHECK_EQ(failed_unsynced.deck_start_hour, 0);
    CHECK(!failed_unsynced.power_off_day);
}

void testSnapshotUsesConfiguredOffset()
{
    // 07:15 UTC with UTC+05:30 -> 12:45 local same day.
    const ClockSnapshot half =
        wall_clock::makeSnapshot(makeUtc(2026, 12, 26, 7, 15, 0), true, false, 0, false, 330);
    CHECK(half.valid);
    CHECK_EQ(half.local.hour, 12);
    CHECK_EQ(half.local.minute, 45);
    // 02:00 UTC with UTC-05:00 -> 21:00 previous day.
    const ClockSnapshot west =
        wall_clock::makeSnapshot(makeUtc(2026, 12, 26, 2, 0, 0), true, false, 0, false, -300);
    CHECK(west.valid);
    CHECK_EQ(west.local.day, 25);
    CHECK_EQ(west.local.hour, 21);
    CHECK_EQ(west.power_off_day, false);
    // Arrival lock uses the configured local hour too.
    const ClockSnapshot arrival =
        wall_clock::makeSnapshot(makeUtc(2026, 12, 26, 17, 30, 0), true, false, 0, false, 330);
    CHECK_EQ(arrival.local.hour, 23);
    CHECK(arrival.arrival_unlocked);
}

void testMakeSnapshotSentinel()
{
    // Fresh 2000-01-01 sentinel is invalid.
    const ClockSnapshot fresh =
        makeSnap(wall_clock::kDemoEpoch, true, false, 0, false);
    CHECK(!fresh.valid);
    CHECK_EQ(fresh.utc.year, 2000);
    CHECK_EQ(fresh.local.year, 0);
    CHECK_EQ(fresh.local.hour, 0);
    CHECK(!fresh.arrival_unlocked);
    CHECK_EQ(fresh.deck_start_hour, 0);
    CHECK(!fresh.power_off_day);
    CHECK_EQ(fresh.menu_refresh_key, 0);
    CHECK(!fresh.sntp_synced);

    // 3 days offline after seeding: still the 2000-01-04 sentinel, never
    // "valid" (the old date == 2026-01-01 check failed this way after 24 h).
    const ClockSnapshot three_days =
        makeSnap(makeUtc(2000, 1, 4, 0, 0, 0), true, false,
                 static_cast<int64_t>(3) * 24 * 3600 * 1000000, false);
    CHECK(!three_days.valid);
    CHECK_EQ(three_days.local.hour, 0);
    CHECK_EQ(three_days.deck_start_hour, 0);
    CHECK(!three_days.arrival_unlocked);
    CHECK(!three_days.power_off_day);

    // 10 years offline: still far below 2025, so invalid; MENU uses uptime.
    const ClockSnapshot ten_years =
        makeSnap(makeUtc(2010, 1, 1, 0, 0, 0), true, false, 600000000, false);
    CHECK(!ten_years.valid);
    CHECK_EQ(ten_years.menu_refresh_key, 2);
    CHECK_EQ(ten_years.deck_start_hour, 0);
    CHECK(!ten_years.arrival_unlocked);
    CHECK(!ten_years.power_off_day);

    // Even a stale trust flag cannot validate the sentinel.
    CHECK(!makeSnap(wall_clock::kDemoEpoch, true, true, 0, true).valid);
    CHECK(!makeSnap(makeUtc(2000, 1, 4, 0, 0, 0), true, true, 0, true).valid);

    // Boundary: 2024-12-31 is sentinel; 2025-01-01 is plausible.
    CHECK(!makeSnap(makeUtc(2024, 12, 31, 23, 59, 59), true, false, 0, false).valid);
    CHECK(!makeSnap(makeUtc(2024, 12, 31, 23, 59, 59), true, true, 0, false).valid);
    const ClockSnapshot first_plausible =
        makeSnap(makeUtc(2025, 1, 1, 0, 0, 0), true, false, 0, false);
    CHECK(first_plausible.valid);
    CHECK_EQ(first_plausible.local.year, 2025);
    CHECK_EQ(first_plausible.local.hour, 8);
}

void testMakeSnapshotLegacyDemoWindow()
{
    // 2026-01-01..07 is a demo artifact unless SNTP marked it trusted.
    for (int day = 1; day <= 7; ++day) {
        const RtcTime legacy = makeUtc(2026, 1, day, 12, 0, 0);
        const ClockSnapshot untrusted = makeSnap(legacy, true, false, 300000000, false);
        CHECK(!untrusted.valid);
        CHECK_EQ(untrusted.utc.year, 2026);
        CHECK_EQ(untrusted.local.year, 0);
        CHECK_EQ(untrusted.local.hour, 0);
        CHECK_EQ(untrusted.deck_start_hour, 0);
        CHECK(!untrusted.arrival_unlocked);
        CHECK(!untrusted.power_off_day);
        // Invalid -> uptime fallback (300 s -> bucket 1), not the local 20:00 bucket.
        CHECK_EQ(untrusted.menu_refresh_key, 1);

        const ClockSnapshot trusted = makeSnap(legacy, true, true, 0, true);
        CHECK(trusted.valid);
        CHECK_EQ(trusted.local.year, 2026);
        CHECK_EQ(trusted.local.month, 1);
        CHECK_EQ(trusted.local.day, day);
        CHECK_EQ(trusted.local.hour, 20);
        CHECK_EQ(trusted.deck_start_hour, 20);
        CHECK(!trusted.arrival_unlocked);
        CHECK(!trusted.power_off_day);
        CHECK_EQ(trusted.menu_refresh_key, 240);
        CHECK(trusted.sntp_synced);
    }

    // A genuine SNTP sync on 2026-01-01 (rejected by the old firmware) becomes
    // valid once the trust flag is set; 15:00 UTC is 23:00 local -> arrival open.
    const ClockSnapshot new_year =
        makeSnap(makeUtc(2026, 1, 1, 15, 0, 0), true, true, 1000000, true);
    CHECK(new_year.valid);
    CHECK_EQ(new_year.local.year, 2026);
    CHECK_EQ(new_year.local.month, 1);
    CHECK_EQ(new_year.local.day, 1);
    CHECK_EQ(new_year.local.hour, 23);
    CHECK(new_year.arrival_unlocked);
    CHECK_EQ(new_year.deck_start_hour, 23);
    CHECK(!new_year.power_off_day);
    CHECK_EQ(new_year.menu_refresh_key, 276);
    CHECK(new_year.sntp_synced);

    // Same date untrusted stays invalid, so HOUR 24 stays locked.
    const ClockSnapshot legacy_late =
        makeSnap(makeUtc(2026, 1, 1, 15, 0, 0), true, false, 1000000, false);
    CHECK(!legacy_late.valid);
    CHECK(!legacy_late.arrival_unlocked);
    CHECK_EQ(legacy_late.deck_start_hour, 0);
    CHECK(!legacy_late.power_off_day);

    // read_ok + trusted + 2026-01-02: 04:00 UTC = 12:00 local.
    const ClockSnapshot day2 =
        makeSnap(makeUtc(2026, 1, 2, 4, 0, 0), true, true, 0, true);
    CHECK(day2.valid);
    CHECK_EQ(day2.local.year, 2026);
    CHECK_EQ(day2.local.month, 1);
    CHECK_EQ(day2.local.day, 2);
    CHECK_EQ(day2.local.hour, 12);
    CHECK_EQ(day2.deck_start_hour, 12);
    CHECK(!day2.arrival_unlocked);
    CHECK(day2.power_off_day);
    CHECK_EQ(day2.menu_refresh_key, 144);

    // The legacy window ends at Jan 7; Jan 8 and 2025-12-31 are plausible.
    CHECK(makeSnap(makeUtc(2026, 1, 8, 0, 0, 0), true, false, 0, false).valid);
    CHECK(makeSnap(makeUtc(2025, 12, 31, 23, 59, 59), true, false, 0, false).valid);
    CHECK(makeSnap(makeUtc(2026, 2, 1, 0, 0, 0), true, false, 0, false).valid);
}

void testMakeSnapshotPlausibleAndPassthrough()
{
    // A real battery-backed RTC in 2026-12 is plausible even without the flag.
    const ClockSnapshot real =
        makeSnap(makeUtc(2026, 12, 26, 4, 0, 0), true, false, 0, false);
    CHECK(real.valid);
    CHECK_EQ(real.utc.year, 2026);
    CHECK_EQ(real.utc.month, 12);
    CHECK_EQ(real.utc.day, 26);
    CHECK_EQ(real.utc.hour, 4);
    CHECK_EQ(real.local.year, 2026);
    CHECK_EQ(real.local.month, 12);
    CHECK_EQ(real.local.day, 26);
    CHECK_EQ(real.local.hour, 12);
    CHECK_EQ(real.local.minute, 0);
    CHECK_EQ(real.local.second, 0);
    CHECK(!real.sntp_synced);
    CHECK(!real.arrival_unlocked);
    CHECK_EQ(real.deck_start_hour, 12);
    CHECK(real.power_off_day);
    CHECK_EQ(real.menu_refresh_key, 144);

    // sntp_synced is passed through independently of validity.
    const ClockSnapshot synced =
        makeSnap(makeUtc(2026, 12, 26, 4, 0, 0), true, false, 0, true);
    CHECK(synced.valid);
    CHECK(synced.sntp_synced);
    const ClockSnapshot unsynced =
        makeSnap(makeUtc(2026, 12, 26, 4, 0, 0), true, false, 0, false);
    CHECK(unsynced.valid);
    CHECK(!unsynced.sntp_synced);
}

void testMakeSnapshotArrivalAndPowerOff()
{
    // 2026-12-26 15:00 UTC = 23:00 local -> HOUR 24 unlocked.
    const ClockSnapshot arrival =
        makeSnap(makeUtc(2026, 12, 26, 15, 0, 0), true, false, 0, false);
    CHECK(arrival.valid);
    CHECK_EQ(arrival.local.day, 26);
    CHECK_EQ(arrival.local.hour, 23);
    CHECK(arrival.arrival_unlocked);
    CHECK_EQ(arrival.deck_start_hour, 23);
    CHECK(!arrival.power_off_day);
    CHECK_EQ(arrival.menu_refresh_key, 276);

    // 22:59 local (14:59 UTC) stays locked; 23:59 local (15:59 UTC) is open.
    const ClockSnapshot before =
        makeSnap(makeUtc(2026, 12, 26, 14, 59, 0), true, false, 0, false);
    CHECK(before.valid);
    CHECK_EQ(before.local.hour, 22);
    CHECK(!before.arrival_unlocked);
    const ClockSnapshot last_minute =
        makeSnap(makeUtc(2026, 12, 26, 15, 59, 59), true, false, 0, false);
    CHECK(last_minute.valid);
    CHECK_EQ(last_minute.local.hour, 23);
    CHECK(last_minute.arrival_unlocked);

    // 16:00 UTC = 00:00 local next day -> HOUR 24 locks again.
    const ClockSnapshot midnight =
        makeSnap(makeUtc(2026, 12, 26, 16, 0, 0), true, false, 0, false);
    CHECK(midnight.valid);
    CHECK_EQ(midnight.local.year, 2026);
    CHECK_EQ(midnight.local.month, 12);
    CHECK_EQ(midnight.local.day, 27);
    CHECK_EQ(midnight.local.hour, 0);
    CHECK(!midnight.arrival_unlocked);
    CHECK_EQ(midnight.deck_start_hour, 0);
    CHECK_EQ(midnight.menu_refresh_key, 0);

    // Power-off page: day 05:00-17:59 local, night 18:00-04:59 local.
    CHECK(!makeSnap(makeUtc(2026, 12, 26, 20, 59, 0), true, false, 0, false).power_off_day);
    CHECK(makeSnap(makeUtc(2026, 12, 26, 21, 0, 0), true, false, 0, false).power_off_day);
    CHECK(makeSnap(makeUtc(2026, 12, 26, 9, 59, 0), true, false, 0, false).power_off_day);
    CHECK(!makeSnap(makeUtc(2026, 12, 26, 10, 0, 0), true, false, 0, false).power_off_day);
    CHECK(!makeSnap(makeUtc(2026, 12, 26, 15, 0, 0), true, false, 0, false).power_off_day);
    // Invalid time always chooses the night page.
    CHECK(!makeSnap(makeUtc(2026, 12, 26, 4, 0, 0), false, true, 0, true).power_off_day);

    // Year rollover through local time: 2026-12-31 16:00 UTC -> 2027-01-01 00:00.
    const ClockSnapshot new_year =
        makeSnap(makeUtc(2026, 12, 31, 16, 0, 0), true, false, 0, false);
    CHECK(new_year.valid);
    CHECK_EQ(new_year.local.year, 2027);
    CHECK_EQ(new_year.local.month, 1);
    CHECK_EQ(new_year.local.day, 1);
    CHECK_EQ(new_year.local.hour, 0);
    CHECK(!new_year.arrival_unlocked);
    CHECK_EQ(new_year.deck_start_hour, 0);
    CHECK_EQ(new_year.menu_refresh_key, 0);
}

}  // namespace

int main()
{
    testConstantsAndDaysInMonth();
    testToLocal();
    testArrivalUnlocked();
    testDeckStartHour();
    testPowerOffIsDay();
    testMenuRefreshKey();
    testDashboardRefreshKey();
    testWeekday();
    testDayOfYearAndIsoWeek();
    testValidityPredicates();
    testMakeSnapshotReadFailure();
    testSnapshotUsesConfiguredOffset();
    testMakeSnapshotSentinel();
    testMakeSnapshotLegacyDemoWindow();
    testMakeSnapshotPlausibleAndPassthrough();
    testMakeSnapshotArrivalAndPowerOff();

    if (g_failures != 0) {
        std::printf("test_wall_clock: %d/%d checks FAILED\n", g_failures, g_checks);
        return 1;
    }
    std::printf("test_wall_clock: all %d checks passed\n", g_checks);
    return 0;
}
