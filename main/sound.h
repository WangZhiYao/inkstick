#pragma once

#include "esp_err.h"

// Interface sound: tap/key tones + system beeps, with a persisted ON/OFF switch
// (NVS namespace "inkstick", key "sound_on"; default ON). app_main initializes
// NVS before calling sound_init().
esp_err_t sound_init();
bool sound_is_enabled();
// Updates the in-RAM state and persists it. Returns true only when the NVS
// write + commit succeeded; the in-RAM state still changes so audio works for
// the current boot even if persistence fails.
bool sound_set_enabled(bool enabled);

void sound_play_tap();     // touch tap / swipe
void sound_play_key();     // physical key
void sound_play_system();  // arrival / sleep / power-off / wake
