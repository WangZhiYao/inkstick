#include "assets.h"

#include <cstdint>

#include "assets_manifest.h"
#include "assets_image.h"
#include "canvas.h"
#include "esp_err.h"
#include "esp_log.h"
#include "frame_store.h"
#include "glyph_font.h"

namespace {

constexpr char kTag[] = "ink.assets";

FrameStore s_deck;
FrameStore s_ui;

// The manifest is the single source of truth for the frame layout. These
// compile-time checks catch an accidental edit to one base/count that would
// silently shift later frames (the historical "POWER OFF? shows ABOUT" bug).
static_assert(assets_manifest::kMenuBase == 0, "ui.rle starts with MENU");
static_assert(assets_manifest::kSettingsBase ==
                  assets_manifest::kMenuBase + 2 * assets_manifest::kMenuFrames,
              "SETTINGS must follow MENU (landscape + portrait)");
static_assert(assets_manifest::kPowerOffBase ==
                  assets_manifest::kSettingsBase +
                      2 * assets_manifest::kSettingsFrames * assets_manifest::kSettingsStates,
              "POWER OFF? must follow SETTINGS (2 orientations x 2 SOUND states)");
static_assert(assets_manifest::kAboutBase ==
                  assets_manifest::kPowerOffBase + 2 * assets_manifest::kPowerOffFrames,
              "ABOUT must follow POWER OFF?");
static_assert(assets_manifest::kPowerOffPageBase == assets_manifest::kAboutBase + 2,
              "POWER OFF pages must follow ABOUT (landscape + portrait)");
static_assert(assets_manifest::kSleepBase ==
                  assets_manifest::kPowerOffPageBase +
                      2 * assets_manifest::kPowerOffPageVariants * 2,
              "SLEEP must follow POWER OFF pages (day/night x 3 variants x 2 orientations)");
static_assert(assets_manifest::kPowerMenuBase == assets_manifest::kSleepBase + 2,
              "POWER menu must follow SLEEP (landscape + portrait)");
static_assert(assets_manifest::kDashboardBase ==
                  assets_manifest::kPowerMenuBase + 2 * assets_manifest::kPowerMenuFrames,
              "DASHBOARD shell must follow POWER menu (landscape + portrait)");
static_assert(assets_manifest::kUiFrameCount ==
                  assets_manifest::kDashboardBase + 2,
              "ui.rle frame count must match the manifest layout");
static_assert(assets_manifest::kUiFrameCount == 52, "ui.rle has 52 frames");
static_assert(assets_manifest::kDeckCardCount == 25, "deck has HOUR 00..23 + arrival");
static_assert(assets_manifest::kDeckFrameCount == 52, "lightday.rle is frozen at 52 frames");
static_assert(assets_manifest::kDeckFrameCount == assets_manifest::kDeckCardCount * 2 + 2,
              "deck frames = 2 orientations x 25 cards + 2 locked arrival frames");

// Every generated index family must stay inside its blob.
static_assert(assets_manifest::menuIndex(assets_manifest::kMenuFrames - 1, true) <
                  assets_manifest::kUiFrameCount,
              "menu frames out of range");
static_assert(assets_manifest::settingsIndex(assets_manifest::kSettingsFrames - 1, true,
                                             false) < assets_manifest::kUiFrameCount,
              "settings frames out of range");
static_assert(assets_manifest::powerOffIndex(assets_manifest::kPowerOffFrames - 1, true) <
                  assets_manifest::kUiFrameCount,
              "poweroff confirm frames out of range");
static_assert(assets_manifest::aboutIndex(true) < assets_manifest::kUiFrameCount,
              "about frames out of range");
static_assert(assets_manifest::powerOffPageIndex(false,
                                                 assets_manifest::kPowerOffPageVariants - 1,
                                                 true) < assets_manifest::kUiFrameCount,
              "poweroff page frames out of range");
static_assert(assets_manifest::sleepPageIndex(true) < assets_manifest::kUiFrameCount,
              "sleep frames out of range");
static_assert(assets_manifest::powerMenuIndex(assets_manifest::kPowerMenuFrames - 1, true) ==
                  assets_manifest::kDashboardBase - 1,
              "power menu must precede the DASHBOARD shell");
static_assert(assets_manifest::dashboardIndex(true) == assets_manifest::kUiFrameCount - 1,
              "DASHBOARD shell must be the last ui.rle frame family");
static_assert(assets_manifest::deckIndex(assets_manifest::kDeckCardCount - 1, true, true) ==
                  assets_manifest::kDeckFrameCount - 1,
              "locked portrait arrival must be the last deck frame");

bool correct_canvas(const Canvas &canvas, bool portrait)
{
    return portrait ? (canvas.width() == 480 && canvas.height() == 800 &&
                       canvas.stride() == 120)
                    : (canvas.width() == 800 && canvas.height() == 480 &&
                       canvas.stride() == 200);
}

}  // namespace

esp_err_t assets_init_from_image(const uint8_t *image, size_t image_size)
{
    assets_image::Image parsed;
    const char *reason = nullptr;
    if (!assets_image::parse(image, image_size, parsed, &reason)) {
        ESP_LOGE(kTag, "assets image rejected: %s",
                 reason != nullptr ? reason : "unknown error");
        return ESP_ERR_INVALID_STATE;
    }
    const assets_image::Entry *deck_entry =
        assets_image::find(parsed, assets_image::EntryId::DeckRle);
    const assets_image::Entry *ui_entry =
        assets_image::find(parsed, assets_image::EntryId::UiRle);
    const assets_image::Entry *glyph_entry =
        assets_image::find(parsed, assets_image::EntryId::GlyphAtlas);
    if (deck_entry == nullptr || ui_entry == nullptr || glyph_entry == nullptr) {
        ESP_LOGE(kTag, "assets image missing required entries (deck=%s ui=%s glyphs=%s)",
                 deck_entry != nullptr ? "ok" : "missing",
                 ui_entry != nullptr ? "ok" : "missing",
                 glyph_entry != nullptr ? "ok" : "missing");
        return ESP_ERR_NOT_FOUND;
    }

    // Parse both frame blobs into temporaries and commit only after both pass,
    // so a failed init can never leave one asset set updated and the other stale.
    FrameStore deck;
    FrameStore ui;
    esp_err_t result = frame_store_init(deck, deck_entry->data,
                                        deck_entry->data + deck_entry->size,
                                        "lightday.rle");
    if (result != ESP_OK) {
        return result;
    }
    result = frame_store_init(ui, ui_entry->data, ui_entry->data + ui_entry->size,
                              "ui.rle");
    if (result != ESP_OK) {
        return result;
    }
    if (!assets_manifest::validDeckCount(frame_store_count(deck)) ||
        !assets_manifest::validUiCount(frame_store_count(ui))) {
        ESP_LOGE(kTag, "unexpected asset counts: deck=%d (want %d), ui=%d (want %d)",
                 frame_store_count(deck), assets_manifest::kDeckFrameCount,
                 frame_store_count(ui), assets_manifest::kUiFrameCount);
        return ESP_ERR_INVALID_STATE;
    }
    if (!glyph_font_init_from_atlas(glyph_entry->data, glyph_entry->size)) {
        ESP_LOGE(kTag, "glyph atlas rejected (entry %u bytes)",
                 static_cast<unsigned>(glyph_entry->size));
        return ESP_ERR_INVALID_STATE;
    }
    s_deck = deck;
    s_ui = ui;
    ESP_LOGI(kTag, "assets image: %d entries, %u bytes (deck + ui + glyph atlas)",
             parsed.entry_count, static_cast<unsigned>(parsed.size));
    return ESP_OK;
}

esp_err_t assets_deck(Canvas &logical, int page, bool portrait, bool arrival_locked)
{
    if (page < 0 || page >= assets_manifest::kDeckCardCount ||
        !correct_canvas(logical, portrait)) {
        return ESP_ERR_INVALID_ARG;
    }
    // 0..23 facts, 24 arrival (25/51 when locked); portrait base is 26.
    return frame_store_render(
        s_deck, assets_manifest::deckIndex(page, portrait, arrival_locked), logical);
}

esp_err_t assets_menu(Canvas &logical, int selected, bool portrait)
{
    if (selected < 0 || selected >= assets_manifest::kMenuFrames ||
        !correct_canvas(logical, portrait)) {
        return ESP_ERR_INVALID_ARG;
    }
    return frame_store_render(s_ui, assets_manifest::menuIndex(selected, portrait), logical);
}

esp_err_t assets_settings(Canvas &logical, int selected, bool portrait, bool sound_on)
{
    if (selected < 0 || selected >= assets_manifest::kSettingsFrames ||
        !correct_canvas(logical, portrait)) {
        return ESP_ERR_INVALID_ARG;
    }
    return frame_store_render(
        s_ui, assets_manifest::settingsIndex(selected, portrait, sound_on), logical);
}

esp_err_t assets_poweroff(Canvas &logical, int selected, bool portrait)
{
    // 0 = POWER OFF (top row), 1 = CANCEL (bottom row, default).
    if (selected < 0 || selected >= assets_manifest::kPowerOffFrames ||
        !correct_canvas(logical, portrait)) {
        return ESP_ERR_INVALID_ARG;
    }
    return frame_store_render(
        s_ui, assets_manifest::powerOffIndex(selected, portrait), logical);
}

esp_err_t assets_power_menu(Canvas &logical, int selected, bool portrait)
{
    // 0 = SLEEP (default), 1 = POWER OFF, 2 = CANCEL.
    if (selected < 0 || selected >= assets_manifest::kPowerMenuFrames ||
        !correct_canvas(logical, portrait)) {
        return ESP_ERR_INVALID_ARG;
    }
    return frame_store_render(
        s_ui, assets_manifest::powerMenuIndex(selected, portrait), logical);
}

esp_err_t assets_about(Canvas &logical, bool portrait)
{
    if (!correct_canvas(logical, portrait)) {
        return ESP_ERR_INVALID_ARG;
    }
    return frame_store_render(s_ui, assets_manifest::aboutIndex(portrait), logical);
}

esp_err_t assets_poweroff_page(Canvas &logical, bool day, int variant, bool portrait)
{
    if (variant < 0 || variant >= assets_manifest::kPowerOffPageVariants ||
        !correct_canvas(logical, portrait)) {
        return ESP_ERR_INVALID_ARG;
    }
    return frame_store_render(
        s_ui, assets_manifest::powerOffPageIndex(day, variant, portrait), logical);
}

esp_err_t assets_sleep_page(Canvas &logical, bool portrait)
{
    if (!correct_canvas(logical, portrait)) {
        return ESP_ERR_INVALID_ARG;
    }
    return frame_store_render(s_ui, assets_manifest::sleepPageIndex(portrait), logical);
}

esp_err_t assets_dashboard(Canvas &logical, bool portrait)
{
    if (!correct_canvas(logical, portrait)) {
        return ESP_ERR_INVALID_ARG;
    }
    return frame_store_render(s_ui, assets_manifest::dashboardIndex(portrait), logical);
}
