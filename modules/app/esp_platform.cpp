#include "esp_platform.h"

#include "app_event.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sound.h"
#include "sticky_display.h"
#include "sticky_charger.h"
#include "sticky_battery.h"
#include "sticky_imu.h"
#include "sticky_power.h"
#include "sticky_sht40.h"
#include "sticky_touch.h"

namespace {

constexpr char kTag[] = "ink.app";

Orientation mapOrientation(StickyImuOrientation orientation)
{
    switch (orientation) {
    case StickyImuOrientation::ArrowUp: return Orientation::ArrowUp;
    case StickyImuOrientation::ArrowDown: return Orientation::ArrowDown;
    case StickyImuOrientation::ArrowLeft: return Orientation::ArrowLeft;
    case StickyImuOrientation::ArrowRight: return Orientation::ArrowRight;
    case StickyImuOrientation::FaceUp: return Orientation::FaceUp;
    case StickyImuOrientation::FaceDown: return Orientation::FaceDown;
    default: return Orientation::Unknown;
    }
}

AppEvent toHalEvent(InputEvent event)
{
    switch (event) {
    case InputEvent::PreviousPage: return AppEvent::PreviousPage;
    case InputEvent::NextPage: return AppEvent::NextPage;
    case InputEvent::RefreshPage: return AppEvent::RefreshPage;
    case InputEvent::OrientationChanged: return AppEvent::OrientationChanged;
    case InputEvent::ClockMinuteTick: return AppEvent::ClockMinuteTick;
    case InputEvent::EnterDeepSleep: return AppEvent::EnterDeepSleep;
    case InputEvent::SwipeLeft: return AppEvent::SwipeLeft;
    case InputEvent::SwipeRight: return AppEvent::SwipeRight;
    case InputEvent::Tap: return AppEvent::Tap;
    }
    return AppEvent::ClockMinuteTick;
}

bool fromHalEvent(AppEvent event, InputEvent &out)
{
    switch (event) {
    case AppEvent::PreviousPage: out = InputEvent::PreviousPage; return true;
    case AppEvent::NextPage: out = InputEvent::NextPage; return true;
    case AppEvent::RefreshPage: out = InputEvent::RefreshPage; return true;
    case AppEvent::OrientationChanged: out = InputEvent::OrientationChanged; return true;
    case AppEvent::ClockMinuteTick: out = InputEvent::ClockMinuteTick; return true;
    case AppEvent::EnterDeepSleep: out = InputEvent::EnterDeepSleep; return true;
    case AppEvent::SwipeLeft: out = InputEvent::SwipeLeft; return true;
    case AppEvent::SwipeRight: out = InputEvent::SwipeRight; return true;
    case AppEvent::Tap: out = InputEvent::Tap; return true;
    }
    return false;
}

void log_optional(const char *name, esp_err_t result)
{
    if (result != ESP_OK) {
        ESP_LOGW(kTag, "%s unavailable: %s", name, esp_err_to_name(result));
    }
}

}  // namespace

EspPlatform::EspPlatform(UiRenderer &renderer) : renderer_(renderer) {}

int64_t EspPlatform::nowUs()
{
    return esp_timer_get_time();
}

bool EspPlatform::waitEvent(InputEvent &event, TapPoint &tap, uint32_t timeout_ms)
{
    AppEvent hal_event = AppEvent::ClockMinuteTick;
    AppEventTap hal_tap;
    const TickType_t ticks = pdMS_TO_TICKS(timeout_ms);
    if (!app_event_wait(hal_event, ticks, &hal_tap)) {
        return false;
    }
    if (!fromHalEvent(hal_event, event)) {
        event = InputEvent::ClockMinuteTick;
    }
    tap.x = hal_tap.x;
    tap.y = hal_tap.y;
    return true;
}

void EspPlatform::completeEvent(InputEvent event)
{
    app_event_complete(toHalEvent(event));
}

void EspPlatform::clearSleepRequest()
{
    app_event_cancel_sleep();
}

void EspPlatform::setInputBusy(bool busy)
{
    app_event_set_busy(busy);
}

bool EspPlatform::present(const AppView &view)
{
    const int64_t start_us = esp_timer_get_time();
    if (!renderer_.render(view)) {
        return false;
    }
    const long long elapsed_ms =
        static_cast<long long>((esp_timer_get_time() - start_us) / 1000);
    if (view.screen == Screen::PoweredOff) {
        ESP_LOGI(kTag, "Page painted: POWER OFF / %s / %s (%s), elapsed=%lld ms",
                 layoutName(view.layout), view.poweroff_day ? "day" : "night",
                 renderer_.lastRefreshMode(), elapsed_ms);
    } else {
        ESP_LOGI(kTag, "Page painted: %s / %s (%s), elapsed=%lld ms",
                 screenName(view.screen), layoutName(view.layout),
                 renderer_.lastRefreshMode(), elapsed_ms);
    }
    return true;
}

void EspPlatform::displayStandby()
{
    const esp_err_t result = sticky_display_standby();
    if (result != ESP_OK) {
        ESP_LOGD(kTag, "Display standby failed: %s", esp_err_to_name(result));
    }
}

bool EspPlatform::soundEnabled()
{
    return sound_is_enabled();
}

bool EspPlatform::setSoundEnabled(bool enabled)
{
    return sound_set_enabled(enabled);
}

void EspPlatform::playSound(SoundCue cue)
{
    switch (cue) {
    case SoundCue::Tap: sound_play_tap(); break;
    case SoundCue::Key: sound_play_key(); break;
    case SoundCue::System: sound_play_system(); break;
    }
}

SensorSnapshot EspPlatform::readSensors(bool full)
{
    SensorSnapshot snapshot;

    BatteryReading battery;
    if (sticky_battery_read(battery) == ESP_OK) {
        snapshot.battery_ok = true;
        snapshot.battery_percent = battery.percent;
    }

    bool external_power = false;
    if (sticky_charger_read(external_power) == ESP_OK) {
        snapshot.charger_ok = true;
        snapshot.external_power = external_power;
    }

    if (full) {
        Sht40Reading sht;
        if (sticky_sht40_read(sht) == ESP_OK) {
            snapshot.sht_ok = true;
            snapshot.temperature_c = sht.temperature_c;
            snapshot.humidity_percent = sht.humidity_percent;
        }
        StickyImuState imu;
        if (sticky_imu_get_state(imu) == ESP_OK) {
            snapshot.imu_ok = true;
            snapshot.orientation = mapOrientation(imu.orientation);
        }
    }
    return snapshot;
}

bool EspPlatform::readOrientation(Orientation &orientation)
{
    StickyImuState imu;
    if (sticky_imu_get_state(imu) != ESP_OK) {
        return false;
    }
    orientation = mapOrientation(imu.orientation);
    return true;
}

void EspPlatform::delayMs(uint32_t ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms));
}

uint32_t EspPlatform::randomBelow(uint32_t n)
{
    return n == 0 ? 0 : esp_random() % n;
}

void EspPlatform::enterDeepSleep()
{
    log_optional("IMU stop", sticky_imu_stop_monitoring());
    log_optional("Touch stop", sticky_touch_stop());
    log_optional("Display sleep", sticky_display_sleep());
    sticky_power_enter_deep_sleep();  // [[noreturn]]
}

void EspPlatform::powerOff()
{
    log_optional("IMU stop", sticky_imu_stop_monitoring());
    log_optional("Touch stop", sticky_touch_stop());
    log_optional("Display sleep", sticky_display_sleep());
    sticky_power_power_off();  // [[noreturn]]
}
