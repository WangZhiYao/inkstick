// Host tests for the sticky_hal app_event input gate. Uses tiny FreeRTOS stubs
// (tests/host/stubs/freertos) so the exact production app_event.cpp is tested:
// tap coordinates, busy dropping during e-ink refresh, coalescing, and
// deep-sleep priority/cancel semantics.

#include <cstdint>
#include <cstdio>

#include "app_event.h"

namespace {

int g_failures = 0;

#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) {                                                            \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                                         \
        }                                                                         \
    } while (0)

bool wait(AppEvent &event, AppEventTap *tap = nullptr)
{
    return app_event_wait(event, 0, tap);
}

void drain()
{
    AppEvent event = AppEvent::ClockMinuteTick;
    while (wait(event)) {
        app_event_complete(event);
    }
}

}  // namespace

int main()
{
    CHECK(app_event_init() == ESP_OK);
    CHECK(app_event_init() == ESP_OK);

    // Basic tap coordinates travel with the event.
    {
        CHECK(app_event_post_tap(123, 45));
        AppEvent event = AppEvent::ClockMinuteTick;
        AppEventTap tap;
        CHECK(wait(event, &tap));
        CHECK(event == AppEvent::Tap);
        CHECK(tap.x == 123 && tap.y == 45);
        app_event_complete(event);
    }

    // Busy gate: tap/refresh/navigation posted while an accepted event is being
    // handled are dropped, so a double-tap cannot replay on the next screen.
    {
        CHECK(app_event_post(AppEvent::NextPage));
        AppEvent event = AppEvent::ClockMinuteTick;
        AppEventTap tap;
        CHECK(wait(event, &tap));
        CHECK(event == AppEvent::NextPage);
        CHECK(!app_event_post_tap(400, 300));
        CHECK(!app_event_post(AppEvent::RefreshPage));
        CHECK(!app_event_post(AppEvent::PreviousPage));
        CHECK(!app_event_post(AppEvent::SwipeLeft));
        // IMU/clock and sleep requests still get through while busy.
        CHECK(app_event_post(AppEvent::OrientationChanged));
        CHECK(app_event_post(AppEvent::EnterDeepSleep));
        app_event_complete(AppEvent::NextPage);

        // The queued orientation (ahead of EnterDeepSleep) is rewritten to
        // EnterDeepSleep (sleep priority); the real request follows.
        CHECK(wait(event, &tap));
        CHECK(event == AppEvent::EnterDeepSleep);
        app_event_complete(event);
        CHECK(wait(event, &tap));
        CHECK(event == AppEvent::EnterDeepSleep);
        app_event_complete(event);
    }

    // Input coalescing before the consumer wakes: only one Tap / Refresh /
    // navigation can be queued at a time, and only the first tap's coords exist.
    {
        CHECK(app_event_post_tap(10, 20));
        CHECK(!app_event_post_tap(30, 40));
        AppEvent event = AppEvent::ClockMinuteTick;
        AppEventTap tap;
        CHECK(wait(event, &tap));
        CHECK(event == AppEvent::Tap);
        CHECK(tap.x == 10 && tap.y == 20);
        app_event_complete(event);

        CHECK(app_event_post(AppEvent::RefreshPage));
        CHECK(!app_event_post(AppEvent::RefreshPage));
        CHECK(wait(event, &tap));
        CHECK(event == AppEvent::RefreshPage);
        app_event_complete(event);

        CHECK(app_event_post(AppEvent::NextPage));
        CHECK(!app_event_post(AppEvent::PreviousPage));
        CHECK(!app_event_post(AppEvent::SwipeRight));
        CHECK(wait(event, &tap));
        CHECK(event == AppEvent::NextPage);
        app_event_complete(AppEvent::NextPage);
    }

    // No queued coordinates are ever read: a Tap without post_tap has zero coords.
    {
        CHECK(app_event_post(AppEvent::Tap));
        AppEvent event = AppEvent::ClockMinuteTick;
        AppEventTap tap;
        CHECK(wait(event, &tap));
        CHECK(event == AppEvent::Tap);
        CHECK(tap.x == 0 && tap.y == 0);
        app_event_complete(event);
    }

    // Deep-sleep pending: inputs are dropped; priority rewrite happens even when
    // another event is at the front of the queue.
    {
        CHECK(app_event_post(AppEvent::OrientationChanged));
        CHECK(app_event_post(AppEvent::EnterDeepSleep));
        CHECK(!app_event_post_tap(1, 2));
        CHECK(!app_event_post(AppEvent::RefreshPage));
        CHECK(!app_event_post(AppEvent::NextPage));

        AppEvent event = AppEvent::ClockMinuteTick;
        AppEventTap tap;
        CHECK(wait(event, &tap));  // orientation was ahead; rewritten
        CHECK(event == AppEvent::EnterDeepSleep);
        CHECK(tap.x == 0 && tap.y == 0);
        app_event_complete(event);
        CHECK(wait(event, &tap));  // actual queued EnterDeepSleep
        CHECK(event == AppEvent::EnterDeepSleep);
        app_event_complete(event);
    }

    // Orientation queued while a sleep request is pending survives behind the
    // EnterDeepSleep event; a second orientation is coalesced.
    {
        CHECK(app_event_post(AppEvent::EnterDeepSleep));
        CHECK(!app_event_post_tap(1, 2));
        CHECK(app_event_post(AppEvent::OrientationChanged));
        CHECK(!app_event_post(AppEvent::OrientationChanged));
        AppEvent event = AppEvent::ClockMinuteTick;
        AppEventTap tap;
        CHECK(wait(event, &tap));
        CHECK(event == AppEvent::EnterDeepSleep);
        app_event_complete(event);
        CHECK(wait(event, &tap));
        CHECK(event == AppEvent::OrientationChanged);
        app_event_complete(event);
    }

    // Navigation pending is cleared when a queued nav event is rewritten into
    // EnterDeepSleep; otherwise navigation would stay blocked forever. The
    // queued NextPage is invalidated by the sleep request and never replayed.
    {
        CHECK(app_event_post(AppEvent::NextPage));
        CHECK(app_event_post(AppEvent::EnterDeepSleep));
        AppEvent event = AppEvent::ClockMinuteTick;
        AppEventTap tap;
        CHECK(wait(event, &tap));
        CHECK(event == AppEvent::EnterDeepSleep);
        app_event_complete(event);
        CHECK(!wait(event, &tap));  // stale NextPage was skipped, queue empty
        CHECK(app_event_post(AppEvent::NextPage));
        CHECK(wait(event, &tap));
        CHECK(event == AppEvent::NextPage);
        app_event_complete(AppEvent::NextPage);
    }

    // cancel_sleep() clears only the sleep flag; queued orientation survives and
    // is delivered after the POWER menu opens (the old implementation reset the
    // whole queue and dropped OrientationChanged).
    {
        CHECK(app_event_post(AppEvent::EnterDeepSleep));
        CHECK(app_event_post(AppEvent::OrientationChanged));
        AppEvent event = AppEvent::ClockMinuteTick;
        AppEventTap tap;
        CHECK(wait(event, &tap));
        CHECK(event == AppEvent::EnterDeepSleep);
        app_event_cancel_sleep();
        app_event_complete(event);
        CHECK(wait(event, &tap));
        CHECK(event == AppEvent::OrientationChanged);
        app_event_complete(event);
    }

    // complete() is the safety net for the sleep flag even if the handler forgot
    // to call cancel_sleep().
    {
        CHECK(app_event_post(AppEvent::EnterDeepSleep));
        AppEvent event = AppEvent::ClockMinuteTick;
        CHECK(wait(event));
        CHECK(event == AppEvent::EnterDeepSleep);
        app_event_complete(event);
        CHECK(app_event_post_tap(5, 6));
        CHECK(wait(event));
        CHECK(event == AppEvent::Tap);
        app_event_complete(event);
    }

    // Application input guard: queued input is invalidated, new input dropped,
    // orientation/clock still queued; stale input never replays after release.
    {
        CHECK(app_event_post_tap(11, 22));
        app_event_set_busy(true);
        CHECK(!app_event_post_tap(33, 44));
        CHECK(!app_event_post(AppEvent::RefreshPage));
        CHECK(!app_event_post(AppEvent::NextPage));
        CHECK(app_event_post(AppEvent::OrientationChanged));
        app_event_set_busy(false);

        AppEvent event = AppEvent::ClockMinuteTick;
        AppEventTap tap;
        CHECK(wait(event, &tap));  // stale tap skipped; orientation delivered
        CHECK(event == AppEvent::OrientationChanged);
        app_event_complete(event);
        CHECK(!wait(event, &tap));  // stale tap is gone

        CHECK(app_event_post_tap(55, 66));
        CHECK(wait(event, &tap));
        CHECK(event == AppEvent::Tap);
        CHECK(tap.x == 55 && tap.y == 66);
        app_event_complete(event);
    }

    // EnterDeepSleep invalidates older queued input so a tap/refresh queued
    // before the long press cannot replay on the POWER menu.
    {
        CHECK(app_event_post_tap(400, 230));
        CHECK(app_event_post(AppEvent::RefreshPage));
        CHECK(app_event_post(AppEvent::EnterDeepSleep));
        AppEvent event = AppEvent::ClockMinuteTick;
        AppEventTap tap;
        CHECK(wait(event, &tap));
        CHECK(event == AppEvent::EnterDeepSleep);
        CHECK(tap.x == 0 && tap.y == 0);
        app_event_complete(event);
        CHECK(!wait(event, &tap));  // the older tap/refresh were dropped

        CHECK(app_event_post_tap(400, 264));
        CHECK(wait(event, &tap));
        CHECK(event == AppEvent::Tap);
        CHECK(tap.x == 400 && tap.y == 264);
        app_event_complete(event);
    }

    // Sleep request posted while the application holds the input guard is
    // retained; input is still dropped.
    {
        app_event_set_busy(true);
        CHECK(!app_event_post_tap(1, 2));
        CHECK(app_event_post(AppEvent::EnterDeepSleep));
        app_event_set_busy(false);
        AppEvent event = AppEvent::ClockMinuteTick;
        AppEventTap tap;
        CHECK(wait(event, &tap));
        CHECK(event == AppEvent::EnterDeepSleep);
        app_event_complete(event);
    }

    drain();

    if (g_failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("test_app_event: all checks passed\n");
    return 0;
}
