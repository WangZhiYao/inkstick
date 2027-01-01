// Host tests for assets.cpp + assets_manifest.h against the real RLE blobs.
// Every semantic request is compared byte-for-byte with the frame at the
// manifest index (decoded independently from the blob), the full frame space is
// checked for exact coverage, and real-art invariants (selection bars, SOUND
// on/off, day/night, arrival lock) verify the manifest indices point at the
// intended visual frames.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "app_types.h"
#include "assets.h"
#include "assets_image.h"
#include "assets_manifest.h"
#include "canvas.h"
#include "ui_test_helpers.h"

extern "C" {
extern const uint8_t lightday_rle_start[] asm("_binary_lightday_rle_start");
extern const uint8_t lightday_rle_end[] asm("_binary_lightday_rle_end");
extern const uint8_t ui_rle_start[] asm("_binary_ui_rle_start");
extern const uint8_t ui_rle_end[] asm("_binary_ui_rle_end");
extern const uint8_t assets_bin_start[] asm("_binary_assets_bin_start");
extern const uint8_t assets_bin_end[] asm("_binary_assets_bin_end");
}

namespace {

struct LogicalFrame {
    std::vector<uint8_t> bytes;
    Canvas canvas;

    explicit LogicalFrame(bool portrait)
        : bytes(kLogicalBytes, 0U),
          canvas(portrait ? 480 : 800, portrait ? 800 : 480, bytes.data(), bytes.size())
    {
    }
};

RawFrameBlob g_ui_blob;
RawFrameBlob g_deck_blob;
std::vector<std::vector<uint8_t>> g_ui_frames;
std::vector<std::vector<uint8_t>> g_deck_frames;

bool loadFrames(const RawFrameBlob &blob, std::vector<std::vector<uint8_t>> &frames)
{
    frames.resize(static_cast<size_t>(blob.count));
    for (int i = 0; i < blob.count; ++i) {
        if (!decodeRawFrame(blob, i, frames[static_cast<size_t>(i)])) {
            return false;
        }
    }
    return true;
}

void expectFrame(const LogicalFrame &actual, const std::vector<uint8_t> &expected,
                 const char *context)
{
    if (!frameEqual(actual.bytes.data(), expected.data(), kLogicalBytes)) {
        std::fprintf(stderr, "FAIL: %s: asset frame differs from expected RLE frame\n",
                     context);
        ++g_failures;
    }
}

void recordIndex(std::vector<int> &seen, int index, const char *context)
{
    if (index < 0 || index >= static_cast<int>(seen.size())) {
        std::fprintf(stderr, "FAIL: %s: manifest index %d out of range\n", context, index);
        ++g_failures;
        return;
    }
    if (seen[static_cast<size_t>(index)] != 0) {
        std::fprintf(stderr, "FAIL: %s: manifest index %d covered more than once\n",
                     context, index);
        ++g_failures;
    }
    ++seen[static_cast<size_t>(index)];
}

void checkBand(const std::vector<uint8_t> &frame, int width, int height, int selected_row,
               int row_count, const int *row_y, int row_h, int x0, int x1,
               const char *context)
{
    for (int row = 0; row < row_count; ++row) {
        const int y0 = row_y[row];
        const int y1 = y0 + row_h;
        const double white = whiteFraction(frame.data(), width, height, x0, y0, x1, y1);
        const double black = blackFraction(frame.data(), width, height, x0, y0, x1, y1);
        if (row == selected_row) {
            if (white < 0.6) {
                std::fprintf(stderr,
                             "FAIL: %s row %d: selected bar expected white, white=%.2f\n",
                             context, row, white);
                ++g_failures;
            }
        } else if (black < 0.5) {
            std::fprintf(stderr,
                         "FAIL: %s row %d: unselected row expected dark, black=%.2f\n",
                         context, row, black);
            ++g_failures;
        }
    }
}

bool framesDiffer(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b)
{
    return !frameEqual(a.data(), b.data(), kLogicalBytes);
}

size_t assetsImageSize()
{
    return static_cast<size_t>(assets_bin_end - assets_bin_start);
}

void writeLe32(std::vector<uint8_t> &bytes, size_t offset, uint32_t value)
{
    CHECK(offset + 4 <= bytes.size());
    if (offset + 4 > bytes.size()) {
        return;
    }
    bytes[offset] = static_cast<uint8_t>(value & 0xFFU);
    bytes[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFFU);
    bytes[offset + 2] = static_cast<uint8_t>((value >> 16) & 0xFFU);
    bytes[offset + 3] = static_cast<uint8_t>((value >> 24) & 0xFFU);
}

void testBlobHeadersMatchManifest()
{
    CHECK(parseRawBlob(ui_rle_start, ui_rle_end, g_ui_blob));
    CHECK(parseRawBlob(lightday_rle_start, lightday_rle_end, g_deck_blob));
    CHECK_EQ(g_ui_blob.count, assets_manifest::kUiFrameCount);
    CHECK_EQ(g_deck_blob.count, assets_manifest::kDeckFrameCount);
    CHECK_EQ(g_ui_blob.count, 52);
    CHECK_EQ(g_deck_blob.count, 52);
    CHECK(assets_manifest::validUiCount(g_ui_blob.count));
    CHECK(assets_manifest::validDeckCount(g_deck_blob.count));
    CHECK_EQ(g_ui_blob.frame_size, 96000U);
    CHECK_EQ(g_deck_blob.frame_size, 96000U);
    CHECK_EQ(g_ui_blob.offsets.size(), 53U);
    CHECK_EQ(g_deck_blob.offsets.size(), 53U);
    CHECK(loadFrames(g_ui_blob, g_ui_frames));
    CHECK(loadFrames(g_deck_blob, g_deck_frames));
    CHECK_EQ(g_ui_frames.size(), 52U);
    CHECK_EQ(g_deck_frames.size(), 52U);
}

void testAssetsImageValidation()
{
    assets_image::Image image;
    const char *reason = nullptr;
    CHECK(assets_image::parse(assets_bin_start, assetsImageSize(), image, &reason));
    CHECK_EQ(image.entry_count, 3);
    const assets_image::Entry *deck =
        assets_image::find(image, assets_image::EntryId::DeckRle);
    const assets_image::Entry *ui =
        assets_image::find(image, assets_image::EntryId::UiRle);
    const assets_image::Entry *glyphs =
        assets_image::find(image, assets_image::EntryId::GlyphAtlas);
    CHECK(deck != nullptr);
    CHECK(ui != nullptr);
    CHECK(glyphs != nullptr);
    if (deck != nullptr && ui != nullptr && glyphs != nullptr) {
        CHECK_EQ(deck->size, static_cast<uint32_t>(lightday_rle_end - lightday_rle_start));
        CHECK_EQ(ui->size, static_cast<uint32_t>(ui_rle_end - ui_rle_start));
        CHECK(std::memcmp(deck->data, lightday_rle_start, deck->size) == 0);
        CHECK(std::memcmp(ui->data, ui_rle_start, ui->size) == 0);
        CHECK(assets_image::crc32(deck->data, deck->size) != 0U);
    }

    // Malformed containers must fail closed and never initialize the stores.
    std::vector<uint8_t> badMagic(assets_bin_start, assets_bin_end);
    badMagic[0] = 'X';
    CHECK(!assets_image::parse(badMagic.data(), badMagic.size(), image, &reason));
    CHECK(assets_init_from_image(badMagic.data(), badMagic.size()) != ESP_OK);

    std::vector<uint8_t> badVersion(assets_bin_start, assets_bin_end);
    badVersion[4] = 2;
    CHECK(!assets_image::parse(badVersion.data(), badVersion.size(), image, &reason));

    std::vector<uint8_t> zeroEntries(assets_bin_start, assets_bin_end);
    zeroEntries[5] = 0;
    CHECK(!assets_image::parse(zeroEntries.data(), zeroEntries.size(), image, &reason));

    CHECK(!assets_image::parse(assets_bin_start, assetsImageSize() - 1, image, &reason));
    CHECK(!assets_image::parse(assets_bin_start, 4, image, &reason));
    CHECK(!assets_image::parse(nullptr, 0, image, &reason));

    std::vector<uint8_t> badCrc(assets_bin_start, assets_bin_end);
    badCrc.back() ^= 0xFFU;
    CHECK(!assets_image::parse(badCrc.data(), badCrc.size(), image, &reason));

    std::vector<uint8_t> badOffset(assets_bin_start, assets_bin_end);
    writeLe32(badOffset, assets_image::kHeaderBytes + 4, 0xFFFFFFF0U);
    CHECK(!assets_image::parse(badOffset.data(), badOffset.size(), image, &reason));

    std::vector<uint8_t> badIds(assets_bin_start, assets_bin_end);
    badIds[assets_image::kHeaderBytes + assets_image::kEntryBytes] = 0;
    CHECK(!assets_image::parse(badIds.data(), badIds.size(), image, &reason));

    // A well-formed container without the glyph entry parses but cannot
    // initialize the asset set.
    std::vector<uint8_t> missingGlyphs(assets_bin_start, assets_bin_end);
    missingGlyphs[assets_image::kHeaderBytes + 2 * assets_image::kEntryBytes] = 9;
    CHECK(assets_image::parse(missingGlyphs.data(), missingGlyphs.size(), image, &reason));
    CHECK_EQ(assets_init_from_image(missingGlyphs.data(), missingGlyphs.size()),
             ESP_ERR_NOT_FOUND);
}

void testPreInitFailure()
{
    LogicalFrame land(false);
    LogicalFrame port(true);
    CHECK(assets_menu(land.canvas, 0, false) != ESP_OK);
    CHECK(assets_deck(land.canvas, 0, false) != ESP_OK);
    CHECK(assets_settings(land.canvas, 0, false) != ESP_OK);
    CHECK(assets_poweroff(land.canvas, 1, false) != ESP_OK);
    CHECK(assets_power_menu(land.canvas, 0, false) != ESP_OK);
    CHECK(assets_about(land.canvas, false) != ESP_OK);
    CHECK(assets_poweroff_page(land.canvas, true, 0, false) != ESP_OK);
    CHECK(assets_sleep_page(land.canvas, false) != ESP_OK);
    CHECK(assets_dashboard(land.canvas, false) != ESP_OK);
    CHECK(assets_dashboard(port.canvas, true) != ESP_OK);
    CHECK(assets_menu(port.canvas, 0, true) != ESP_OK);

    CHECK_EQ(assets_init_from_image(assets_bin_start, assetsImageSize()), ESP_OK);
    CHECK_EQ(assets_init_from_image(assets_bin_start, assetsImageSize()), ESP_OK);

    // A rejected image after a successful init must leave the loaded frames
    // usable (no partial overwrite).
    std::vector<uint8_t> badMagic(assets_bin_start, assets_bin_end);
    badMagic[0] = 'X';
    CHECK(assets_init_from_image(badMagic.data(), badMagic.size()) != ESP_OK);
    CHECK_EQ(assets_menu(land.canvas, 0, false), ESP_OK);
}

void testMenu()
{
    std::vector<int> seen(assets_manifest::kUiFrameCount, 0);
    LogicalFrame land(false);
    LogicalFrame port(true);
    const int land_rows[2] = {180, 284};
    const int port_rows[2] = {210, 314};
    for (int selected = 0; selected < assets_manifest::kMenuFrames; ++selected) {
        char context[64];
        std::snprintf(context, sizeof(context), "menu land selected=%d", selected);
        CHECK_EQ(assets_menu(land.canvas, selected, false), ESP_OK);
        const int land_index = assets_manifest::menuIndex(selected, false);
        recordIndex(seen, land_index, context);
        expectFrame(land, g_ui_frames[static_cast<size_t>(land_index)], context);
        checkBand(land.bytes, 800, 480, selected, 2, land_rows, 96, 36, 764, context);

        std::snprintf(context, sizeof(context), "menu portrait selected=%d", selected);
        CHECK_EQ(assets_menu(port.canvas, selected, true), ESP_OK);
        const int port_index = assets_manifest::menuIndex(selected, true);
        recordIndex(seen, port_index, context);
        expectFrame(port, g_ui_frames[static_cast<size_t>(port_index)], context);
        checkBand(port.bytes, 480, 800, selected, 2, port_rows, 86, 28, 452, context);
    }
    for (int index = 0; index < assets_manifest::kMenuBase + 2 * assets_manifest::kMenuFrames;
         ++index) {
        CHECK_EQ(seen[static_cast<size_t>(index)], 1);
    }
    CHECK(framesDiffer(g_ui_frames[0], g_ui_frames[1]));
    CHECK(framesDiffer(g_ui_frames[2], g_ui_frames[3]));
    CHECK(framesDiffer(g_ui_frames[0], g_ui_frames[2]));
}

void testSettings()
{
    std::vector<int> seen(assets_manifest::kUiFrameCount, 0);
    LogicalFrame land(false);
    LogicalFrame port(true);
    const int land_rows[4] = {148, 218, 288, 358};
    const int port_rows[5] = {166, 236, 306, 376, 446};
    for (int portrait = 0; portrait < 2; ++portrait) {
        LogicalFrame &frame = portrait != 0 ? port : land;
        for (int sound = 0; sound < 2; ++sound) {
            for (int selected = 0; selected < assets_manifest::kSettingsFrames; ++selected) {
                char context[80];
                std::snprintf(context, sizeof(context),
                              "settings %s sound=%d selected=%d",
                              portrait != 0 ? "portrait" : "landscape", sound, selected);
                CHECK_EQ(assets_settings(frame.canvas, selected, portrait != 0, sound != 0),
                         ESP_OK);
                const int index =
                    assets_manifest::settingsIndex(selected, portrait != 0, sound != 0);
                recordIndex(seen, index, context);
                expectFrame(frame, g_ui_frames[static_cast<size_t>(index)], context);
                if (portrait != 0) {
                    checkBand(frame.bytes, 480, 800, selected, 5, port_rows, 64, 30, 450,
                              context);
                } else {
                    // Four visible rows: ABOUT scrolls the window to start at
                    // row 1, so selected row 4 is drawn in slot 3.
                    const int start = selected >= 4 ? selected - 3 : 0;
                    const int selected_slot = selected - start;
                    checkBand(frame.bytes, 800, 480, selected_slot, 4, land_rows, 60, 36,
                              764,
                              context);
                }
            }
        }
    }
    // SETTINGS owns a contiguous range; no other frame may be hit.
    const int settings_base = assets_manifest::kSettingsBase;
    const int settings_count =
        2 * assets_manifest::kSettingsFrames * assets_manifest::kSettingsStates;
    for (int i = 0; i < assets_manifest::kUiFrameCount; ++i) {
        const bool in_settings = i >= settings_base && i < settings_base + settings_count;
        CHECK_EQ(seen[static_cast<size_t>(i)], in_settings ? 1 : 0);
    }
    // SOUND ON/OFF must pick different frames (currently only the ON/OFF text
    // differs, so just requiring a non-zero difference is deliberate).
    for (int portrait = 0; portrait < 2; ++portrait) {
        for (int selected = 0; selected < assets_manifest::kSettingsFrames; ++selected) {
            const int on_index = assets_manifest::settingsIndex(selected, portrait != 0, true);
            const int off_index =
                assets_manifest::settingsIndex(selected, portrait != 0, false);
            CHECK_NE(on_index, off_index);
            CHECK(framesDiffer(g_ui_frames[static_cast<size_t>(on_index)],
                               g_ui_frames[static_cast<size_t>(off_index)]));
        }
    }
}

void testPowerOffConfirm()
{
    std::vector<int> seen(assets_manifest::kUiFrameCount, 0);
    LogicalFrame land(false);
    LogicalFrame port(true);
    const int land_rows[2] = {286, 358};
    const int port_rows[2] = {330, 432};
    for (int selected = 0; selected < assets_manifest::kPowerOffFrames; ++selected) {
        // 0 = POWER OFF (top row), 1 = CANCEL (bottom row, default).
        char context[64];
        std::snprintf(context, sizeof(context), "poweroff land selected=%d", selected);
        CHECK_EQ(assets_poweroff(land.canvas, selected, false), ESP_OK);
        const int land_index = assets_manifest::powerOffIndex(selected, false);
        recordIndex(seen, land_index, context);
        expectFrame(land, g_ui_frames[static_cast<size_t>(land_index)], context);
        checkBand(land.bytes, 800, 480, selected, 2, land_rows, 60, 36, 764, context);

        std::snprintf(context, sizeof(context), "poweroff portrait selected=%d", selected);
        CHECK_EQ(assets_poweroff(port.canvas, selected, true), ESP_OK);
        const int port_index = assets_manifest::powerOffIndex(selected, true);
        recordIndex(seen, port_index, context);
        expectFrame(port, g_ui_frames[static_cast<size_t>(port_index)], context);
        checkBand(port.bytes, 480, 800, selected, 2, port_rows, 78, 28, 452, context);
    }
    CHECK_EQ(seen[assets_manifest::powerOffIndex(0, false)], 1);
    CHECK_EQ(seen[assets_manifest::powerOffIndex(1, false)], 1);
    CHECK_EQ(seen[assets_manifest::powerOffIndex(0, true)], 1);
    CHECK_EQ(seen[assets_manifest::powerOffIndex(1, true)], 1);
}

void testPowerMenu()
{
    std::vector<int> seen(assets_manifest::kUiFrameCount, 0);
    LogicalFrame land(false);
    LogicalFrame port(true);
    const int land_rows[3] = {196, 268, 340};
    const int port_rows[3] = {210, 304, 398};
    for (int selected = 0; selected < assets_manifest::kPowerMenuFrames; ++selected) {
        char context[64];
        std::snprintf(context, sizeof(context), "power menu land selected=%d", selected);
        CHECK_EQ(assets_power_menu(land.canvas, selected, false), ESP_OK);
        const int land_index = assets_manifest::powerMenuIndex(selected, false);
        recordIndex(seen, land_index, context);
        expectFrame(land, g_ui_frames[static_cast<size_t>(land_index)], context);
        checkBand(land.bytes, 800, 480, selected, 3, land_rows, 64, 36, 764, context);

        std::snprintf(context, sizeof(context), "power menu portrait selected=%d", selected);
        CHECK_EQ(assets_power_menu(port.canvas, selected, true), ESP_OK);
        const int port_index = assets_manifest::powerMenuIndex(selected, true);
        recordIndex(seen, port_index, context);
        expectFrame(port, g_ui_frames[static_cast<size_t>(port_index)], context);
        checkBand(port.bytes, 480, 800, selected, 3, port_rows, 86, 28, 452, context);
    }
    CHECK_EQ(seen[assets_manifest::powerMenuIndex(0, false)], 1);
    CHECK_EQ(seen[assets_manifest::powerMenuIndex(1, false)], 1);
    CHECK_EQ(seen[assets_manifest::powerMenuIndex(2, false)], 1);
    CHECK_EQ(seen[assets_manifest::powerMenuIndex(0, true)], 1);
    CHECK_EQ(seen[assets_manifest::powerMenuIndex(1, true)], 1);
    CHECK_EQ(seen[assets_manifest::powerMenuIndex(2, true)], 1);
}

void testAboutSleepAndPowerOffPages()
{
    LogicalFrame land(false);
    LogicalFrame port(true);

    // ABOUT.
    CHECK_EQ(assets_about(land.canvas, false), ESP_OK);
    expectFrame(land, g_ui_frames[static_cast<size_t>(assets_manifest::aboutIndex(false))],
                "about landscape");
    CHECK_EQ(assets_about(port.canvas, true), ESP_OK);
    expectFrame(port, g_ui_frames[static_cast<size_t>(assets_manifest::aboutIndex(true))],
                "about portrait");
    CHECK(framesDiffer(g_ui_frames[static_cast<size_t>(assets_manifest::aboutIndex(false))],
                       g_ui_frames[static_cast<size_t>(assets_manifest::aboutIndex(true))]));

    // SLEEP: white "SLEEPING." page.
    CHECK_EQ(assets_sleep_page(land.canvas, false), ESP_OK);
    const int sleep_land = assets_manifest::sleepPageIndex(false);
    expectFrame(land, g_ui_frames[static_cast<size_t>(sleep_land)], "sleep landscape");
    CHECK(whiteFraction(land.bytes.data(), 800, 480, 0, 0, 800, 480) > 0.6);
    CHECK_EQ(assets_sleep_page(port.canvas, true), ESP_OK);
    const int sleep_port = assets_manifest::sleepPageIndex(true);
    expectFrame(port, g_ui_frames[static_cast<size_t>(sleep_port)], "sleep portrait");
    CHECK(whiteFraction(port.bytes.data(), 480, 800, 0, 0, 480, 800) > 0.6);
    CHECK(framesDiffer(g_ui_frames[static_cast<size_t>(sleep_land)],
                       g_ui_frames[static_cast<size_t>(sleep_port)]));

    // SLEEP footer readability: 12 px DarkGray copy in both orientations; the
    // old 10/11 px LightGray footer must not come back.
    auto countGray = [](const LogicalFrame &frame, int width, int height, int x0,
                        int y0, int x1, int y1, uint8_t gray) {
        int count = 0;
        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                if (pixelAt(frame.bytes.data(), width, height, x, y) == gray) {
                    ++count;
                }
            }
        }
        return count;
    };
    CHECK(countGray(land, 800, 480, 36, 450, 766, 466, 1) >= 400);
    CHECK_EQ(countGray(land, 800, 480, 36, 450, 766, 466, 2), 0);
    CHECK(countGray(port, 480, 800, 30, 732, 449, 746, 1) >= 300);
    CHECK_EQ(countGray(port, 480, 800, 30, 732, 449, 746, 2), 0);

    // POWER OFF closing pages: day (white) / night (black) x 3 titles x 2
    // orientations, plus pairwise-distinct variants.
    for (int portrait = 0; portrait < 2; ++portrait) {
        LogicalFrame &frame = portrait != 0 ? port : land;
        const int width = portrait != 0 ? 480 : 800;
        const int height = portrait != 0 ? 800 : 480;
        for (int day = 0; day < 2; ++day) {
            std::vector<int> variant_indices;
            for (int variant = 0; variant < assets_manifest::kPowerOffPageVariants;
                 ++variant) {
                char context[80];
                std::snprintf(context, sizeof(context),
                              "poweroff page %s day=%d variant=%d portrait=%d",
                              day != 0 ? "day" : "night", day, variant, portrait);
                CHECK_EQ(assets_poweroff_page(frame.canvas, day != 0, variant,
                                              portrait != 0),
                         ESP_OK);
                const int index =
                    assets_manifest::powerOffPageIndex(day != 0, variant, portrait != 0);
                expectFrame(frame, g_ui_frames[static_cast<size_t>(index)], context);
                variant_indices.push_back(index);
                if (day != 0) {
                    const double white =
                        whiteFraction(frame.bytes.data(), width, height, 0, 0, width, height);
                    if (white < 0.6) {
                        std::fprintf(stderr, "FAIL: %s: day page not mostly white (%.2f)\n",
                                     context, white);
                        ++g_failures;
                    }
                } else {
                    const double black =
                        blackFraction(frame.bytes.data(), width, height, 0, 0, width, height);
                    if (black < 0.6) {
                        std::fprintf(stderr, "FAIL: %s: night page not mostly black (%.2f)\n",
                                     context, black);
                        ++g_failures;
                    }
                }
            }
            for (size_t a = 0; a < variant_indices.size(); ++a) {
                for (size_t b = a + 1; b < variant_indices.size(); ++b) {
                    CHECK(framesDiffer(
                        g_ui_frames[static_cast<size_t>(variant_indices[a])],
                        g_ui_frames[static_cast<size_t>(variant_indices[b])]));
                }
            }
        }
    }
}

void testDeck()
{
    std::vector<int> seen(assets_manifest::kDeckFrameCount, 0);
    LogicalFrame land(false);
    LogicalFrame port(true);
    const int decks = assets_manifest::kDeckCardCount;
    for (int portrait = 0; portrait < 2; ++portrait) {
        LogicalFrame &frame = portrait != 0 ? port : land;
        for (int page = 0; page < decks; ++page) {
            char context[80];
            std::snprintf(context, sizeof(context), "deck %s page=%d",
                          portrait != 0 ? "portrait" : "landscape", page);
            CHECK_EQ(assets_deck(frame.canvas, page, portrait != 0, false), ESP_OK);
            const int index = assets_manifest::deckIndex(page, portrait != 0, false);
            recordIndex(seen, index, context);
            expectFrame(frame, g_deck_frames[static_cast<size_t>(index)], context);
        }
        // Locked flag is honoured only for the arrival page (24).
        for (int page : {0, 5, 23}) {
            CHECK_EQ(assets_deck(frame.canvas, page, portrait != 0, true), ESP_OK);
            const int index = assets_manifest::deckIndex(page, portrait != 0, true);
            expectFrame(frame, g_deck_frames[static_cast<size_t>(index)],
                        "deck non-arrival ignores locked");
        }
        char context[64];
        std::snprintf(context, sizeof(context), "deck %s arrival locked",
                      portrait != 0 ? "portrait" : "landscape");
        CHECK_EQ(assets_deck(frame.canvas, decks - 1, portrait != 0, true), ESP_OK);
        const int locked_index = assets_manifest::deckIndex(decks - 1, portrait != 0, true);
        recordIndex(seen, locked_index, context);
        expectFrame(frame, g_deck_frames[static_cast<size_t>(locked_index)], context);
    }
    for (int i = 0; i < assets_manifest::kDeckFrameCount; ++i) {
        CHECK_EQ(seen[static_cast<size_t>(i)], 1);
    }

    // Arrival visual semantics: unlocked = light page, locked = dark page.
    for (int portrait = 0; portrait < 2; ++portrait) {
        const int width = portrait != 0 ? 480 : 800;
        const int height = portrait != 0 ? 800 : 480;
        const int unlocked = assets_manifest::deckIndex(decks - 1, portrait != 0, false);
        const int locked = assets_manifest::deckIndex(decks - 1, portrait != 0, true);
        CHECK_NE(unlocked, locked);
        CHECK(framesDiffer(g_deck_frames[static_cast<size_t>(unlocked)],
                           g_deck_frames[static_cast<size_t>(locked)]));
        CHECK(whiteFraction(g_deck_frames[static_cast<size_t>(unlocked)].data(), width,
                            height, 0, 0, width, height) > 0.6);
        CHECK(blackFraction(g_deck_frames[static_cast<size_t>(locked)].data(), width,
                            height, 0, 0, width, height) > 0.6);
    }

    // Spot-check page ordering/content differences.
    CHECK(framesDiffer(g_deck_frames[0], g_deck_frames[1]));
    CHECK(framesDiffer(g_deck_frames[0], g_deck_frames[26]));
    CHECK(framesDiffer(g_deck_frames[23], g_deck_frames[24]));
}

void testDashboardShell()
{
    LogicalFrame land(false);
    LogicalFrame port(true);
    const int land_index = assets_manifest::dashboardIndex(false);
    const int port_index = assets_manifest::dashboardIndex(true);
    CHECK_EQ(assets_dashboard(land.canvas, false), ESP_OK);
    expectFrame(land, g_ui_frames[static_cast<size_t>(land_index)], "time landscape");
    CHECK_EQ(assets_dashboard(port.canvas, true), ESP_OK);
    expectFrame(port, g_ui_frames[static_cast<size_t>(port_index)], "time portrait");
    CHECK(framesDiffer(g_ui_frames[static_cast<size_t>(land_index)],
                       g_ui_frames[static_cast<size_t>(port_index)]));
    CHECK(framesDiffer(g_ui_frames[static_cast<size_t>(land_index)],
                       g_ui_frames[static_cast<size_t>(assets_manifest::dashboardIndex(false) - 1)]));
    // The static shell must contain the header/labels (not an all-black frame).
    CHECK(whiteFraction(g_ui_frames[static_cast<size_t>(land_index)].data(), 800, 480, 30,
                        20, 300, 60) > 0.05);
    CHECK(whiteFraction(g_ui_frames[static_cast<size_t>(port_index)].data(), 480, 800, 20,
                        20, 200, 60) > 0.05);
    // Dynamic value areas must be blank in the static shell.
    CHECK(blackFraction(g_ui_frames[static_cast<size_t>(land_index)].data(), 800, 480, 32,
                        90, 430, 240) > 0.99);
    CHECK(blackFraction(g_ui_frames[static_cast<size_t>(port_index)].data(), 480, 800, 26,
                        90, 400, 240) > 0.99);
}

void testInvalidArguments()
{
    LogicalFrame land(false);
    LogicalFrame port(true);

    // Wrong orientation canvas.
    CHECK_EQ(assets_menu(port.canvas, 0, false), ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_menu(land.canvas, 0, true), ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_deck(port.canvas, 0, false), ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_deck(land.canvas, 0, true), ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_settings(port.canvas, 0, false), ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_settings(land.canvas, 0, true), ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_poweroff(port.canvas, 0, false), ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_poweroff(land.canvas, 0, true), ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_power_menu(port.canvas, 0, false), ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_power_menu(land.canvas, 0, true), ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_about(port.canvas, false), ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_about(land.canvas, true), ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_poweroff_page(port.canvas, true, 0, false), ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_poweroff_page(land.canvas, true, 0, true), ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_sleep_page(port.canvas, false), ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_sleep_page(land.canvas, true), ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_dashboard(port.canvas, false), ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_dashboard(land.canvas, true), ESP_ERR_INVALID_ARG);

    // Unknown canvas geometry.
    std::vector<uint8_t> small(kLogicalBytes, 0U);
    Canvas wrong_size(640, 480, small.data(), small.size());
    Canvas wrong_height(800, 481, small.data(), small.size());
    CHECK_EQ(assets_menu(wrong_size, 0, false), ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_menu(wrong_height, 0, false), ESP_ERR_INVALID_ARG);

    // Out-of-range selectors must be rejected before touching the frame store.
    CHECK_EQ(assets_menu(land.canvas, -1, false), ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_menu(land.canvas, assets_manifest::kMenuFrames, false),
             ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_deck(land.canvas, -1, false), ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_deck(land.canvas, assets_manifest::kDeckCardCount, false),
             ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_deck(port.canvas, -1, true), ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_deck(port.canvas, assets_manifest::kDeckCardCount, true),
             ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_settings(land.canvas, -1, false), ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_settings(land.canvas, assets_manifest::kSettingsFrames, false),
             ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_poweroff(land.canvas, -1, false), ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_poweroff(land.canvas, assets_manifest::kPowerOffFrames, false),
             ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_power_menu(land.canvas, -1, false), ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_power_menu(land.canvas, assets_manifest::kPowerMenuFrames, false),
             ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_poweroff_page(land.canvas, true, -1, false), ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_poweroff_page(land.canvas, true,
                                  assets_manifest::kPowerOffPageVariants, false),
             ESP_ERR_INVALID_ARG);
    CHECK_EQ(assets_poweroff_page(port.canvas, false,
                                  assets_manifest::kPowerOffPageVariants, true),
             ESP_ERR_INVALID_ARG);
}

}  // namespace

int main()
{
    testBlobHeadersMatchManifest();
    testAssetsImageValidation();
    testPreInitFailure();
    testMenu();
    testSettings();
    testPowerOffConfirm();
    testPowerMenu();
    testAboutSleepAndPowerOffPages();
    testDeck();
    testDashboardShell();
    testInvalidArguments();
    return finishTest("test_assets");
}
