#include "sound.h"

#include "esp_log.h"
#include "nvs.h"
#include "sticky_buzzer.h"

namespace {

constexpr char kTag[] = "ink.sound";
constexpr char kNvsNamespace[] = "inkstick";
constexpr char kNvsKeySound[] = "sound_on";
bool s_enabled = true;

}  // namespace

esp_err_t sound_init()
{
    s_enabled = true;
    nvs_handle_t handle = 0;
    if (nvs_open(kNvsNamespace, NVS_READONLY, &handle) == ESP_OK) {
        uint8_t value = 1;
        if (nvs_get_u8(handle, kNvsKeySound, &value) == ESP_OK) {
            s_enabled = value != 0;
        }
        nvs_close(handle);
    }
    ESP_LOGI(kTag, "Sound: %s", s_enabled ? "on" : "off");
    return ESP_OK;
}

bool sound_is_enabled()
{
    return s_enabled;
}

bool sound_set_enabled(bool enabled)
{
    s_enabled = enabled;

    nvs_handle_t handle = 0;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &handle) != ESP_OK) {
        ESP_LOGW(kTag, "NVS open failed; sound setting not persisted");
        ESP_LOGI(kTag, "Sound -> %s", enabled ? "on" : "off");
        return false;
    }

    bool persisted = false;
    if (nvs_set_u8(handle, kNvsKeySound, enabled ? 1 : 0) == ESP_OK) {
        const esp_err_t commit = nvs_commit(handle);
        if (commit == ESP_OK) {
            persisted = true;
        } else {
            ESP_LOGW(kTag, "NVS commit failed: %s", esp_err_to_name(commit));
        }
    } else {
        ESP_LOGW(kTag, "NVS save failed");
    }
    nvs_close(handle);
    ESP_LOGI(kTag, "Sound -> %s", enabled ? "on" : "off");
    return persisted;
}

void sound_play_tap()
{
    if (s_enabled) sticky_buzzer_tap();
}

void sound_play_key()
{
    if (s_enabled) sticky_buzzer_key();
}

void sound_play_system()
{
    if (s_enabled) sticky_buzzer_beep();
}
