// Host tests for UiRenderer against a fake UiDisplay, real Canvas/font and
// real RLE blobs. Covers every screen and layout, refresh-mode selection,
// rotation into the panel buffer, exact dynamic text (MENU status strip, DEVICE
// rows, WIFI list rules, BLE PIN pairing page, read-only TIME info page),
// button drawing shared with wifiButtonRect(), and failure propagation.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "app_types.h"
#include "assets.h"
#include "assets_manifest.h"
#include "canvas.h"
#include "font.h"
#include "glyph_font.h"
#include "ui_display.h"
#include "ui_geometry.h"
#include "ui_renderer.h"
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

constexpr int kLandW = 800;
constexpr int kLandH = 480;
constexpr int kPortW = 480;
constexpr int kPortH = 800;
constexpr int kWifiButtonInsetX = 16;
constexpr int kWifiButtonTextScale = 2;

struct RefCanvas {
    std::vector<uint8_t> bytes;
    Canvas canvas;

    explicit RefCanvas(bool portrait)
        : bytes(kLogicalBytes, 0U),
          canvas(portrait ? 480 : 800, portrait ? 800 : 480, bytes.data(), bytes.size())
    {
        canvas.clear(GrayLevel::White);
    }
};

class FakeUiDisplay : public UiDisplay {
public:
    FakeUiDisplay()
        : panel_canvas_(800, 480, panel_.data(), panel_.size()),
          small_canvas_(640, 480, small_panel_.data(), small_panel_.size()),
          null_canvas_(800, 480, nullptr, 0)
    {
    }

    std::array<uint8_t, kLogicalBytes> logical_{};
    std::array<uint8_t, kLogicalBytes> panel_{};
    std::array<uint8_t, kLogicalBytes> small_panel_{};
    Canvas panel_canvas_;
    Canvas small_canvas_;
    Canvas null_canvas_;

    bool logical_available = true;
    bool panel_available = true;
    Canvas *panel_override = nullptr;
    bool refresh_result = true;
    int refresh_calls = 0;
    bool last_gray4 = true;
    std::vector<bool> refresh_modes;
    const char *mode = "none";

    uint8_t *logicalBuffer() override
    {
        return logical_available ? logical_.data() : nullptr;
    }

    Canvas *panelCanvas() override
    {
        if (!panel_available) {
            return nullptr;
        }
        return panel_override != nullptr ? panel_override : &panel_canvas_;
    }

    bool refresh(bool gray4) override
    {
        ++refresh_calls;
        last_gray4 = gray4;
        refresh_modes.push_back(gray4);
        mode = gray4 ? "gray4 full" : "mono full";
        return refresh_result;
    }

    const char *lastRefreshMode() override { return mode; }

    void reset()
    {
        logical_.fill(0U);
        panel_.fill(0U);
        logical_available = true;
        panel_available = true;
        panel_override = nullptr;
        refresh_result = true;
        refresh_calls = 0;
        last_gray4 = true;
        refresh_modes.clear();
        mode = "none";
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

bool isPortraitLayout(Layout layout)
{
    return layout == Layout::PortraitCW || layout == Layout::PortraitCCW;
}

int logicalWidth(Layout layout)
{
    return isPortraitLayout(layout) ? kPortW : kLandW;
}

int logicalHeight(Layout layout)
{
    return isPortraitLayout(layout) ? kPortH : kLandH;
}

AppView baseView(Layout layout)
{
    AppView view;
    view.layout = layout;
    view.screen = Screen::Menu;
    view.sensors.battery_ok = true;
    view.sensors.battery_percent = 84;
    view.sensors.charger_ok = true;
    view.sensors.external_power = false;
    view.sensors.sht_ok = true;
    view.sensors.temperature_c = 23.4F;
    view.sensors.humidity_percent = 45.2F;
    view.sensors.imu_ok = true;
    view.sensors.orientation = Orientation::ArrowDown;
    view.clock.valid = true;
    view.clock.utc = RtcTime{2026, 12, 26, 15, 42, 0};
    view.clock.local = LocalTime{2026, 12, 26, 23, 42, 0};
    view.clock.sntp_synced = true;
    view.wifi.phase = WifiPhase::Connected;
    view.wifi.ssid = "HOME";
    view.wifi.ip = "192.168.1.42";
    return view;
}

bool renderView(FakeUiDisplay &display, const AppView &view)
{
    UiRenderer renderer(display);
    return renderer.render(view);
}

std::vector<uint8_t> captureLogical(const FakeUiDisplay &display)
{
    return std::vector<uint8_t>(display.logical_.begin(), display.logical_.end());
}

void expectSameFrame(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b,
                     const char *context)
{
    if (!frameEqual(a.data(), b.data(), kLogicalBytes)) {
        std::fprintf(stderr, "FAIL: %s: frames differ unexpectedly\n", context);
        ++g_failures;
    }
}

void expectDifferentFrame(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b,
                          const char *context)
{
    if (frameEqual(a.data(), b.data(), kLogicalBytes)) {
        std::fprintf(stderr, "FAIL: %s: frames unexpectedly identical\n", context);
        ++g_failures;
    }
}

void expectFrame(const FakeUiDisplay &display, const std::vector<uint8_t> &expected,
                 const char *context)
{
    if (!frameEqual(display.logical_.data(), expected.data(), kLogicalBytes)) {
        std::fprintf(stderr, "FAIL: %s: rendered logical buffer differs from asset frame\n",
                     context);
        ++g_failures;
    }
}

bool textRegionMatches(const FakeUiDisplay &display, bool portrait, int x, int y,
                       const char *text, uint8_t scale, GrayLevel color)
{
    RefCanvas ref(portrait);
    ref.canvas.draw_text(x, y, text, scale, color);
    const int width = portrait ? kPortW : kLandW;
    const int height = portrait ? kPortH : kLandH;
    const int advance = (kFontWidth + kFontSpacing) * scale;
    const int region_w = static_cast<int>(std::strlen(text)) * advance;
    const int region_h = static_cast<int>(kFontHeight) * scale;
    const int x1 = std::min(width, x + region_w);
    const int y1 = std::min(height, y + region_h);
    if (x < 0 || y < 0 || x1 <= x || y1 <= y) {
        return false;
    }
    return regionsEqual(ref.bytes.data(), width, x, y, display.logical_.data(), width, x, y,
                        x1 - x, y1 - y);
}

void expectText(const FakeUiDisplay &display, bool portrait, int x, int y, const char *text,
                uint8_t scale, GrayLevel color, const char *context)
{
    if (!textRegionMatches(display, portrait, x, y, text, scale, color)) {
        std::fprintf(stderr, "FAIL: %s: text mismatch at (%d,%d) [%s]\n", context, x, y,
                     text);
        ++g_failures;
    }
}

void expectHLine(const FakeUiDisplay &display, bool portrait, int x0, int x1, int y,
                 const char *context)
{
    const int width = portrait ? kPortW : kLandW;
    const int height = portrait ? kPortH : kLandH;
    for (int x = x0; x <= x1; ++x) {
        if (pixelAt(display.logical_.data(), width, height, x, y) != 0U) {
            std::fprintf(stderr, "FAIL: %s: horizontal line broken at x=%d y=%d\n", context,
                         x, y);
            ++g_failures;
            return;
        }
    }
}

void expectWhiteRegion(const FakeUiDisplay &display, bool portrait, int x0, int y0, int x1,
                       int y1, const char *context)
{
    const int width = portrait ? kPortW : kLandW;
    const int height = portrait ? kPortH : kLandH;
    if (whiteFraction(display.logical_.data(), width, height, x0, y0, x1, y1) < 1.0) {
        std::fprintf(stderr, "FAIL: %s: expected blank white region (%d,%d)-(%d,%d)\n",
                     context, x0, y0, x1, y1);
        ++g_failures;
    }
}

Rect expectedButtonRect(bool portrait, int slot)
{
    if (portrait) {
        return Rect{40, 420 + slot * 70, 400, 50};
    }
    return Rect{56, 236 + slot * 64, 384, 44};
}

void expectButton(const FakeUiDisplay &display, bool portrait, const Rect &rect,
                  const char *label, const char *context)
{
    RefCanvas ref(portrait);
    ref.canvas.fill_rect(rect.x, rect.y, rect.w, rect.h, GrayLevel::Black);
    const int text_y =
        rect.y + (rect.h - static_cast<int>(kFontHeight) * kWifiButtonTextScale) / 2;
    ref.canvas.draw_text(rect.x + kWifiButtonInsetX, text_y, label,
                         static_cast<uint8_t>(kWifiButtonTextScale), GrayLevel::White);
    const int width = portrait ? kPortW : kLandW;
    if (!regionsEqual(ref.bytes.data(), width, rect.x, rect.y, display.logical_.data(),
                      width, rect.x, rect.y, rect.w, rect.h)) {
        std::fprintf(stderr, "FAIL: %s: button at (%d,%d,%d,%d) label=%s mismatch\n", context,
                     rect.x, rect.y, rect.w, rect.h, label);
        ++g_failures;
    }
}

void expectButtonBoundary(const FakeUiDisplay &display, bool portrait, const Rect &rect,
                          const char *context)
{
    const int width = portrait ? kPortW : kLandW;
    const int height = portrait ? kPortH : kLandH;
    const uint8_t *frame = display.logical_.data();
    const int mid_x = rect.x + rect.w / 2;
    const int mid_y = rect.y + rect.h / 2;
    const bool inside = pixelAt(frame, width, height, rect.x, mid_y) == 0U &&
                        pixelAt(frame, width, height, rect.x + rect.w - 1, mid_y) == 0U &&
                        pixelAt(frame, width, height, mid_x, rect.y) == 0U &&
                        pixelAt(frame, width, height, mid_x, rect.y + rect.h - 1) == 0U;
    const bool outside = pixelAt(frame, width, height, rect.x - 1, mid_y) == 3U &&
                         pixelAt(frame, width, height, rect.x + rect.w, mid_y) == 3U &&
                         pixelAt(frame, width, height, mid_x, rect.y - 1) == 3U &&
                         pixelAt(frame, width, height, mid_x, rect.y + rect.h) == 3U;
    if (!inside || !outside) {
        std::fprintf(stderr,
                     "FAIL: %s: button boundary mismatch at (%d,%d,%d,%d) inside=%d "
                     "outside=%d\n",
                     context, rect.x, rect.y, rect.w, rect.h, inside ? 1 : 0,
                     outside ? 1 : 0);
        ++g_failures;
    }
}

void expectButtonInactive(const FakeUiDisplay &display, bool portrait, const Rect &rect,
                          const char *context)
{
    const int width = portrait ? kPortW : kLandW;
    const int height = portrait ? kPortH : kLandH;
    if (whiteFraction(display.logical_.data(), width, height, rect.x, rect.y,
                      rect.x + rect.w, rect.y + rect.h) < 0.99) {
        std::fprintf(stderr, "FAIL: %s: inactive button slot (%d,%d) is not blank\n", context,
                     rect.x, rect.y);
        ++g_failures;
    }
}

void logicalForPanel(Layout layout, int px, int py, int &lx, int &ly)
{
    switch (layout) {
    case Layout::Landscape:
        lx = px;
        ly = py;
        break;
    case Layout::Landscape180:
        lx = 799 - px;
        ly = 479 - py;
        break;
    case Layout::PortraitCCW:
        lx = 479 - py;
        ly = px;
        break;
    case Layout::PortraitCW:
        lx = py;
        ly = 799 - px;
        break;
    }
}

void expectPanelRotation(const FakeUiDisplay &display, Layout layout, bool exhaustive,
                         const char *context)
{
    const int width = logicalWidth(layout);
    const int step = exhaustive ? 1 : 5;
    int mismatches = 0;
    for (int py = 0; py < kLandH; py += step) {
        for (int px = 0; px < kLandW; px += step) {
            int lx = 0;
            int ly = 0;
            logicalForPanel(layout, px, py, lx, ly);
            if (pixelAtRaw(display.panel_.data(), kLandW, px, py) !=
                pixelAtRaw(display.logical_.data(), width, lx, ly)) {
                ++mismatches;
            }
        }
    }
    if (!exhaustive) {
        const int corners[4][2] = {{0, 0}, {799, 0}, {0, 479}, {799, 479}};
        for (const auto &corner : corners) {
            int lx = 0;
            int ly = 0;
            logicalForPanel(layout, corner[0], corner[1], lx, ly);
            if (pixelAtRaw(display.panel_.data(), kLandW, corner[0], corner[1]) !=
                pixelAtRaw(display.logical_.data(), width, lx, ly)) {
                ++mismatches;
            }
        }
    }
    if (mismatches != 0) {
        std::fprintf(stderr, "FAIL: %s: panel rotation mismatch on %d sampled pixels\n",
                     context, mismatches);
        ++g_failures;
    }
}

// ----------------------------------------------------------- static screens

void testStaticScreensMatchAssets()
{
    FakeUiDisplay display;
    for (int portrait = 0; portrait < 2; ++portrait) {
        const Layout layout = portrait != 0 ? Layout::PortraitCCW : Layout::Landscape;
        const bool p = portrait != 0;

        // A LIGHT-DAY OF FACTS: facts + arrival lock.
        for (int page : {0, 5, 23, 24}) {
            for (int locked = 0; locked < 2; ++locked) {
                if (locked != 0 && page != 24) {
                    continue;
                }
                AppView view = baseView(layout);
                view.screen = Screen::LightDay;
                view.deck_page = page;
                view.arrival_locked = locked != 0;
                display.reset();
                CHECK(renderView(display, view));
                const int index = assets_manifest::deckIndex(page, p, locked != 0);
                char context[80];
                std::snprintf(context, sizeof(context),
                              "lightday page=%d locked=%d portrait=%d", page, locked,
                              portrait);
                expectFrame(display, g_deck_frames[static_cast<size_t>(index)], context);
                CHECK_EQ(display.refresh_calls, 1);
                CHECK_EQ(display.last_gray4, true);
            }
        }
        // Locked flag is ignored on non-arrival pages even if set spuriously.
        {
            AppView view = baseView(layout);
            view.screen = Screen::LightDay;
            view.deck_page = 5;
            view.arrival_locked = true;
            display.reset();
            CHECK(renderView(display, view));
            expectFrame(display, g_deck_frames[static_cast<size_t>(assets_manifest::deckIndex(
                                   5, p, false))],
                        "lightday locked ignored on non-arrival");
        }

        // SETTINGS: all rows x SOUND on/off.
        for (int selected = 0; selected < assets_manifest::kSettingsFrames; ++selected) {
            for (int sound = 0; sound < 2; ++sound) {
                AppView view = baseView(layout);
                view.screen = Screen::Settings;
                view.settings_index = selected;
                view.sound_enabled = sound != 0;
                display.reset();
                CHECK(renderView(display, view));
                const int index = assets_manifest::settingsIndex(selected, p, sound != 0);
                char context[80];
                std::snprintf(context, sizeof(context),
                              "settings selected=%d sound=%d portrait=%d", selected, sound,
                              portrait);
                expectFrame(display, g_ui_frames[static_cast<size_t>(index)], context);
                CHECK_EQ(display.last_gray4, true);
            }
        }

        // ABOUT.
        {
            AppView view = baseView(layout);
            view.screen = Screen::About;
            display.reset();
            CHECK(renderView(display, view));
            expectFrame(display,
                        g_ui_frames[static_cast<size_t>(assets_manifest::aboutIndex(p))],
                        "about");
        }
        // POWER menu.
        for (int selected = 0; selected < assets_manifest::kPowerMenuFrames; ++selected) {
            AppView view = baseView(layout);
            view.screen = Screen::PowerMenu;
            view.power_menu_index = selected;
            display.reset();
            CHECK(renderView(display, view));
            const int index = assets_manifest::powerMenuIndex(selected, p);
            expectFrame(display, g_ui_frames[static_cast<size_t>(index)], "power menu");
            CHECK_EQ(display.last_gray4, true);
        }
        // POWER OFF? (0 = POWER OFF, 1 = CANCEL).
        for (int selected = 0; selected < assets_manifest::kPowerOffFrames; ++selected) {
            AppView view = baseView(layout);
            view.screen = Screen::PowerOffConfirm;
            view.poweroff_index = selected;
            display.reset();
            CHECK(renderView(display, view));
            const int index = assets_manifest::powerOffIndex(selected, p);
            expectFrame(display, g_ui_frames[static_cast<size_t>(index)], "poweroff confirm");
            CHECK_EQ(display.last_gray4, true);
        }
        // SLEEPING.
        {
            AppView view = baseView(layout);
            view.screen = Screen::Sleeping;
            display.reset();
            CHECK(renderView(display, view));
            expectFrame(display,
                        g_ui_frames[static_cast<size_t>(assets_manifest::sleepPageIndex(p))],
                        "sleep page");
            CHECK_EQ(display.last_gray4, true);
        }
        // POWERED OFF page: day/night x 3 variants.
        for (int day = 0; day < 2; ++day) {
            for (int variant = 0; variant < assets_manifest::kPowerOffPageVariants;
                 ++variant) {
                AppView view = baseView(layout);
                view.screen = Screen::PoweredOff;
                view.poweroff_day = day != 0;
                view.poweroff_variant = variant;
                display.reset();
                CHECK(renderView(display, view));
                const int index = assets_manifest::powerOffPageIndex(day != 0, variant, p);
                char context[80];
                std::snprintf(context, sizeof(context),
                              "powered off day=%d variant=%d portrait=%d", day, variant,
                              portrait);
                expectFrame(display, g_ui_frames[static_cast<size_t>(index)], context);
                CHECK_EQ(display.last_gray4, true);
            }
        }
    }
}

// -------------------------------------------------------------- MENU status

std::string expectedMenuLine(const AppView &view)
{
    char battery[24];
    if (view.sensors.battery_ok) {
        std::snprintf(battery, sizeof(battery), "BAT %d%%", view.sensors.battery_percent);
    } else {
        std::snprintf(battery, sizeof(battery), "BAT --");
    }
    const char *wifi = "WIFI --";
    switch (view.wifi.phase) {
    case WifiPhase::Connected: wifi = "WIFI OK"; break;
    case WifiPhase::Connecting: wifi = "WIFI ..."; break;
    case WifiPhase::BleSetup:
    case WifiPhase::BleConnecting:
    case WifiPhase::BleFailed: wifi = "WIFI SETUP"; break;
    case WifiPhase::Offline:
    case WifiPhase::NotConfigured: wifi = "WIFI --"; break;
    }
    char clock[16];
    if (view.clock.valid) {
        std::snprintf(clock, sizeof(clock), "%02d:%02d", view.clock.local.hour,
                      view.clock.local.minute);
    } else {
        std::snprintf(clock, sizeof(clock), "--:--");
    }
    char line[80];
    std::snprintf(line, sizeof(line), "%s  /  %s  /  %s", battery, wifi, clock);
    return line;
}

void expectMenuGolden(const FakeUiDisplay &display, const AppView &view, bool portrait,
                      const char *context)
{
    const int menu_index = assets_manifest::menuIndex(view.menu_index, portrait);
    RefCanvas ref(portrait);
    std::memcpy(ref.bytes.data(), g_ui_frames[static_cast<size_t>(menu_index)].data(),
                kLogicalBytes);
    const std::string line = expectedMenuLine(view);
    const int text_w = static_cast<int>(line.size()) * 12;  // 5x9+1 at scale 2
    const int x = (portrait ? 450 : 766) - text_w;
    const int y = portrait ? 758 : 456;
    ref.canvas.draw_text(x, y, line.c_str(), 2, GrayLevel::LightGray);
    if (!frameEqual(ref.bytes.data(), display.logical_.data(), kLogicalBytes)) {
        std::fprintf(stderr, "FAIL: %s: MENU status golden mismatch (line=\"%s\")\n", context,
                     line.c_str());
        ++g_failures;
    }
}

void testMenuStatusGolden()
{
    FakeUiDisplay display;
    struct MenuCase {
        const char *name;
        bool portrait;
        int menu_index;
        bool battery_ok;
        int battery;
        WifiPhase phase;
        bool clock_valid;
        int local_hour;
        int local_minute;
    };
    const MenuCase cases[] = {
        {"land connected 23:42", false, 1, true, 84, WifiPhase::Connected, true, 23, 42},
        {"portrait connected 23:42", true, 0, true, 84, WifiPhase::Connected, true, 23, 42},
        {"land unconfigured invalid clock", false, 0, false, 0, WifiPhase::NotConfigured,
         false, 23, 42},
        {"portrait unconfigured invalid clock", true, 1, false, 0, WifiPhase::NotConfigured,
         false, 23, 42},
        {"land connecting", false, 0, true, 0, WifiPhase::Connecting, true, 0, 5},
        {"portrait ble setup", true, 1, true, 100, WifiPhase::BleSetup, true, 12, 30},
        {"land ble connecting", false, 0, true, 55, WifiPhase::BleConnecting, true, 9, 7},
        {"portrait ble failed", true, 1, true, 77, WifiPhase::BleFailed, true, 21, 15},
        {"portrait offline", true, 0, true, 1, WifiPhase::Offline, true, 18, 0},
        {"land off", false, 1, false, 0, WifiPhase::Offline, false, 0, 0},
    };
    for (const MenuCase &test_case : cases) {
        AppView view = baseView(test_case.portrait ? Layout::PortraitCCW : Layout::Landscape);
        view.screen = Screen::Menu;
        view.menu_index = test_case.menu_index;
        view.sensors.battery_ok = test_case.battery_ok;
        view.sensors.battery_percent = test_case.battery;
        view.wifi = WifiInfo{};
        view.wifi.phase = test_case.phase;
        view.clock = ClockSnapshot{};
        view.clock.valid = test_case.clock_valid;
        view.clock.local = LocalTime{2026, 12, 26, test_case.local_hour,
                                     test_case.local_minute, 0};
        view.clock.utc = RtcTime{2026, 12, 26, 15, 0, 0};
        display.reset();
        CHECK(renderView(display, view));
        CHECK_EQ(display.refresh_calls, 1);
        CHECK_EQ(display.last_gray4, true);
        expectMenuGolden(display, view, test_case.portrait, test_case.name);
    }

    // Invalid RTC must not show a bogus time even if local fields are nonzero,
    // and changing only hidden clock fields has no effect.
    {
        AppView view = baseView(Layout::Landscape);
        view.screen = Screen::Menu;
        view.clock.valid = false;
        view.clock.local = LocalTime{2026, 12, 26, 23, 42, 0};
        display.reset();
        CHECK(renderView(display, view));
        const std::vector<uint8_t> first = captureLogical(display);
        view.clock.local = LocalTime{2026, 12, 26, 1, 2, 0};
        CHECK(renderView(display, view));
        expectSameFrame(first, captureLogical(display), "menu invalid clock ignores local");
    }
}

// --------------------------------------------------------------- WIFI page

struct WifiListCase {
    const char *name;
    WifiPhase phase;
    const char *status;
    const char *hint;
    bool show_ssid;
    bool show_ip;
    const char *labels[3];
};

const WifiListCase kWifiListCases[] = {
    {"not configured", WifiPhase::NotConfigured, "NOT CONFIGURED", "AI: BACK", false,
     false, {"SET UP WIFI", nullptr, nullptr}},
    {"connecting", WifiPhase::Connecting, "CONNECTING...", "AI: BACK", true, false,
     {nullptr, nullptr, nullptr}},
    {"connected", WifiPhase::Connected, "CONNECTED", "AI: BACK", true, true,
     {"RECONNECT", "FORGET WIFI", nullptr}},
    {"offline", WifiPhase::Offline, "NOT CONNECTED", "AI: BACK", true, false,
     {"RECONNECT", "SET UP WIFI", "FORGET WIFI"}},
};

void checkWifiChrome(const FakeUiDisplay &display, bool portrait, const char *ai_hint,
                     const char *context)
{
    const int margin = portrait ? 40 : 56;
    expectText(display, portrait, margin, portrait ? 40 : 38, "WIFI", 4, GrayLevel::Black,
               context);
    expectHLine(display, portrait, margin, portrait ? 440 : 744, portrait ? 98 : 96,
                context);
    expectText(display, portrait, margin, portrait ? 690 : 428, ai_hint, 2,
               GrayLevel::Black, context);
    expectText(display, portrait, margin, portrait ? 742 : 456, "INKSTICK / WIFI", 1,
               GrayLevel::DarkGray, context);
}

void testWifiListPhases()
{
    FakeUiDisplay display;
    for (int portrait = 0; portrait < 2; ++portrait) {
        const bool p = portrait != 0;
        const int margin = p ? 40 : 56;
        for (const WifiListCase &test_case : kWifiListCases) {
            AppView view = baseView(p ? Layout::PortraitCCW : Layout::Landscape);
            view.screen = Screen::Wifi;
            view.wifi = WifiInfo{};
            view.wifi.phase = test_case.phase;
            view.wifi.ssid = "HOME";
            view.wifi.ip = "192.168.1.42";
            // BLE-only fields must never leak into the list pages.
            view.wifi.ble_name = "INKSTICK-99151C";
            view.wifi.pin = "123456";
            view.wifi.error.clear();  // error rows are tested separately
            display.reset();
            CHECK(renderView(display, view));
            CHECK_EQ(display.refresh_calls, 1);
            CHECK_EQ(display.last_gray4, false);
            char context[96];
            std::snprintf(context, sizeof(context), "wifi %s portrait=%d", test_case.name,
                          portrait);
            checkWifiChrome(display, p, test_case.hint, context);
            expectText(display, p, margin, p ? 118 : 116, test_case.status, 2,
                       GrayLevel::DarkGray, context);

            if (test_case.show_ssid) {
                if (p) {
                    expectText(display, true, margin, 164, "SSID", 1, GrayLevel::DarkGray,
                               context);
                    expectText(display, true, margin, 180, "HOME", 2, GrayLevel::Black,
                               context);
                } else {
                    expectText(display, false, margin, 158, "SSID  HOME", 2,
                               GrayLevel::Black, context);
                }
            } else {
                if (p) {
                    expectWhiteRegion(display, true, 40, 164, 300, 199, context);
                } else {
                    expectWhiteRegion(display, false, 56, 158, 320, 177, context);
                }
            }
            if (test_case.show_ip) {
                if (p) {
                    expectText(display, true, margin, 220, "IP", 1, GrayLevel::DarkGray,
                               context);
                    expectText(display, true, margin, 236, "192.168.1.42", 2,
                               GrayLevel::Black, context);
                } else {
                    expectText(display, false, margin, 194, "IP    192.168.1.42", 2,
                               GrayLevel::Black, context);
                }
            } else {
                if (p) {
                    expectWhiteRegion(display, true, 40, 220, 360, 255, context);
                } else {
                    expectWhiteRegion(display, false, 56, 194, 380, 213, context);
                }
            }

            for (int slot = 0; slot < 3; ++slot) {
                const Rect rect = expectedButtonRect(p, slot);
                if (test_case.labels[slot] != nullptr) {
                    expectButton(display, p, rect, test_case.labels[slot], context);
                    expectButtonBoundary(display, p, rect, context);
                } else {
                    expectButtonInactive(display, p, rect, context);
                }
            }
        }
    }
}

void expectButtonNotFilled(const FakeUiDisplay &display, bool portrait, const Rect &rect,
                           const char *context)
{
    const int width = portrait ? kPortW : kLandW;
    const int height = portrait ? kPortH : kLandH;
    if (blackFraction(display.logical_.data(), width, height, rect.x, rect.y,
                      rect.x + rect.w, rect.y + rect.h) > 0.5) {
        std::fprintf(stderr, "FAIL: %s: unexpected filled button at (%d,%d)\n", context,
                     rect.x, rect.y);
        ++g_failures;
    }
}

void checkBleChrome(const FakeUiDisplay &display, bool portrait, const char *context)
{
    const int margin = portrait ? 40 : 56;
    expectText(display, portrait, margin, portrait ? 40 : 38, "WIFI", 4, GrayLevel::Black,
               context);
    expectHLine(display, portrait, margin, portrait ? 440 : 744, portrait ? 98 : 96, context);
    expectText(display, portrait, margin, portrait ? 112 : 110, "BLE PAIRING", 3,
               GrayLevel::Black, context);
    expectText(display, portrait, margin, portrait ? 160 : 148, "INKSTICK-99151C", 2,
               GrayLevel::Black, context);
    expectText(display, portrait, margin, portrait ? 208 : 180, "PIN", 2,
               GrayLevel::DarkGray, context);
    expectText(display, portrait, margin, portrait ? 240 : 206, "123456", 8,
               GrayLevel::Black, context);
    expectText(display, portrait, margin, portrait ? 690 : 428, "AI: CANCEL", 2,
               GrayLevel::Black, context);
    expectText(display, portrait, margin, portrait ? 742 : 456, "INKSTICK / WIFI", 1,
               GrayLevel::DarkGray, context);
}

void expectNoButtons(const FakeUiDisplay &display, bool portrait, const char *context)
{
    for (int slot = 0; slot < 3; ++slot) {
        expectButtonNotFilled(display, portrait, expectedButtonRect(portrait, slot),
                              context);
    }
}

void testWifiBlePinPages()
{
    FakeUiDisplay display;
    const WifiPhase ble_phases[] = {WifiPhase::BleSetup, WifiPhase::BleConnecting,
                                    WifiPhase::BleFailed};
    for (int portrait = 0; portrait < 2; ++portrait) {
        const bool p = portrait != 0;
        const int margin = p ? 40 : 56;
        const int status_y = p ? 360 : 300;
        const int step = p ? 36 : 32;
        const Layout layout = p ? Layout::PortraitCCW : Layout::Landscape;
        for (WifiPhase phase : ble_phases) {
            AppView view = baseView(layout);
            view.screen = Screen::Wifi;
            view.wifi = WifiInfo{};
            view.wifi.phase = phase;
            view.wifi.ble_name = "INKSTICK-99151C";
            view.wifi.pin = "123456";
            view.wifi.ssid = phase == WifiPhase::BleConnecting ? "HOME" : "";
            view.wifi.error = "IGNORED";  // BLE page copy is fixed
            display.reset();
            CHECK(renderView(display, view));
            CHECK_EQ(display.refresh_calls, 1);
            CHECK_EQ(display.last_gray4, false);
            char context[96];
            std::snprintf(context, sizeof(context), "ble %s portrait=%d",
                          wifi_phase_name(phase), portrait);
            checkBleChrome(display, p, context);
            switch (phase) {
            case WifiPhase::BleSetup:
                expectText(display, p, margin, status_y, "WAITING FOR PHONE", 2,
                           GrayLevel::DarkGray, context);
                expectText(display, p, margin, status_y + step, "ADD DEVICE IN INKPOST", 2,
                           GrayLevel::Black, context);
                break;
            case WifiPhase::BleConnecting:
                if (p) {
                    expectText(display, true, margin, status_y, "CONNECTING TO", 2,
                               GrayLevel::DarkGray, context);
                    expectText(display, true, margin, status_y + step, "HOME", 2,
                               GrayLevel::Black, context);
                } else {
                    expectText(display, false, margin, status_y, "CONNECTING TO HOME", 2,
                               GrayLevel::DarkGray, context);
                }
                break;
            case WifiPhase::BleFailed:
                expectText(display, p, margin, status_y, "COULD NOT CONNECT", 2,
                           GrayLevel::DarkGray, context);
                expectText(display, p, margin, status_y + step, "CHECK PASSWORD", 2,
                           GrayLevel::Black, context);
                expectText(display, p, margin, status_y + 2 * step, "RETRY IN INKPOST", 2,
                           GrayLevel::Black, context);
                break;
            default:
                break;
            }
            // No tappable action buttons are drawn on the pairing page (status
            // text may overlap the slot strip, so only reject a filled button).
            expectNoButtons(display, p, context);
        }

        // Empty ble_name falls back to the safe "INKSTICK-" placeholder; leading
        // zeros in the PIN are drawn and all six digits are visible at scale 8.
        {
            AppView view = baseView(layout);
            view.screen = Screen::Wifi;
            view.wifi = WifiInfo{};
            view.wifi.phase = WifiPhase::BleSetup;
            view.wifi.ble_name.clear();
            view.wifi.pin = "000007";
            display.reset();
            CHECK(renderView(display, view));
            expectText(display, p, margin, p ? 160 : 148, "INKSTICK-", 2, GrayLevel::Black,
                       "ble fallback name");
            expectText(display, p, margin, p ? 240 : 206, "000007", 8, GrayLevel::Black,
                       "ble pin leading zeros");
            expectNoButtons(display, p, "ble placeholder buttons");
            const std::vector<uint8_t> fallback_frame = captureLogical(display);

            view.wifi.ble_name = "INKSTICK-";
            display.reset();
            CHECK(renderView(display, view));
            expectSameFrame(fallback_frame, captureLogical(display),
                            "ble empty ble_name == INKSTICK-");

            view.wifi.pin = "123456";
            display.reset();
            CHECK(renderView(display, view));
            expectDifferentFrame(fallback_frame, captureLogical(display),
                                 "ble pin changes frame");
        }

        // Empty PIN degrades to placeholder dashes instead of collapsing the
        // layout; the PIN row stays inside the frame.
        {
            AppView view = baseView(layout);
            view.screen = Screen::Wifi;
            view.wifi = WifiInfo{};
            view.wifi.phase = WifiPhase::BleFailed;
            view.wifi.ble_name = "INKSTICK-99151C";
            view.wifi.pin.clear();
            display.reset();
            CHECK(renderView(display, view));
            expectText(display, p, margin, p ? 240 : 206, "------", 8, GrayLevel::Black,
                       "ble empty pin placeholder");
        }
    }

    // A 32-byte SSID fits the portrait target line and the landscape one-liner.
    {
        const std::string ssid32 = "ABCDEFGHIJKLMNOPQRSTUVWXYZ012345";
        for (int portrait = 0; portrait < 2; ++portrait) {
            const bool p = portrait != 0;
            AppView view = baseView(p ? Layout::PortraitCCW : Layout::Landscape);
            view.screen = Screen::Wifi;
            view.wifi = WifiInfo{};
            view.wifi.phase = WifiPhase::BleConnecting;
            view.wifi.ble_name = "INKSTICK-99151C";
            view.wifi.pin = "123456";
            view.wifi.ssid = ssid32;
            display.reset();
            CHECK(renderView(display, view));
            if (p) {
                expectText(display, true, 40, 396, ssid32.c_str(), 2, GrayLevel::Black,
                           "ble long ssid portrait");
                // 32 chars * 12 px = 384 px, x=40..424 stays inside the margin 440.
                CHECK(40 + static_cast<int>(ssid32.size()) * 12 <= 440);
            } else {
                expectText(display, false, 56, 300, ("CONNECTING TO " + ssid32).c_str(), 2,
                           GrayLevel::DarkGray, "ble long ssid landscape");
            }
        }
    }
}

void testWifiVisibilityRules()
{
    FakeUiDisplay display;
    // The renderer must only read the fields meaningful for each phase.
    for (int portrait = 0; portrait < 2; ++portrait) {
        const bool p = portrait != 0;
        const Layout layout = p ? Layout::PortraitCCW : Layout::Landscape;
        auto render = [&](const AppView &view) {
            display.reset();
            CHECK(renderView(display, view));
            return captureLogical(display);
        };

        // NotConfigured ignores ssid/ip/ble_name/pin, but shows a non-empty
        // error (e.g. SETUP FAILED).
        {
            AppView a = baseView(layout);
            a.screen = Screen::Wifi;
            a.wifi = WifiInfo{};
            a.wifi.phase = WifiPhase::NotConfigured;
            const std::vector<uint8_t> base = render(a);
            a.wifi.ssid = "HOME";
            a.wifi.ip = "1.2.3.4";
            a.wifi.ble_name = "INKSTICK-AP";
            a.wifi.pin = "123456";
            expectSameFrame(base, render(a), "not configured ignores hidden fields");
            a.wifi.error = kWifiErrorSetup;
            expectDifferentFrame(base, render(a), "not configured shows error");
        }
        // Connecting: SSID and error shown, IP and BLE fields ignored.
        {
            AppView a = baseView(layout);
            a.screen = Screen::Wifi;
            a.wifi = WifiInfo{};
            a.wifi.phase = WifiPhase::Connecting;
            a.wifi.ssid = "HOME";
            a.wifi.ip = "10.0.0.9";
            a.wifi.ble_name = "INKSTICK-AP";
            a.wifi.pin = "123456";
            const std::vector<uint8_t> with_fields = render(a);
            a.wifi.ssid = "OTHER";
            expectDifferentFrame(with_fields, render(a), "connecting shows ssid");
            a = baseView(layout);
            a.screen = Screen::Wifi;
            a.wifi = WifiInfo{};
            a.wifi.phase = WifiPhase::Connecting;
            a.wifi.ssid = "HOME";
            const std::vector<uint8_t> base = render(a);
            a.wifi.ip = "10.0.0.9";
            a.wifi.ble_name = "INKSTICK-AP";
            a.wifi.pin = "123456";
            expectSameFrame(base, render(a), "connecting hides ip/ble fields");
            a.wifi.error = "ERR";
            expectDifferentFrame(base, render(a), "connecting shows error");
        }
        // Connected: SSID+IP+error shown; BLE fields (including a token-grace
        // PIN) are not drawn on the list page.
        {
            AppView a = baseView(layout);
            a.screen = Screen::Wifi;
            a.wifi = WifiInfo{};
            a.wifi.phase = WifiPhase::Connected;
            a.wifi.ssid = "HOME";
            a.wifi.ip = "192.168.1.42";
            const std::vector<uint8_t> base = render(a);
            a.wifi.ble_name = "INKSTICK-AP";
            a.wifi.pin = "123456";
            expectSameFrame(base, render(a), "connected ignores ble_name/token-grace pin");
            a.wifi.error = kWifiErrorForgetFailed;
            expectDifferentFrame(base, render(a), "connected shows error");
            a = baseView(layout);
            a.screen = Screen::Wifi;
            a.wifi = WifiInfo{};
            a.wifi.phase = WifiPhase::Connected;
            a.wifi.ssid = "HOME";
            a.wifi.ip = "192.168.1.42";
            const std::vector<uint8_t> base2 = render(a);
            a.wifi.ssid = "OTHER";
            expectDifferentFrame(base2, render(a), "connected shows ssid");
            a = baseView(layout);
            a.screen = Screen::Wifi;
            a.wifi = WifiInfo{};
            a.wifi.phase = WifiPhase::Connected;
            a.wifi.ssid = "HOME";
            a.wifi.ip = "192.168.1.42";
            const std::vector<uint8_t> base3 = render(a);
            a.wifi.ip = "192.168.1.43";
            expectDifferentFrame(base3, render(a), "connected shows ip");
        }
        // Offline: SSID and error shown, IP/BLE fields ignored.
        {
            AppView a = baseView(layout);
            a.screen = Screen::Wifi;
            a.wifi = WifiInfo{};
            a.wifi.phase = WifiPhase::Offline;
            a.wifi.ssid = "HOME";
            const std::vector<uint8_t> base = render(a);
            a.wifi.ip = "10.0.0.9";
            a.wifi.ble_name = "INKSTICK-AP";
            a.wifi.pin = "123456";
            expectSameFrame(base, render(a), "offline hides ip/ble fields");
            a.wifi.error = "ERR";
            expectDifferentFrame(base, render(a), "offline shows error");
            a = baseView(layout);
            a.screen = Screen::Wifi;
            a.wifi = WifiInfo{};
            a.wifi.phase = WifiPhase::Offline;
            a.wifi.ssid = "HOME";
            a.wifi.error = "ERR";
            const std::vector<uint8_t> with_fields = render(a);
            a.wifi.ssid = "OTHER";
            expectDifferentFrame(with_fields, render(a), "offline shows ssid");
        }
        // BleSetup: PIN + BLE name only; ssid/ip/error ignored.
        {
            AppView a = baseView(layout);
            a.screen = Screen::Wifi;
            a.wifi = WifiInfo{};
            a.wifi.phase = WifiPhase::BleSetup;
            a.wifi.ble_name = "INKSTICK-99151C";
            a.wifi.pin = "123456";
            const std::vector<uint8_t> base = render(a);
            a.wifi.ssid = "HOME";
            a.wifi.ip = "1.2.3.4";
            a.wifi.error = "ERR";
            expectSameFrame(base, render(a), "ble setup ignores ssid/ip/error");
            a.wifi.pin = "654321";
            expectDifferentFrame(base, render(a), "ble setup shows pin");
            a = baseView(layout);
            a.screen = Screen::Wifi;
            a.wifi = WifiInfo{};
            a.wifi.phase = WifiPhase::BleSetup;
            a.wifi.ble_name = "INKSTICK-99151C";
            a.wifi.pin = "123456";
            const std::vector<uint8_t> base2 = render(a);
            a.wifi.ble_name = "INKSTICK-000001";
            expectDifferentFrame(base2, render(a), "ble setup shows ble_name");
        }
        // BleConnecting: the attempted SSID is shown; ip/error ignored.
        {
            AppView a = baseView(layout);
            a.screen = Screen::Wifi;
            a.wifi = WifiInfo{};
            a.wifi.phase = WifiPhase::BleConnecting;
            a.wifi.ble_name = "INKSTICK-99151C";
            a.wifi.pin = "123456";
            a.wifi.ssid = "HOME";
            const std::vector<uint8_t> base = render(a);
            a.wifi.ssid = "OTHER";
            expectDifferentFrame(base, render(a), "ble connecting shows ssid");
            a = baseView(layout);
            a.screen = Screen::Wifi;
            a.wifi = WifiInfo{};
            a.wifi.phase = WifiPhase::BleConnecting;
            a.wifi.ble_name = "INKSTICK-99151C";
            a.wifi.pin = "123456";
            a.wifi.ssid = "HOME";
            const std::vector<uint8_t> base2 = render(a);
            a.wifi.ip = "1.2.3.4";
            a.wifi.error = "ERR";
            expectSameFrame(base2, render(a), "ble connecting ignores ip/error");
        }
        // BleFailed: fixed copy; ssid/ip/error ignored, PIN/BLE name shown.
        {
            AppView a = baseView(layout);
            a.screen = Screen::Wifi;
            a.wifi = WifiInfo{};
            a.wifi.phase = WifiPhase::BleFailed;
            a.wifi.ble_name = "INKSTICK-99151C";
            a.wifi.pin = "123456";
            const std::vector<uint8_t> base = render(a);
            a.wifi.ssid = "HOME";
            a.wifi.ip = "1.2.3.4";
            a.wifi.error = "ERR";
            expectSameFrame(base, render(a), "ble failed ignores ssid/ip/error");
            a.wifi.ble_name = "INKSTICK-000001";
            expectDifferentFrame(base, render(a), "ble failed shows ble_name");
            a = baseView(layout);
            a.screen = Screen::Wifi;
            a.wifi = WifiInfo{};
            a.wifi.phase = WifiPhase::BleFailed;
            a.wifi.ble_name = "INKSTICK-99151C";
            a.wifi.pin = "123456";
            const std::vector<uint8_t> base2 = render(a);
            a.wifi.pin = "654321";
            expectDifferentFrame(base2, render(a), "ble failed shows pin");
        }
    }
}

void testWifiErrorRows()
{
    // Non-Failed phases show a non-empty error below the SSID/IP rows and
    // above the buttons (e.g. FORGET erase failure or SET UP start failure).
    FakeUiDisplay display;
    struct Case {
        WifiPhase phase;
        const char *error;
    };
    const Case cases[] = {
        {WifiPhase::NotConfigured, kWifiErrorSetup},
        {WifiPhase::Offline, kWifiErrorForgetFailed},
        {WifiPhase::Connected, kWifiErrorForgetFailed},
        {WifiPhase::Connecting, kWifiErrorNoCredentials},
    };
    for (int portrait = 0; portrait < 2; ++portrait) {
        const bool p = portrait != 0;
        const Layout layout = p ? Layout::PortraitCCW : Layout::Landscape;
        for (const Case &test_case : cases) {
            AppView view = baseView(layout);
            view.screen = Screen::Wifi;
            view.wifi = WifiInfo{};
            view.wifi.phase = test_case.phase;
            view.wifi.ssid = "HOME";
            if (test_case.phase == WifiPhase::Connected) {
                view.wifi.ip = "192.168.1.42";
            }
            view.wifi.error = test_case.error;
            display.reset();
            CHECK(renderView(display, view));
            char context[96];
            std::snprintf(context, sizeof(context), "wifi error %s portrait=%d",
                          test_case.error, portrait);
            expectText(display, p, p ? 40 : 56, p ? 290 : 212, test_case.error, 2,
                       GrayLevel::Black, context);
        }
    }
}

// -------------------------------------------------------------- DEVICE page

void expectDeviceChrome(const FakeUiDisplay &display, bool portrait)
{
    const int margin = portrait ? 40 : 56;
    expectText(display, portrait, margin, portrait ? 40 : 38, "DEVICE", 4, GrayLevel::Black,
               "device title");
    expectHLine(display, portrait, margin, portrait ? 440 : 744, portrait ? 98 : 96,
                "device line");
    static const char *const kLabels[8] = {
        "SHT40", "BATTERY", "POWER", "WIFI", "RTC UTC", "LOCAL", "NTP", "IMU",
    };
    for (int i = 0; i < 8; ++i) {
        const int y = portrait ? 118 + i * 64 : 118 + i * 38;
        expectText(display, portrait, margin, y, kLabels[i], 2, GrayLevel::DarkGray,
                   "device label");
    }
    const int footer_y = portrait ? 668 : 424;
    expectText(display, portrait, margin, footer_y, "AI: BACK", 2, GrayLevel::Black,
               "device AI back");
    expectText(display, portrait, portrait ? 250 : 500, footer_y, "AI 2s: POWER", 2,
               GrayLevel::Black, "device AI 2s power");
    expectText(display, portrait, margin, portrait ? 730 : 456,
               "A LIGHT-DAY OF FACTS  /  INKSTICK", 1, GrayLevel::DarkGray,
               "device footer");
}

void expectDeviceRow(const FakeUiDisplay &display, bool portrait, int row,
                     const char *value, const char *context)
{
    const int x = portrait ? 40 : 280;
    const int y = portrait ? 118 + row * 64 + 24 : 118 + row * 38;
    expectText(display, portrait, x, y, value, 2, GrayLevel::Black, context);
}

void expectDeviceRows(const FakeUiDisplay &display, bool portrait,
                      const char *const expected[8], const char *context)
{
    for (int row = 0; row < 8; ++row) {
        expectDeviceRow(display, portrait, row, expected[row], context);
    }
}

void testDevicePage()
{
    FakeUiDisplay display;
    const char *base_expected[8] = {
        "23.4 C  45 %RH", "84 %", "battery", "CONNECTED", "2026-12-26 15:42",
        "2026-12-26 23:42", "SYNCED", "arrow down",
    };
    for (int portrait = 0; portrait < 2; ++portrait) {
        const bool p = portrait != 0;
        const Layout layout = p ? Layout::PortraitCCW : Layout::Landscape;
        AppView view = baseView(layout);
        view.screen = Screen::Device;
        display.reset();
        CHECK(renderView(display, view));
        CHECK_EQ(display.last_gray4, false);
        expectDeviceChrome(display, p);
        expectDeviceRows(display, p, base_expected, "device base");
    }

    auto renderDevice = [&](const AppView &view, const char *context,
                            const char *const expected[8], bool portrait) {
        display.reset();
        CHECK(renderView(display, view));
        CHECK_EQ(display.last_gray4, false);
        expectDeviceRows(display, portrait, expected, context);
    };

    // Alternate readings: rounding, USB, 100 %, Offline, NTP not synced,
    // ArrowLeft, negative temperature.
    for (int portrait = 0; portrait < 2; ++portrait) {
        const bool p = portrait != 0;
        AppView view = baseView(p ? Layout::PortraitCCW : Layout::Landscape);
        view.screen = Screen::Device;
        view.sensors.temperature_c = -3.2F;
        view.sensors.humidity_percent = 45.5F;
        view.sensors.battery_percent = 100;
        view.sensors.external_power = true;
        view.wifi.phase = WifiPhase::Offline;
        view.clock.sntp_synced = false;
        view.sensors.orientation = Orientation::ArrowLeft;
        const char *expected[8] = {
            "-3.2 C  46 %RH", "100 %", "USB", "OFFLINE", "2026-12-26 15:42",
            "2026-12-26 23:42", "NOT SYNCED", "arrow left",
        };
        renderDevice(view, "device alt", expected, p);
    }

    // All sensors invalid, RTC invalid, NotConfigured. Invalid RTC must show
    // "--" even though stale utc/local fields are populated.
    for (int portrait = 0; portrait < 2; ++portrait) {
        const bool p = portrait != 0;
        AppView view = baseView(p ? Layout::PortraitCCW : Layout::Landscape);
        view.screen = Screen::Device;
        view.sensors.sht_ok = false;
        view.sensors.battery_ok = false;
        view.sensors.charger_ok = false;
        view.sensors.imu_ok = false;
        view.wifi.phase = WifiPhase::NotConfigured;
        view.clock.valid = false;
        view.clock.sntp_synced = false;
        view.clock.utc = RtcTime{2026, 12, 26, 15, 42, 0};
        view.clock.local = LocalTime{2026, 12, 26, 23, 42, 0};
        const char *expected[8] = {
            "N/A", "N/A", "N/A", "NOT CONFIGURED", "--", "--", "NOT SYNCED", "N/A",
        };
        renderDevice(view, "device invalid", expected, p);
        const std::vector<uint8_t> invalid_frame = captureLogical(display);
        // Invalid RTC ignores the utc/local payload entirely.
        view.clock.utc = RtcTime{};
        view.clock.local = LocalTime{};
        renderDevice(view, "device invalid zero clock", expected, p);
        expectSameFrame(invalid_frame, captureLogical(display),
                        "device invalid RTC ignores utc/local fields");
    }

    // UTC vs LOCAL come from the respective snapshot fields.
    {
        AppView view = baseView(Layout::Landscape);
        view.screen = Screen::Device;
        view.clock.utc = RtcTime{2026, 1, 2, 3, 4, 0};
        view.clock.local = LocalTime{2026, 1, 2, 11, 4, 0};
        const char *expected[8] = {
            "23.4 C  45 %RH", "84 %", "battery", "CONNECTED", "2026-01-02 03:04",
            "2026-01-02 11:04", "SYNCED", "arrow down",
        };
        renderDevice(view, "device utc/local", expected, false);
    }

    // NTP flag is independent from RTC validity (based on sntp_synced).
    {
        AppView view = baseView(Layout::Landscape);
        view.screen = Screen::Device;
        view.clock.valid = false;
        view.clock.sntp_synced = true;
        const char *expected[8] = {
            "23.4 C  45 %RH", "84 %", "battery", "CONNECTED", "--", "--", "SYNCED",
            "arrow down",
        };
        renderDevice(view, "device synced with invalid rtc", expected, false);
    }

    // WIFI phase mapping for DEVICE.
    struct WifiRowCase {
        WifiPhase phase;
        const char *text;
    };
    const WifiRowCase wifi_rows[] = {
        {WifiPhase::NotConfigured, "NOT CONFIGURED"},
        {WifiPhase::Connecting, "CONNECTING"},
        {WifiPhase::Connected, "CONNECTED"},
        {WifiPhase::BleSetup, "SETUP"},
        {WifiPhase::BleConnecting, "SETUP"},
        {WifiPhase::BleFailed, "SETUP"},
        {WifiPhase::Offline, "OFFLINE"},
    };
    for (const WifiRowCase &row : wifi_rows) {
        AppView view = baseView(Layout::Landscape);
        view.screen = Screen::Device;
        view.wifi.phase = row.phase;
        display.reset();
        CHECK(renderView(display, view));
        expectDeviceRow(display, false, 3, row.text, "device wifi row");
    }

    // IMU orientation names.
    struct ImuCase {
        Orientation orientation;
        const char *text;
    };
    const ImuCase imu_rows[] = {
        {Orientation::ArrowUp, "arrow up"},
        {Orientation::ArrowDown, "arrow down"},
        {Orientation::ArrowLeft, "arrow left"},
        {Orientation::ArrowRight, "arrow right"},
        {Orientation::FaceUp, "face up"},
        {Orientation::FaceDown, "face down"},
        {Orientation::Unknown, "unknown"},
    };
    for (const ImuCase &row : imu_rows) {
        AppView view = baseView(Layout::Landscape);
        view.screen = Screen::Device;
        view.sensors.orientation = row.orientation;
        display.reset();
        CHECK(renderView(display, view));
        expectDeviceRow(display, false, 7, row.text, "device imu row");
    }

    // Rounding edges: 44.4 -> 44, 44.5 -> 45; zero temperature.
    {
        AppView view = baseView(Layout::Landscape);
        view.screen = Screen::Device;
        view.sensors.temperature_c = 0.0F;
        view.sensors.humidity_percent = 44.4F;
        display.reset();
        CHECK(renderView(display, view));
        expectDeviceRow(display, false, 0, "0.0 C  44 %RH", "device rounding low");
        view.sensors.humidity_percent = 44.5F;
        CHECK(renderView(display, view));
        expectDeviceRow(display, false, 0, "0.0 C  45 %RH", "device rounding high");
        view.sensors.humidity_percent = 100.0F;
        CHECK(renderView(display, view));
        expectDeviceRow(display, false, 0, "0.0 C  100 %RH", "device humidity 100");
    }
}

// --------------------------------------------------------------- DASHBOARD pages

std::string expectedWeekDayLine(const AppView &view)
{
    if (!view.clock.valid) return "WEEK --  ·  DAY --";
    const int week = wall_clock::isoWeekNumber(view.clock.local.year,
                                               view.clock.local.month,
                                               view.clock.local.day);
    const int day = wall_clock::dayOfYear(view.clock.local.year, view.clock.local.month,
                                          view.clock.local.day);
    if (week <= 0 || day <= 0) return "WEEK --  ·  DAY --";
    char buffer[48];
    std::snprintf(buffer, sizeof(buffer), "WEEK %d  ·  DAY %d", week, day);
    return buffer;
}

std::string expectedDateLine(const AppView &view, bool portrait)
{
    const std::string week_day = expectedWeekDayLine(view);
    if (!view.clock.valid) {
        return portrait ? "--" : "--  ·  " + week_day;
    }
    const int weekday = wall_clock::weekdayIndex(view.clock.local.year, view.clock.local.month,
                                                 view.clock.local.day);
    char buffer[96];
    if (portrait) {
        std::snprintf(buffer, sizeof(buffer), "%s  ·  %04d-%02d-%02d",
                      wall_clock::weekdayNameUpper(weekday), view.clock.local.year,
                      view.clock.local.month, view.clock.local.day);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%s  ·  %04d-%02d-%02d  ·  %s",
                      wall_clock::weekdayNameUpper(weekday), view.clock.local.year,
                      view.clock.local.month, view.clock.local.day, week_day.c_str());
    }
    return buffer;
}

void expectTimeGolden(const FakeUiDisplay &display, const AppView &view, bool portrait,
                      const char *context)
{
    RefCanvas ref(portrait);
    const int bg_index = assets_manifest::dashboardIndex(portrait);
    std::memcpy(ref.bytes.data(), g_ui_frames[static_cast<size_t>(bg_index)].data(),
                kLogicalBytes);
    char time_text[16];
    if (view.clock.valid) {
        std::snprintf(time_text, sizeof(time_text), "%02d:%02d", view.clock.local.hour,
                      view.clock.local.minute);
    } else {
        std::snprintf(time_text, sizeof(time_text), "--:--");
    }
    std::string date = expectedDateLine(view, portrait);
    const std::string week_day = expectedWeekDayLine(view);
    std::string temperature = "N/A";
    std::string humidity = "N/A";
    if (view.sensors.sht_ok) {
        char buffer[32];
        std::snprintf(buffer, sizeof(buffer), portrait ? "%.1f °C" : "%.1f°C",
                      static_cast<double>(view.sensors.temperature_c));
        temperature = buffer;
        const int h = static_cast<int>(view.sensors.humidity_percent + 0.5F);
        std::snprintf(buffer, sizeof(buffer), portrait ? "%d %%RH" : "%d%%RH", h);
        humidity = buffer;
    }
    std::string battery = "N/A";
    if (view.sensors.battery_ok) {
        char buffer[32];
        std::snprintf(buffer, sizeof(buffer), portrait ? "%d %%" : "%d%%",
                      view.sensors.battery_percent);
        battery = buffer;
    }
    const char *power =
        (view.sensors.charger_ok && view.sensors.external_power) ? "USB" : "";
    char footer_buffer[64];
    std::snprintf(footer_buffer, sizeof(footer_buffer), "REFRESH %d MIN  ·  %s",
                  view.time.refresh_minutes,
                  view.clock.sntp_synced ? "NTP SYNCED" : "NTP NOT SYNCED");
    const std::string footer = footer_buffer;

    if (portrait) {
        glyph_draw_text(ref.canvas, GlyphFont::BebasTimePort, 26, 55, time_text,
                        GrayLevel::White);
        glyph_draw_text(ref.canvas, GlyphFont::Oswald18, 30, 255, date.c_str(),
                        GrayLevel::White);
        glyph_draw_text(ref.canvas, GlyphFont::Oswald16, 30, 283, week_day.c_str(),
                        GrayLevel::LightGray);
        glyph_draw_text(ref.canvas, GlyphFont::BebasValuePort, 28, 342, temperature.c_str(),
                        GrayLevel::White);
        glyph_draw_text(ref.canvas, GlyphFont::BebasValuePort, 28, 484, humidity.c_str(),
                        GrayLevel::White);
        glyph_draw_text(ref.canvas, GlyphFont::BebasValuePort, 28, 628, battery.c_str(),
                        GrayLevel::White);
        if (power[0] != '\0') {
            const int width = glyph_text_width(GlyphFont::Oswald16, power);
            glyph_draw_text(ref.canvas, GlyphFont::Oswald16, 450 - width, 617, power,
                            GrayLevel::LightGray);
        }
        const int footer_width = glyph_text_width(GlyphFont::Oswald12, footer.c_str());
        glyph_draw_text(ref.canvas, GlyphFont::Oswald12, 450 - footer_width, 758,
                        footer.c_str(), GrayLevel::LightGray);
    } else {
        glyph_draw_text(ref.canvas, GlyphFont::BebasTimeLand, 32, 50, time_text,
                        GrayLevel::White);
        glyph_draw_text(ref.canvas, GlyphFont::Oswald16, 38, 268, date.c_str(),
                        GrayLevel::LightGray);
        glyph_draw_text(ref.canvas, GlyphFont::BebasValueLand, 36, 332, temperature.c_str(),
                        GrayLevel::White);
        glyph_draw_text(ref.canvas, GlyphFont::BebasValueLand, 300, 332, humidity.c_str(),
                        GrayLevel::White);
        glyph_draw_text(ref.canvas, GlyphFont::BebasValueLand, 566, 332, battery.c_str(),
                        GrayLevel::White);
        if (power[0] != '\0') {
            const int width = glyph_text_width(GlyphFont::Oswald12, power);
            glyph_draw_text(ref.canvas, GlyphFont::Oswald12, 766 - width, 320, power,
                            GrayLevel::LightGray);
        }
        const int footer_width = glyph_text_width(GlyphFont::Oswald12, footer.c_str());
        glyph_draw_text(ref.canvas, GlyphFont::Oswald12, 766 - footer_width, 432,
                        footer.c_str(), GrayLevel::LightGray);
    }

    if (!frameEqual(ref.bytes.data(), display.logical_.data(), kLogicalBytes)) {
        std::fprintf(stderr, "FAIL: %s: DASHBOARD golden mismatch\n", context);
        ++g_failures;
    }
}

void testDashboardPage()
{
    FakeUiDisplay display;

    // Landscape valid time, sensors, battery on battery power.
    AppView land = baseView(Layout::Landscape);
    land.screen = Screen::Dashboard;
    land.clock.local = LocalTime{2026, 12, 26, 20, 3, 0};
    land.clock.sntp_synced = true;
    display.reset();
    CHECK(renderView(display, land));
    CHECK_EQ(display.last_gray4, true);
    expectTimeGolden(display, land, false, "time land valid");

    // Portrait with half-hour offset, 15-minute refresh, USB power and a
    // negative temperature.
    AppView port = baseView(Layout::PortraitCCW);
    port.screen = Screen::Dashboard;
    port.time.utc_offset_minutes = 330;
    port.time.refresh_minutes = 15;
    port.clock.local = LocalTime{2026, 12, 26, 12, 34, 0};
    port.clock.sntp_synced = false;
    port.sensors.temperature_c = -2.5F;
    port.sensors.humidity_percent = 100.0F;
    port.sensors.battery_percent = 100;
    port.sensors.external_power = true;
    display.reset();
    CHECK(renderView(display, port));
    CHECK_EQ(display.last_gray4, true);
    expectTimeGolden(display, port, true, "time port offset/refresh/usb");

    const std::vector<uint8_t> port_frame = captureLogical(display);
    port.sensors.external_power = false;
    CHECK(renderView(display, port));
    expectDifferentFrame(port_frame, captureLogical(display),
                         "time USB label changes frame");
    port.time.refresh_minutes = 5;
    CHECK(renderView(display, port));
    expectDifferentFrame(port_frame, captureLogical(display),
                         "time refresh interval changes frame");

    // Invalid time + missing sensors.
    AppView invalid = baseView(Layout::Landscape);
    invalid.screen = Screen::Dashboard;
    invalid.clock = ClockSnapshot{};
    invalid.sensors.sht_ok = false;
    invalid.sensors.battery_ok = false;
    invalid.sensors.charger_ok = false;
    invalid.time.refresh_minutes = 1;
    display.reset();
    CHECK(renderView(display, invalid));
    CHECK_EQ(display.last_gray4, true);
    expectTimeGolden(display, invalid, false, "time land invalid/N/A");

    // Invalid time in portrait also uses the WEEK/DAY placeholder line.
    AppView invalid_port = baseView(Layout::PortraitCCW);
    invalid_port.screen = Screen::Dashboard;
    invalid_port.clock = ClockSnapshot{};
    invalid_port.sensors.sht_ok = false;
    invalid_port.sensors.battery_ok = false;
    invalid_port.sensors.charger_ok = false;
    invalid_port.time.refresh_minutes = 5;
    display.reset();
    CHECK(renderView(display, invalid_port));
    CHECK_EQ(display.last_gray4, true);
    expectTimeGolden(display, invalid_port, true, "time port invalid/N/A");
}

void testTimeInfoPage()
{
    FakeUiDisplay display;
    for (int portrait = 0; portrait < 2; ++portrait) {
        const bool p = portrait != 0;
        const int margin = p ? 40 : 56;
        const int row_y = p ? 128 : 116;
        const int row_step = p ? 74 : 54;
        const int value_offset = p ? 18 : 16;
        const Layout layout = p ? Layout::PortraitCCW : Layout::Landscape;

        AppView view = baseView(layout);
        view.screen = Screen::TimeInfo;
        view.time.utc_offset_minutes = 480;
        view.time.ntp_server1 = "pool.ntp.org";
        view.time.ntp_server2 = "ntp.aliyun.com";
        view.time.refresh_minutes = 5;
        display.reset();
        CHECK(renderView(display, view));
        CHECK_EQ(display.refresh_calls, 1);
        CHECK_EQ(display.last_gray4, false);
        char context[96];
        std::snprintf(context, sizeof(context), "time info portrait=%d", portrait);
        expectText(display, p, margin, p ? 40 : 38, "TIME", 4, GrayLevel::Black, context);
        expectHLine(display, p, margin, p ? 440 : 744, p ? 98 : 96, context);
        const char *labels[4] = {"TIMEZONE", "NTP SERVER 1", "NTP SERVER 2", "REFRESH"};
        const char *values[4] = {"UTC+08:00", "pool.ntp.org", "ntp.aliyun.com", "5 MIN"};
        for (int i = 0; i < 4; ++i) {
            const int y = row_y + i * row_step;
            expectText(display, p, margin, y, labels[i], 1, GrayLevel::DarkGray, context);
            expectText(display, p, margin, y + value_offset, values[i], 2,
                       GrayLevel::Black, context);
        }
        expectText(display, p, margin, p ? 470 : 366, "SET TIME IN INKPOST", 2,
                   GrayLevel::Black, context);
        expectText(display, p, margin, p ? 690 : 428, "AI: BACK", 2, GrayLevel::Black,
                   context);
        expectText(display, p, margin, p ? 742 : 456, "INKSTICK / TIME", 1,
                   GrayLevel::DarkGray, context);
        // No QR / portal artwork: the old QR block area stays sparse (text only).
        if (p) {
            CHECK(blackFraction(display.logical_.data(), kPortW, kPortH, 140, 150, 440,
                                370) < 0.25);
        } else {
            CHECK(blackFraction(display.logical_.data(), kLandW, kLandH, 56, 136, 299,
                                350) < 0.25);
        }
        const std::vector<uint8_t> defaults = captureLogical(display);

        // A second configuration changes the rendered values (settings come
        // from InkPost; the page is read-only). An empty secondary NTP server
        // and a west offset render explicitly.
        view.time.utc_offset_minutes = -300;
        view.time.ntp_server1 = "time.example.com";
        view.time.ntp_server2.clear();
        view.time.refresh_minutes = 15;
        display.reset();
        CHECK(renderView(display, view));
        CHECK_EQ(display.last_gray4, false);
        expectText(display, p, margin, row_y + value_offset, "UTC-05:00", 2,
                   GrayLevel::Black, context);
        expectText(display, p, margin, row_y + row_step + value_offset,
                   "time.example.com", 2, GrayLevel::Black, context);
        expectText(display, p, margin, row_y + 2 * row_step + value_offset, "NONE", 2,
                   GrayLevel::Black, context);
        expectText(display, p, margin, row_y + 3 * row_step + value_offset, "15 MIN", 2,
                   GrayLevel::Black, context);
        expectDifferentFrame(defaults, captureLogical(display),
                             "time info custom config changes frame");

        // Long NTP hostnames are truncated to the content column with "..." so
        // they can never run past the right margin.
        view.time.ntp_server1 = std::string(63, 'a');
        display.reset();
        CHECK(renderView(display, view));
        const int max_chars = ((p ? 440 : 744) - margin) / 12;
        const std::string truncated =
            std::string(static_cast<size_t>(max_chars - 3), 'a') + "...";
        expectText(display, p, margin, row_y + row_step + value_offset,
                   truncated.c_str(), 2, GrayLevel::Black, "time info long ntp");

        // Half-hour positive offset.
        view.time.utc_offset_minutes = 330;
        display.reset();
        CHECK(renderView(display, view));
        expectText(display, p, margin, row_y + value_offset, "UTC+05:30", 2,
                   GrayLevel::Black, context);
    }
}

// ------------------------------------------------------- all screens/layouts

AppView viewForScreen(Screen screen, Layout layout)
{
    AppView view = baseView(layout);
    view.screen = screen;
    switch (screen) {
    case Screen::Menu:
        view.menu_index = 1;
        break;
    case Screen::LightDay:
        view.deck_page = 24;
        view.arrival_locked = true;
        break;
    case Screen::Settings:
        view.settings_index = 2;
        view.sound_enabled = false;
        break;
    case Screen::Dashboard:
        view.time.utc_offset_minutes = 480;
        view.time.refresh_minutes = 5;
        break;
    case Screen::TimeInfo:
        view.time.utc_offset_minutes = 480;
        view.time.ntp_server1 = "pool.ntp.org";
        view.time.ntp_server2 = "ntp.aliyun.com";
        view.time.refresh_minutes = 5;
        break;
    case Screen::Wifi:
        view.wifi = WifiInfo{};
        view.wifi.phase = WifiPhase::BleSetup;
        view.wifi.ble_name = "INKSTICK-99151C";
        view.wifi.pin = "123456";
        break;
    case Screen::Device:
        break;
    case Screen::About:
        break;
    case Screen::PowerMenu:
        view.power_menu_index = 2;
        break;
    case Screen::PowerOffConfirm:
        view.poweroff_index = 0;
        break;
    case Screen::Sleeping:
        break;
    case Screen::PoweredOff:
        view.poweroff_day = true;
        view.poweroff_variant = 2;
        break;
    }
    return view;
}

bool screenIsMono(Screen screen)
{
    return screen == Screen::Wifi || screen == Screen::Device ||
           screen == Screen::TimeInfo;
}

void testRefreshModesAndRotation()
{
    const Screen screens[] = {
        Screen::Menu,      Screen::LightDay, Screen::Dashboard,      Screen::Settings,
        Screen::TimeInfo,  Screen::Wifi,     Screen::Device,         Screen::About,
        Screen::PowerMenu, Screen::PowerOffConfirm, Screen::Sleeping, Screen::PoweredOff,
    };
    const Layout layouts[] = {
        Layout::Landscape,
        Layout::Landscape180,
        Layout::PortraitCW,
        Layout::PortraitCCW,
    };
    FakeUiDisplay display;
    UiRenderer renderer(display);
    for (Screen screen : screens) {
        for (Layout layout : layouts) {
            display.reset();
            const AppView view = viewForScreen(screen, layout);
            const bool ok = renderer.render(view);
            const bool mono = screenIsMono(screen);
            char context[96];
            std::snprintf(context, sizeof(context), "%s/%s", screenName(screen),
                          layoutName(layout));
            CHECK(ok);
            if (!ok) {
                continue;
            }
            CHECK_EQ(display.refresh_calls, 1);
            CHECK_EQ(display.last_gray4, !mono);
            CHECK_EQ(display.refresh_modes.size(), 1U);
            if (!display.refresh_modes.empty()) {
                CHECK_EQ(static_cast<bool>(display.refresh_modes.back()), !mono);
            }
            CHECK_STR_EQ(renderer.lastRefreshMode(), mono ? "mono full" : "gray4 full");
            expectPanelRotation(display, layout, false, context);

            // Every screen must paint actual content (not a blank frame).
            const int width = logicalWidth(layout);
            const int height = logicalHeight(layout);
            int counts[4] = {0, 0, 0, 0};
            const int total =
                countRegion(display.logical_.data(), width, height, 0, 0, width, height,
                            counts);
            CHECK_EQ(total, width * height);
            CHECK(counts[0] != total);  // not all black
            CHECK(counts[3] != total);  // not all white
            CHECK(counts[0] + counts[3] + counts[1] + counts[2] == total);
        }
    }

    // Exhaustive rotation for the four layouts on MENU (geometry tests cover
    // the transform exhaustively; this verifies the renderer wires it up).
    for (Layout layout : layouts) {
        display.reset();
        CHECK(renderer.render(viewForScreen(Screen::Menu, layout)));
        char context[64];
        std::snprintf(context, sizeof(context), "menu rotation/%s", layoutName(layout));
        expectPanelRotation(display, layout, true, context);
    }
}

// ------------------------------------------------------------- failure paths

void expectPreRefreshFailure(FakeUiDisplay &display, const AppView &view,
                             const char *context)
{
    const std::array<uint8_t, kLogicalBytes> panel_before = display.panel_;
    UiRenderer renderer(display);
    const bool ok = renderer.render(view);
    if (ok) {
        std::fprintf(stderr, "FAIL: %s: render unexpectedly succeeded\n", context);
        ++g_failures;
    }
    if (display.refresh_calls != 0) {
        std::fprintf(stderr, "FAIL: %s: refresh called on pre-refresh failure\n", context);
        ++g_failures;
    }
    if (display.panel_ != panel_before) {
        std::fprintf(stderr, "FAIL: %s: panel modified before failure\n", context);
        ++g_failures;
    }
}

void expectCleanFailure(FakeUiDisplay &display, const AppView &view, const char *context)
{
    display.reset();
    expectPreRefreshFailure(display, view, context);
}

void testFailurePaths()
{
    FakeUiDisplay display;
    const AppView menu_view = viewForScreen(Screen::Menu, Layout::Landscape);

    // Display adapter failures.
    {
        display.reset();
        display.logical_available = false;
        expectPreRefreshFailure(display, menu_view, "null logical buffer");
    }
    {
        display.reset();
        display.panel_available = false;
        expectPreRefreshFailure(display, menu_view, "null panel canvas");
    }
    {
        display.reset();
        display.panel_override = &display.small_canvas_;
        expectPreRefreshFailure(display, menu_view, "wrong panel geometry");
    }
    {
        display.reset();
        display.panel_override = &display.null_canvas_;
        expectPreRefreshFailure(display, menu_view, "panel canvas null data");
    }

    // Invalid screen/layout enum values.
    {
        AppView bad = menu_view;
        bad.screen = static_cast<Screen>(99);
        expectCleanFailure(display, bad, "unknown screen");
    }
    {
        AppView bad = menu_view;
        bad.layout = static_cast<Layout>(99);
        expectCleanFailure(display, bad, "unknown layout");
    }

    // Asset failures (out-of-range selectors) must not blit or refresh.
    {
        AppView bad = viewForScreen(Screen::Menu, Layout::Landscape);
        bad.menu_index = assets_manifest::kMenuFrames;
        expectCleanFailure(display, bad, "menu index 3");
        bad.menu_index = -1;
        expectCleanFailure(display, bad, "menu index -1");
    }
    {
        AppView bad = viewForScreen(Screen::LightDay, Layout::Landscape);
        bad.deck_page = assets_manifest::kDeckCardCount;
        expectCleanFailure(display, bad, "deck page out of range");
        bad.deck_page = -1;
        expectCleanFailure(display, bad, "deck page -1");
    }
    {
        AppView bad = viewForScreen(Screen::Settings, Layout::PortraitCCW);
        bad.settings_index = 5;
        expectCleanFailure(display, bad, "settings index out of range");
    }
    {
        AppView bad = viewForScreen(Screen::PowerMenu, Layout::Landscape);
        bad.power_menu_index = 3;
        expectCleanFailure(display, bad, "power menu index out of range");
    }
    {
        AppView bad = viewForScreen(Screen::PowerOffConfirm, Layout::Landscape);
        bad.poweroff_index = 2;
        expectCleanFailure(display, bad, "poweroff index out of range");
    }
    {
        AppView bad = viewForScreen(Screen::PoweredOff, Layout::PortraitCCW);
        bad.poweroff_variant = assets_manifest::kPowerOffPageVariants;
        expectCleanFailure(display, bad, "poweroff variant out of range");
        bad.poweroff_variant = -1;
        expectCleanFailure(display, bad, "poweroff variant -1");
    }

    // Refresh failures: blit happened, but render() reports failure and
    // propagates the selected mode.
    {
        display.reset();
        display.refresh_result = false;
        UiRenderer renderer(display);
        CHECK(!renderer.render(menu_view));
        CHECK_EQ(display.refresh_calls, 1);
        CHECK_EQ(display.last_gray4, true);
    }
    {
        display.reset();
        display.refresh_result = false;
        UiRenderer renderer(display);
        CHECK(!renderer.render(viewForScreen(Screen::Wifi, Layout::Landscape)));
        CHECK_EQ(display.refresh_calls, 1);
        CHECK_EQ(display.last_gray4, false);
    }

    // lastRefreshMode() is a pass-through to the display adapter.
    {
        display.reset();
        display.mode = "custom";
        UiRenderer renderer(display);
        CHECK_STR_EQ(renderer.lastRefreshMode(), "custom");
        CHECK(renderer.render(menu_view));
        CHECK_STR_EQ(renderer.lastRefreshMode(), "gray4 full");
        CHECK(renderer.render(viewForScreen(Screen::Device, Layout::Landscape)));
        CHECK_STR_EQ(renderer.lastRefreshMode(), "mono full");
    }

    // After all failures, a normal render still works.
    {
        display.reset();
        UiRenderer renderer(display);
        CHECK(renderer.render(viewForScreen(Screen::Settings, Layout::Landscape)));
        CHECK_EQ(display.refresh_calls, 1);
        CHECK_EQ(display.last_gray4, true);
    }
}

}  // namespace

int main()
{
    CHECK(parseRawBlob(ui_rle_start, ui_rle_end, g_ui_blob));
    CHECK(parseRawBlob(lightday_rle_start, lightday_rle_end, g_deck_blob));
    CHECK(loadFrames(g_ui_blob, g_ui_frames));
    CHECK(loadFrames(g_deck_blob, g_deck_frames));
    CHECK_EQ(assets_init_from_image(assets_bin_start,
                                    static_cast<size_t>(assets_bin_end - assets_bin_start)),
             ESP_OK);

    testStaticScreensMatchAssets();
    testMenuStatusGolden();
    testWifiListPhases();
    testWifiBlePinPages();
    testWifiVisibilityRules();
    testWifiErrorRows();
    testDevicePage();
    testDashboardPage();
    testTimeInfoPage();
    testRefreshModesAndRotation();
    testFailurePaths();
    return finishTest("test_ui_renderer");
}
