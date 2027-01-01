/* inkstick — a small multi-function e-ink companion.
 *
 * Composition root only: initialize hardware in the documented order, wire the
 * deep modules (App, WiFi, Clock, UiRenderer/UiDisplay, EspPlatform) and run.
 * Screen logic, refresh scheduling, input routing and power flows live in
 * app.cpp; drawing lives in ui_renderer.cpp; WiFi in wifi_*.cpp; RTC/SNTP in
 * wall_clock.cpp / esp_clock.cpp.
 */
#include "app.h"
#include "app_event.h"
#include "assets.h"
#include "board.h"
#include "clock.h"
#include "esp_bit_defs.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_platform.h"
#include "esp_sleep.h"
#include "lan_service.h"
#include "nvs_flash.h"
#include "sound.h"
#include "sticky_battery.h"
#include "sticky_buzzer.h"
#include "sticky_buttons.h"
#include "sticky_charger.h"
#include "sticky_display.h"
#include "sticky_imu.h"
#include "sticky_power.h"
#include "sticky_rtc.h"
#include "sticky_sdcard.h"
#include "sticky_sht40.h"
#include "sticky_touch.h"
#include "ui_display.h"
#include "ui_renderer.h"
#include "wifi_setup.h"

namespace {

constexpr char kTag[] = "ink.app";

void init_optional(const char *name, esp_err_t result)
{
    if (result != ESP_OK) {
        ESP_LOGW(kTag, "%s unavailable: %s", name, esp_err_to_name(result));
    }
}

esp_err_t init_nvs()
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(kTag, "NVS needs erase: %s", esp_err_to_name(err));
        err = nvs_flash_erase();
        if (err != ESP_OK) {
            return err;
        }
        err = nvs_flash_init();
    }
    return err;
}

}  // namespace

extern "C" void app_main()
{
    esp_log_level_set("gpio", ESP_LOG_WARN);
    esp_log_level_set("sdspi_transaction", ESP_LOG_WARN);
    ESP_LOGI(kTag, "inkstick — DASHBOARD + SETTINGS + A LIGHT-DAY OF FACTS");
    sticky_power_log_wakeup_reason();

    // board -> SHT40 (display start-up temperature) -> display (SPI2) ->
    // SD (shares SPI2) -> events -> inputs -> NVS -> rest.
    ESP_ERROR_CHECK(board_init());
    init_optional("SHT40", sticky_sht40_init(board_sensor_i2c_bus()));
    ESP_ERROR_CHECK(sticky_display_init());
    init_optional("SD", sticky_sdcard_init());
    ESP_ERROR_CHECK(app_event_init());
    ESP_ERROR_CHECK(sticky_buttons_init());
    init_optional("Touch", sticky_touch_init());
    init_optional("NVS", init_nvs());

    const esp_err_t buzzer_result = sticky_buzzer_init();
    init_optional("Buzzer", buzzer_result);
    init_optional("Sound", sound_init());
    if (buzzer_result == ESP_OK &&
        (esp_sleep_get_wakeup_causes() & BIT(ESP_SLEEP_WAKEUP_EXT1)) != 0) {
        sound_play_system();  // deep-sleep wake beep; cold power-on stays quiet
    }

    init_optional("Charger", sticky_charger_init());
    init_optional("Battery", sticky_battery_init(board_sensor_i2c_bus()));
    init_optional("RTC", sticky_rtc_init(board_sensor_i2c_bus()));
    init_optional("IMU", sticky_imu_init(board_sensor_i2c_bus()));
    init_optional("IMU monitor", sticky_imu_start_monitoring());

    auto wifi = createWifiService();
    ESP_ERROR_CHECK(wifi != nullptr ? ESP_OK : ESP_ERR_NO_MEM);
    if (!wifi->init()) {
        ESP_LOGW(kTag, "WiFi unavailable");
    }

    auto clock = createClockService();
    ESP_ERROR_CHECK(clock != nullptr ? ESP_OK : ESP_ERR_NO_MEM);
    if (!clock->init()) {
        ESP_LOGW(kTag, "Clock init failed; time will be shown as --");
    }

    // LAN API (HTTP :80 + mDNS) starts after WiFi init; mDNS becomes visible
    // once the station gets an IP. Failure is non-fatal (manual IP fallback).
    auto lan = createLanService();
    ESP_ERROR_CHECK(lan != nullptr ? ESP_OK : ESP_ERR_NO_MEM);
    if (!lan->init(clock->config())) {
        ESP_LOGW(kTag, "LAN API unavailable");
    }

    ESP_ERROR_CHECK(assets_init());

    auto display = createUiDisplay();
    ESP_ERROR_CHECK(display != nullptr ? ESP_OK : ESP_ERR_NO_MEM);
    UiRenderer renderer(*display);
    EspPlatform platform(renderer);
    App app(platform, *wifi, *clock, *lan);
    app.run();
}
