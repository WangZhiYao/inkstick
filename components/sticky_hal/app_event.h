#pragma once

#include <cstdint>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"

enum class AppEvent {
    PreviousPage,
    NextPage,
    RefreshPage,
    OrientationChanged,
    ClockMinuteTick,
    EnterDeepSleep,
    // Raw touch gestures in the panel's landscape coordinate system.
    // modules/ui/ui_geometry.cpp maps them to logical next/previous for the
    // current layout.
    SwipeLeft,
    SwipeRight,
    // A short touch without a swipe. Coordinates travel with the event; the
    // legacy sticky_touch_get_last_tap() accessor is kept for compatibility.
    Tap,
};

struct AppEventTap {
    uint16_t x = 0;
    uint16_t y = 0;
};

// Small shared queue used by physical buttons and touch input.
esp_err_t app_event_init();

// Queue inputs. While an accepted event is being handled (until
// app_event_complete()), new Tap / RefreshPage / navigation events are dropped:
// on e-ink, a refresh takes 1-2 s and replaying stale input on the next screen
// is unsafe. Navigation is also coalesced until completion; IMU/clock events
// are coalesced while queued. EnterDeepSleep invalidates all older queued
// input (Tap/RefreshPage/navigation) so it can never replay on the POWER menu.
bool app_event_post(AppEvent event);
bool app_event_post_tap(uint16_t x, uint16_t y);

// Application-level input guard for work that is not an event handler: boot,
// automatic refreshes, sleep/power-off page paints. While busy, new input
// events are dropped AND queued input events are invalidated (they become
// stale by epoch), so a tap aimed at the old screen cannot hit the new one.
// OrientationChanged / ClockMinuteTick / EnterDeepSleep are not blocked. This
// flag is independent of the wait/complete busy gate.
void app_event_set_busy(bool busy);

// Wait for the next event. Returns false on timeout. On success, tap holds the
// tap coordinates when event == Tap (zero otherwise), and the event stays
// "busy" until app_event_complete() is called. EnterDeepSleep requests take
// priority: if one is pending, the returned event is rewritten to
// EnterDeepSleep. OrientationChanged/ClockMinuteTick may be queued while a
// deep-sleep request is pending; other inputs are dropped. Stale input events
// invalidated by the guard or a deep-sleep request are silently skipped.
bool app_event_wait(AppEvent &event, TickType_t timeout, AppEventTap *tap = nullptr);

// Clears the pending deep-sleep request without discarding queued events
// (queued events such as OrientationChanged survive and are processed after
// the POWER menu opens).
void app_event_cancel_sleep();

// Releases the busy/navigation gates after the handled event finishes.
// Also clears a still-pending deep-sleep flag as a safety net.
void app_event_complete(AppEvent event);
