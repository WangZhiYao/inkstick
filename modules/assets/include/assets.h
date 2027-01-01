#pragma once

#include <cstddef>
#include <cstdint>

#include "esp_err.h"

class Canvas;

// Read-only content for the menu, settings, power screens and the apps, packed
// into the `assets` flash partition (build/assets.bin, INKA container).
// Frame indices live in assets_manifest.h; this module maps semantic requests
// to frames in lightday.rle (52) and ui.rle (52).

// Production entry (esp_assets_partition.cpp): finds the `assets` partition,
// mmaps the INKA image and initializes both frame stores plus the DASHBOARD
// glyph atlas. The mapping stays alive for the lifetime of the firmware.
esp_err_t assets_init();

// Pure initializer over an already-mapped INKA image. Used by the partition
// adapter and host tests; validates the container and initializes the frame
// stores and glyph atlas atomically (prior state is kept on failure).
esp_err_t assets_init_from_image(const uint8_t *image, size_t size);

// A LIGHT-DAY OF FACTS: page 0..24 (00..23 facts, 24 arrival). When page 24 is
// requested with arrival_locked, the locked "STILL IN TRANSIT." frame is used.
// portrait selects the 480x800 frame set.
esp_err_t assets_deck(Canvas &logical, int page, bool portrait, bool arrival_locked = false);

// MENU: selected 0..1 (DASHBOARD / SETTINGS); portrait selects the 480x800
// set.
esp_err_t assets_menu(Canvas &logical, int selected, bool portrait);

// SETTINGS: selected 0..4 (WIFI / TIME / DEVICE / SOUND / ABOUT); sound_on
// selects the SOUND ON (true) or SOUND OFF (false) frame set.
esp_err_t assets_settings(Canvas &logical, int selected, bool portrait, bool sound_on = true);

// POWER OFF?: selected 0..1 (0 = POWER OFF, 1 = CANCEL).
esp_err_t assets_poweroff(Canvas &logical, int selected, bool portrait);

// POWER menu: selected 0..2 (0 = SLEEP, 1 = POWER OFF, 2 = CANCEL).
esp_err_t assets_power_menu(Canvas &logical, int selected, bool portrait);

// Page left on the panel after POWER OFF: day/night x one of 3 random titles.
// Day = white page (05:00-17:59 local), night = black page (18:00-04:59).
esp_err_t assets_poweroff_page(Canvas &logical, bool day, int variant, bool portrait);

// SLEEP page shown while in deep sleep (white SLEEPING.; AI wakes).
esp_err_t assets_sleep_page(Canvas &logical, bool portrait);

// ABOUT: landscape / portrait.
esp_err_t assets_about(Canvas &logical, bool portrait);

// DASHBOARD page static shell (labels/header/starfield); the firmware overlays the
// live clock, date, sensor values and footer with the glyph atlas.
esp_err_t assets_dashboard(Canvas &logical, bool portrait);
