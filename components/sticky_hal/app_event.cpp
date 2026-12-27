#include "app_event.h"

#include "freertos/queue.h"

namespace {

constexpr UBaseType_t kQueueLength = 8;

struct QueuedEvent {
    AppEvent event = AppEvent::Tap;
    AppEventTap tap;
    uint32_t epoch = 0;
};

QueueHandle_t s_event_queue = nullptr;
portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
uint32_t s_input_epoch = 1;
bool s_sleep_pending = false;
bool s_orientation_pending = false;
bool s_clock_pending = false;
bool s_navigation_pending = false;
bool s_tap_pending = false;
bool s_refresh_pending = false;
bool s_busy = false;
bool s_manual_busy = false;

bool is_navigation(AppEvent event)
{
    return event == AppEvent::PreviousPage || event == AppEvent::NextPage ||
           event == AppEvent::SwipeLeft || event == AppEvent::SwipeRight;
}

bool is_input(AppEvent event)
{
    return event == AppEvent::Tap || event == AppEvent::RefreshPage || is_navigation(event);
}

bool enqueue_locked(AppEvent event, const AppEventTap &tap, uint32_t epoch = 0)
{
    if (s_event_queue == nullptr) {
        return false;
    }
    QueuedEvent item;
    item.event = event;
    item.tap = tap;
    item.epoch = epoch;
    return xQueueSend(s_event_queue, &item, 0) == pdTRUE;
}

bool post_event(AppEvent event, const AppEventTap &tap)
{
    if (s_event_queue == nullptr) {
        return false;
    }

    taskENTER_CRITICAL(&s_lock);
    bool posted = false;
    if (event == AppEvent::EnterDeepSleep) {
        // Retain the request even if the queue is full: any queued event wakes
        // the consumer, which rewrites the next event to EnterDeepSleep.
        // Invalidate every input queued before the request: the next screen is
        // the POWER menu, so an old Tap/RefreshPage must not replay on it.
        ++s_input_epoch;
        s_tap_pending = false;
        s_refresh_pending = false;
        s_navigation_pending = false;
        s_sleep_pending = true;
        posted = enqueue_locked(event, AppEventTap{}, 0);
    } else if (event == AppEvent::OrientationChanged) {
        if (!s_orientation_pending && enqueue_locked(event, AppEventTap{}, 0)) {
            s_orientation_pending = true;
            posted = true;
        }
    } else if (event == AppEvent::ClockMinuteTick) {
        if (!s_clock_pending && enqueue_locked(event, AppEventTap{}, 0)) {
            s_clock_pending = true;
            posted = true;
        }
    } else if (!s_sleep_pending && !s_busy && !s_manual_busy) {
        // Input events are dropped while an accepted event is being handled or
        // a deep-sleep request is pending or the app holds the input guard. On
        // e-ink this prevents stale taps / short presses from replaying on the
        // next screen.
        const uint32_t epoch = s_input_epoch;
        if (event == AppEvent::Tap) {
            if (!s_tap_pending && enqueue_locked(event, tap, epoch)) {
                s_tap_pending = true;
                posted = true;
            }
        } else if (event == AppEvent::RefreshPage) {
            if (!s_refresh_pending && enqueue_locked(event, AppEventTap{}, epoch)) {
                s_refresh_pending = true;
                posted = true;
            }
        } else if (is_navigation(event)) {
            if (!s_navigation_pending && enqueue_locked(event, AppEventTap{}, epoch)) {
                s_navigation_pending = true;
                posted = true;
            }
        } else {
            posted = enqueue_locked(event, AppEventTap{}, epoch);
        }
    }
    taskEXIT_CRITICAL(&s_lock);
    return posted;
}

}  // namespace

esp_err_t app_event_init()
{
    if (s_event_queue != nullptr) {
        return ESP_OK;
    }

    s_event_queue = xQueueCreate(kQueueLength, sizeof(QueuedEvent));
    return s_event_queue != nullptr ? ESP_OK : ESP_ERR_NO_MEM;
}

bool app_event_post(AppEvent event)
{
    AppEventTap tap;
    if (event == AppEvent::Tap) {
        // Use app_event_post_tap() to attach coordinates.
        tap = AppEventTap{};
    }
    return post_event(event, tap);
}

bool app_event_post_tap(uint16_t x, uint16_t y)
{
    AppEventTap tap;
    tap.x = x;
    tap.y = y;
    return post_event(AppEvent::Tap, tap);
}

void app_event_set_busy(bool busy)
{
    taskENTER_CRITICAL(&s_lock);
    if (busy) {
        s_manual_busy = true;
        // Anything queued for the old screen is now stale. New inputs are
        // rejected at post time until the guard is released.
        ++s_input_epoch;
        s_tap_pending = false;
        s_refresh_pending = false;
        s_navigation_pending = false;
    } else {
        s_manual_busy = false;
    }
    taskEXIT_CRITICAL(&s_lock);
}

bool app_event_wait(AppEvent &event, TickType_t timeout, AppEventTap *tap)
{
    if (s_event_queue == nullptr) {
        return false;
    }
    TickType_t remaining = timeout;
    for (;;) {
        QueuedEvent item;
        if (xQueueReceive(s_event_queue, &item, remaining) != pdTRUE) {
            return false;
        }
        taskENTER_CRITICAL(&s_lock);
        const bool stale = is_input(item.event) && item.epoch != s_input_epoch;
        if (stale) {
            // Do not touch the pending flags: they may belong to a newer input
            // of the same kind queued behind this stale one.
            taskEXIT_CRITICAL(&s_lock);
            remaining = 0;
            continue;
        }
        event = item.event;
        if (tap != nullptr) {
            *tap = item.event == AppEvent::Tap ? item.tap : AppEventTap{};
        }
        if (event == AppEvent::OrientationChanged) {
            s_orientation_pending = false;
        } else if (event == AppEvent::ClockMinuteTick) {
            s_clock_pending = false;
        } else if (event == AppEvent::Tap) {
            s_tap_pending = false;
        } else if (event == AppEvent::RefreshPage) {
            s_refresh_pending = false;
        }
        if (s_sleep_pending) {
            // Priority rewrite: the pending request is the next thing the app
            // must see. Pending input gates are cleared because those inputs
            // are not going to be delivered.
            event = AppEvent::EnterDeepSleep;
            s_orientation_pending = false;
            s_clock_pending = false;
            s_tap_pending = false;
            s_refresh_pending = false;
            s_navigation_pending = false;
            if (tap != nullptr) {
                *tap = AppEventTap{};
            }
        }
        s_busy = true;
        taskEXIT_CRITICAL(&s_lock);
        return true;
    }
}

void app_event_cancel_sleep()
{
    taskENTER_CRITICAL(&s_lock);
    s_sleep_pending = false;
    taskEXIT_CRITICAL(&s_lock);
}

void app_event_complete(AppEvent event)
{
    taskENTER_CRITICAL(&s_lock);
    s_busy = false;
    if (is_navigation(event)) {
        s_navigation_pending = false;
    }
    if (event == AppEvent::EnterDeepSleep) {
        // Safety net for the documented deep-sleep flag: opening the POWER
        // menu must never leave the queue in "sleep pending" mode.
        s_sleep_pending = false;
    }
    taskEXIT_CRITICAL(&s_lock);
}
