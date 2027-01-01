// Host tests for ui_geometry: rect semantics, row hit boxes (including the
// halfway-split gaps and the new MENU split), WIFI buttons/actions, panel<->
// logical mapping, orientation/swipe mapping and 2bpp rotation/copy.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "ui_geometry.h"
#include "ui_test_helpers.h"

namespace {

constexpr int kLandW = 800;
constexpr int kLandH = 480;
constexpr int kPortW = 480;
constexpr int kPortH = 800;

constexpr Screen kScreens[] = {
    Screen::Menu,     Screen::LightDay, Screen::Dashboard,      Screen::Settings,
    Screen::TimeInfo, Screen::Wifi,     Screen::Device,         Screen::About,
    Screen::PowerMenu, Screen::PowerOffConfirm, Screen::Sleeping, Screen::PoweredOff,
};
constexpr Layout kLayouts[] = {
    Layout::Landscape,
    Layout::Landscape180,
    Layout::PortraitCW,
    Layout::PortraitCCW,
};
// Keep in WifiPhase enum order: the independent specification table below is
// indexed by static_cast<int>(phase).
constexpr WifiPhase kPhases[] = {
    WifiPhase::NotConfigured, WifiPhase::Connecting,    WifiPhase::Connected,
    WifiPhase::Offline,       WifiPhase::BleSetup,      WifiPhase::BleConnecting,
    WifiPhase::BleFailed,
};

int logicalWidth(Layout layout)
{
    return (layout == Layout::PortraitCW || layout == Layout::PortraitCCW) ? kPortW : kLandW;
}

int logicalHeight(Layout layout)
{
    return (layout == Layout::PortraitCW || layout == Layout::PortraitCCW) ? kPortH : kLandH;
}

bool isPortraitLayout(Layout layout)
{
    return layout == Layout::PortraitCW || layout == Layout::PortraitCCW;
}

// Independent specification tables (visual rows from render_ui.py, gaps split
// halfway, x strip 24..776 / 20..460).
struct RowRange {
    int y0;
    int y1;
};

struct StripSpec {
    int x0;
    int x1;
    int count;
    RowRange rows[6];
};

constexpr StripSpec kMenuLand{24, 776, 2, {{176, 280}, {280, 384}}};
constexpr StripSpec kMenuPort{20, 460, 2, {{206, 305}, {305, 404}}};
constexpr StripSpec kSettingsLand{
    24, 776, 4, {{144, 213}, {213, 283}, {283, 353}, {353, 422}}};
constexpr StripSpec kSettingsPort{
    20, 460, 6, {{162, 233}, {233, 303}, {303, 373}, {373, 443}, {443, 513}, {513, 584}}};
constexpr StripSpec kPowerMenuLand{24, 776, 3, {{192, 264}, {264, 336}, {336, 408}}};
constexpr StripSpec kPowerMenuPort{20, 460, 3, {{206, 300}, {300, 394}, {394, 488}}};
constexpr StripSpec kPowerOffLand{24, 776, 2, {{282, 352}, {352, 422}}};
constexpr StripSpec kPowerOffPort{20, 460, 2, {{326, 420}, {420, 514}}};

constexpr Rect kAboutDeckLand{38, 258, 726, 112};
constexpr Rect kAboutDeckPort{30, 346, 420, 164};

Rect expectedWifiRect(Layout layout, int slot)
{
    if (slot < 0 || slot >= 3) {
        return Rect{};
    }
    if (isPortraitLayout(layout)) {
        return Rect{40, 420 + slot * 70, 400, 50};
    }
    return Rect{56, 236 + slot * 64, 384, 44};
}

WifiButtonAction expectedWifiAction(WifiPhase phase, int slot)
{
    // NotConfigured / Connecting / Connected / Offline / BleSetup /
    // BleConnecting / BleFailed.
    static constexpr WifiButtonAction kActions[7][3] = {
        {WifiButtonAction::StartSetup, WifiButtonAction::None, WifiButtonAction::None},
        {WifiButtonAction::None, WifiButtonAction::None, WifiButtonAction::None},
        {WifiButtonAction::Reconnect, WifiButtonAction::Forget, WifiButtonAction::None},
        {WifiButtonAction::Reconnect, WifiButtonAction::StartSetup,
         WifiButtonAction::Forget},
        {WifiButtonAction::None, WifiButtonAction::None, WifiButtonAction::None},
        {WifiButtonAction::None, WifiButtonAction::None, WifiButtonAction::None},
        {WifiButtonAction::None, WifiButtonAction::None, WifiButtonAction::None},
    };
    const int phase_index = static_cast<int>(phase);
    if (phase_index < 0 || phase_index >= 7 || slot < 0 || slot >= 3) {
        return WifiButtonAction::None;
    }
    return kActions[phase_index][slot];
}

const char *expectedWifiLabel(WifiPhase phase, int slot)
{
    switch (expectedWifiAction(phase, slot)) {
    case WifiButtonAction::StartSetup: return "SET UP WIFI";
    case WifiButtonAction::Reconnect: return "RECONNECT";
    case WifiButtonAction::Forget: return "FORGET WIFI";
    case WifiButtonAction::None: return nullptr;
    }
    return nullptr;
}

Hit expectedHit(Screen screen, Layout layout, WifiPhase phase, int x, int y)
{
    const bool portrait = isPortraitLayout(layout);
    auto strip = [&](const StripSpec &land, const StripSpec &port, HitKind kind) -> Hit {
        const StripSpec &spec = portrait ? port : land;
        if (x < spec.x0 || x >= spec.x1) {
            return Hit{};
        }
        for (int i = 0; i < spec.count; ++i) {
            if (y >= spec.rows[i].y0 && y < spec.rows[i].y1) {
                return Hit{kind, i};
            }
        }
        return Hit{};
    };

    switch (screen) {
    case Screen::Menu:
        return strip(kMenuLand, kMenuPort, HitKind::MenuItem);
    case Screen::Settings:
        return strip(kSettingsLand, kSettingsPort, HitKind::SettingsRow);
    case Screen::PowerMenu:
        return strip(kPowerMenuLand, kPowerMenuPort, HitKind::PowerMenuChoice);
    case Screen::PowerOffConfirm:
        return strip(kPowerOffLand, kPowerOffPort, HitKind::PowerOffChoice);
    case Screen::Wifi:
        for (int slot = 0; slot < 3; ++slot) {
            if (expectedWifiAction(phase, slot) == WifiButtonAction::None) {
                continue;
            }
            if (expectedWifiRect(layout, slot).contains(x, y)) {
                return Hit{HitKind::WifiButton, slot};
            }
        }
        return Hit{};
    case Screen::About: {
        const Rect &deck = portrait ? kAboutDeckPort : kAboutDeckLand;
        if (deck.contains(x, y)) {
            return Hit{HitKind::AboutDeck, 0};
        }
        return Hit{};
    }
    case Screen::LightDay:
    case Screen::Dashboard:
    case Screen::TimeInfo:
    case Screen::Device:
    case Screen::Sleeping:
    case Screen::PoweredOff:
        return Hit{};
    }
    return Hit{};
}

void checkPixels(Screen screen, Layout layout, WifiPhase phase)
{
    const int width = logicalWidth(layout);
    const int height = logicalHeight(layout);
    int mismatches = 0;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const Hit actual = hitTest(screen, layout, phase, x, y);
            const Hit expected = expectedHit(screen, layout, phase, x, y);
            if (actual.kind != expected.kind || actual.index != expected.index) {
                if (mismatches < 5) {
                    std::fprintf(stderr,
                                 "hit mismatch %s/%s/%s at (%d,%d): got kind=%d idx=%d, "
                                 "want kind=%d idx=%d\n",
                                 screenName(screen), layoutName(layout),
                                 wifi_phase_name(phase), x, y,
                                 static_cast<int>(actual.kind), actual.index,
                                 static_cast<int>(expected.kind), expected.index);
                }
                ++mismatches;
            }
        }
    }
    CHECK_EQ(mismatches, 0);
}

void testRectContains()
{
    const Rect rect{10, 20, 30, 40};
    CHECK(rect.contains(10, 20));
    CHECK(rect.contains(39, 59));
    CHECK(rect.contains(10, 59));
    CHECK(rect.contains(39, 20));
    CHECK(!rect.contains(9, 20));
    CHECK(!rect.contains(10, 19));
    CHECK(!rect.contains(40, 20));
    CHECK(!rect.contains(10, 60));
    CHECK(!rect.contains(40, 60));

    const Rect empty{};
    CHECK(!empty.contains(0, 0));
    CHECK(!empty.contains(10, 20));

    const Rect one{5, 6, 1, 1};
    CHECK(one.contains(5, 6));
    CHECK(!one.contains(6, 6));
    CHECK(!one.contains(5, 7));
}

void testTargetedBoundaries()
{
    // MENU landscape: split gap between visual rows 180..276 / 284..380 at
    // y=280; strip padded to 176..384 and x=24..776.
    for (Layout layout : {Layout::Landscape, Layout::Landscape180}) {
        CHECK_EQ(hitTest(Screen::Menu, layout, WifiPhase::NotConfigured, 24, 176).index, 0);
        CHECK_EQ(hitTest(Screen::Menu, layout, WifiPhase::NotConfigured, 775, 279).index, 0);
        CHECK_EQ(hitTest(Screen::Menu, layout, WifiPhase::NotConfigured, 24, 280).index, 1);
        CHECK_EQ(hitTest(Screen::Menu, layout, WifiPhase::NotConfigured, 775, 383).index, 1);
        CHECK_EQ(hitTest(Screen::Menu, layout, WifiPhase::NotConfigured, 400, 228).index, 0);
        CHECK_EQ(hitTest(Screen::Menu, layout, WifiPhase::NotConfigured, 400, 332).index, 1);
        CHECK_EQ(hitTest(Screen::Menu, layout, WifiPhase::NotConfigured, 400, 384).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Menu, layout, WifiPhase::NotConfigured, 23, 228).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Menu, layout, WifiPhase::NotConfigured, 776, 228).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Menu, layout, WifiPhase::NotConfigured, 24, 175).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Menu, layout, WifiPhase::NotConfigured, 24, 384).kind,
                 HitKind::None);
    }
    // MENU portrait: x=20..460, rows 206..305 / 305..404.
    for (Layout layout : {Layout::PortraitCW, Layout::PortraitCCW}) {
        CHECK_EQ(hitTest(Screen::Menu, layout, WifiPhase::NotConfigured, 20, 206).index, 0);
        CHECK_EQ(hitTest(Screen::Menu, layout, WifiPhase::NotConfigured, 459, 304).index, 0);
        CHECK_EQ(hitTest(Screen::Menu, layout, WifiPhase::NotConfigured, 20, 305).index, 1);
        CHECK_EQ(hitTest(Screen::Menu, layout, WifiPhase::NotConfigured, 459, 403).index, 1);
        CHECK_EQ(hitTest(Screen::Menu, layout, WifiPhase::NotConfigured, 19, 250).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Menu, layout, WifiPhase::NotConfigured, 460, 250).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Menu, layout, WifiPhase::NotConfigured, 20, 205).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Menu, layout, WifiPhase::NotConfigured, 20, 404).kind,
                 HitKind::None);
    }

    // SETTINGS landscape rows (4 visible slots, double-line): 144..213 /
    // 213..283 / 283..353 / 353..422.
    for (Layout layout : {Layout::Landscape, Layout::Landscape180}) {
        const int starts[] = {144, 213, 283, 353};
        const int ends[] = {213, 283, 353, 422};
        for (int row = 0; row < 4; ++row) {
            CHECK_EQ(hitTest(Screen::Settings, layout, WifiPhase::NotConfigured, 24,
                             starts[row])
                         .index,
                     row);
            CHECK_EQ(hitTest(Screen::Settings, layout, WifiPhase::NotConfigured, 775,
                             ends[row] - 1)
                         .index,
                     row);
        }
        CHECK_EQ(hitTest(Screen::Settings, layout, WifiPhase::NotConfigured, 400, 143).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Settings, layout, WifiPhase::NotConfigured, 400, 422).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Settings, layout, WifiPhase::NotConfigured, 23, 210).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Settings, layout, WifiPhase::NotConfigured, 776, 210).kind,
                 HitKind::None);
    }
    // SETTINGS portrait rows (6 slots): 162..233 / 233..303 / 303..373 /
    // 373..443 / 443..513 / 513..584.
    for (Layout layout : {Layout::PortraitCW, Layout::PortraitCCW}) {
        const int starts[] = {162, 233, 303, 373, 443, 513};
        const int ends[] = {233, 303, 373, 443, 513, 584};
        for (int row = 0; row < 6; ++row) {
            CHECK_EQ(hitTest(Screen::Settings, layout, WifiPhase::NotConfigured, 20,
                             starts[row])
                         .index,
                     row);
            CHECK_EQ(hitTest(Screen::Settings, layout, WifiPhase::NotConfigured, 459,
                             ends[row] - 1)
                         .index,
                     row);
        }
        CHECK_EQ(hitTest(Screen::Settings, layout, WifiPhase::NotConfigured, 240, 161).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Settings, layout, WifiPhase::NotConfigured, 240, 584).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Settings, layout, WifiPhase::NotConfigured, 19, 210).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Settings, layout, WifiPhase::NotConfigured, 460, 210).kind,
                 HitKind::None);
    }

    // POWER menu rows: landscape 192..264 / 264..336 / 336..408;
    // portrait 206..300 / 300..394 / 394..488.
    for (Layout layout : {Layout::Landscape, Layout::Landscape180}) {
        const int ys[] = {192, 263, 264, 335, 336, 407};
        for (int row = 0; row < 3; ++row) {
            CHECK_EQ(hitTest(Screen::PowerMenu, layout, WifiPhase::NotConfigured, 24,
                             ys[row * 2])
                         .index,
                     row);
            CHECK_EQ(hitTest(Screen::PowerMenu, layout, WifiPhase::NotConfigured, 775,
                             ys[row * 2 + 1])
                         .index,
                     row);
        }
        CHECK_EQ(hitTest(Screen::PowerMenu, layout, WifiPhase::NotConfigured, 400, 191).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::PowerMenu, layout, WifiPhase::NotConfigured, 400, 408).kind,
                 HitKind::None);
    }
    for (Layout layout : {Layout::PortraitCW, Layout::PortraitCCW}) {
        const int ys[] = {206, 299, 300, 393, 394, 487};
        for (int row = 0; row < 3; ++row) {
            CHECK_EQ(hitTest(Screen::PowerMenu, layout, WifiPhase::NotConfigured, 20,
                             ys[row * 2])
                         .index,
                     row);
            CHECK_EQ(hitTest(Screen::PowerMenu, layout, WifiPhase::NotConfigured, 459,
                             ys[row * 2 + 1])
                         .index,
                     row);
        }
        CHECK_EQ(hitTest(Screen::PowerMenu, layout, WifiPhase::NotConfigured, 240, 205).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::PowerMenu, layout, WifiPhase::NotConfigured, 240, 488).kind,
                 HitKind::None);
    }

    // POWER OFF? 0=POWER OFF top, 1=CANCEL bottom.
    for (Layout layout : {Layout::Landscape, Layout::Landscape180}) {
        CHECK_EQ(hitTest(Screen::PowerOffConfirm, layout, WifiPhase::NotConfigured, 24, 282)
                     .index,
                 0);
        CHECK_EQ(hitTest(Screen::PowerOffConfirm, layout, WifiPhase::NotConfigured, 775, 351)
                     .index,
                 0);
        CHECK_EQ(hitTest(Screen::PowerOffConfirm, layout, WifiPhase::NotConfigured, 24, 352)
                     .index,
                 1);
        CHECK_EQ(hitTest(Screen::PowerOffConfirm, layout, WifiPhase::NotConfigured, 775, 421)
                     .index,
                 1);
        CHECK_EQ(hitTest(Screen::PowerOffConfirm, layout, WifiPhase::NotConfigured, 400, 281)
                     .kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::PowerOffConfirm, layout, WifiPhase::NotConfigured, 400, 422)
                     .kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::PowerOffConfirm, layout, WifiPhase::NotConfigured, 23, 300)
                     .kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::PowerOffConfirm, layout, WifiPhase::NotConfigured, 776, 400)
                     .kind,
                 HitKind::None);
    }
    for (Layout layout : {Layout::PortraitCW, Layout::PortraitCCW}) {
        CHECK_EQ(hitTest(Screen::PowerOffConfirm, layout, WifiPhase::NotConfigured, 20, 326)
                     .index,
                 0);
        CHECK_EQ(hitTest(Screen::PowerOffConfirm, layout, WifiPhase::NotConfigured, 459, 419)
                     .index,
                 0);
        CHECK_EQ(hitTest(Screen::PowerOffConfirm, layout, WifiPhase::NotConfigured, 20, 420)
                     .index,
                 1);
        CHECK_EQ(hitTest(Screen::PowerOffConfirm, layout, WifiPhase::NotConfigured, 459, 513)
                     .index,
                 1);
        CHECK_EQ(hitTest(Screen::PowerOffConfirm, layout, WifiPhase::NotConfigured, 240, 325)
                     .kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::PowerOffConfirm, layout, WifiPhase::NotConfigured, 240, 514)
                     .kind,
                 HitKind::None);
    }

    // WIFI buttons (landscape): half-open x=56..440, y=236..280 / 300..344 / 364..408.
    for (Layout layout : {Layout::Landscape, Layout::Landscape180}) {
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 56, 236).index, 0);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 439, 279).index, 0);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 55, 250).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 440, 250).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 248, 235).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 248, 280).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 248, 299).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 248, 300).index, 1);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 248, 343).index, 1);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 248, 344).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 248, 363).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 248, 364).index, 2);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 248, 407).index, 2);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 248, 408).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 441, 250).kind,
                 HitKind::None);
    }
    // WIFI buttons (portrait): x=40..440, y=420..470 / 490..540 / 560..610.
    for (Layout layout : {Layout::PortraitCW, Layout::PortraitCCW}) {
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 40, 420).index, 0);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 439, 469).index, 0);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 39, 445).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 440, 445).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 240, 419).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 240, 470).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 240, 489).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 240, 490).index, 1);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 240, 539).index, 1);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 240, 540).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 240, 559).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 240, 560).index, 2);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 240, 609).index, 2);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 240, 610).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Offline, 441, 445).kind,
                 HitKind::None);
    }

    // Content and transient screens ignore taps everywhere.
    for (Screen screen : {Screen::LightDay, Screen::Device, Screen::TimeInfo,
                          Screen::Sleeping, Screen::PoweredOff}) {
        for (Layout layout : kLayouts) {
            CHECK_EQ(hitTest(screen, layout, WifiPhase::Offline, 30, 210).kind, HitKind::None);
            CHECK_EQ(hitTest(screen, layout, WifiPhase::Offline, 400, 250).kind, HitKind::None);
            CHECK_EQ(hitTest(screen, layout, WifiPhase::Offline, 248, 258).kind, HitKind::None);
            CHECK_EQ(hitTest(screen, layout, WifiPhase::Offline, 240, 445).kind, HitKind::None);
        }
    }

    // ABOUT: only THE DECK block opens the book; the rest stays inert.
    for (Layout layout : {Layout::Landscape, Layout::Landscape180}) {
        CHECK_EQ(hitTest(Screen::About, layout, WifiPhase::Offline, 38, 258).kind,
                 HitKind::AboutDeck);
        CHECK_EQ(hitTest(Screen::About, layout, WifiPhase::Offline, 763, 369).kind,
                 HitKind::AboutDeck);
        CHECK_EQ(hitTest(Screen::About, layout, WifiPhase::Offline, 37, 320).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::About, layout, WifiPhase::Offline, 400, 370).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::About, layout, WifiPhase::Offline, 400, 100).kind,
                 HitKind::None);
    }
    for (Layout layout : {Layout::PortraitCW, Layout::PortraitCCW}) {
        CHECK_EQ(hitTest(Screen::About, layout, WifiPhase::Offline, 30, 346).kind,
                 HitKind::AboutDeck);
        CHECK_EQ(hitTest(Screen::About, layout, WifiPhase::Offline, 449, 509).kind,
                 HitKind::AboutDeck);
        CHECK_EQ(hitTest(Screen::About, layout, WifiPhase::Offline, 29, 430).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::About, layout, WifiPhase::Offline, 240, 510).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::About, layout, WifiPhase::Offline, 240, 100).kind,
                 HitKind::None);
    }
}

void testSettingsWindow()
{
    // Landscape shows four rows, portrait six.
    CHECK_EQ(settingsVisibleRows(Layout::Landscape), 4);
    CHECK_EQ(settingsVisibleRows(Layout::Landscape180), 4);
    CHECK_EQ(settingsVisibleRows(Layout::PortraitCW), 6);
    CHECK_EQ(settingsVisibleRows(Layout::PortraitCCW), 6);

    // Up to the visible count: everything fits, no scroll. Beyond it the
    // window stays bottom-anchored to the selection and clamps at both ends.
    for (Layout layout : {Layout::Landscape, Layout::Landscape180, Layout::PortraitCW,
                          Layout::PortraitCCW}) {
        const int visible = settingsVisibleRows(layout);
        for (int row_count = 0; row_count <= visible; ++row_count) {
            for (int selected = 0; selected < row_count; ++selected) {
                CHECK_EQ(settingsWindowStart(layout, selected, row_count), 0);
            }
        }
        for (int row_count = visible + 1; row_count <= visible + 4; ++row_count) {
            for (int selected = 0; selected < row_count; ++selected) {
                const int expected =
                    std::max(0, std::min(selected - (visible - 1), row_count - visible));
                CHECK_EQ(settingsWindowStart(layout, selected, row_count), expected);
            }
        }
    }
    // Current SETTINGS (5 rows): landscape rolls once to show ABOUT; portrait
    // shows all five.
    CHECK_EQ(settingsWindowStart(Layout::Landscape, 0, 5), 0);
    CHECK_EQ(settingsWindowStart(Layout::Landscape, 3, 5), 0);
    CHECK_EQ(settingsWindowStart(Layout::Landscape, 4, 5), 1);
    CHECK_EQ(settingsWindowStart(Layout::PortraitCCW, 4, 5), 0);
    // General 10-row cases.
    CHECK_EQ(settingsWindowStart(Layout::Landscape, 0, 10), 0);
    CHECK_EQ(settingsWindowStart(Layout::Landscape, 3, 10), 0);
    CHECK_EQ(settingsWindowStart(Layout::Landscape, 4, 10), 1);
    CHECK_EQ(settingsWindowStart(Layout::Landscape, 9, 10), 6);
    CHECK_EQ(settingsWindowStart(Layout::PortraitCW, 0, 10), 0);
    CHECK_EQ(settingsWindowStart(Layout::PortraitCW, 5, 10), 0);
    CHECK_EQ(settingsWindowStart(Layout::PortraitCW, 6, 10), 1);
    CHECK_EQ(settingsWindowStart(Layout::PortraitCW, 9, 10), 4);
    CHECK_EQ(settingsWindowStart(Layout::Landscape, -1, 10), 0);
    CHECK_EQ(settingsWindowStart(Layout::PortraitCW, -1, 10), 0);
    CHECK_EQ(settingsWindowStart(Layout::Landscape, 99, 10), 6);
    CHECK_EQ(settingsWindowStart(Layout::PortraitCW, 99, 10), 4);
}

void testExhaustiveHitTesting()
{
    // Every logical pixel on every screen/layout/phase must match the spec
    // tables: boundaries, halfway-split gaps and dead margins included.
    for (Screen screen : kScreens) {
        const bool ignores_phase = screen != Screen::Wifi;
        for (Layout layout : kLayouts) {
            if (ignores_phase) {
                checkPixels(screen, layout, WifiPhase::NotConfigured);
            } else {
                for (WifiPhase phase : kPhases) {
                    checkPixels(screen, layout, phase);
                }
            }
        }
    }
}

void testWifiButtonsAndActions()
{
    for (Layout layout : kLayouts) {
        for (int slot = 0; slot < 3; ++slot) {
            const Rect rect = wifiButtonRect(layout, slot);
            const Rect expected = expectedWifiRect(layout, slot);
            CHECK_EQ(rect.x, expected.x);
            CHECK_EQ(rect.y, expected.y);
            CHECK_EQ(rect.w, expected.w);
            CHECK_EQ(rect.h, expected.h);
            CHECK(rect.contains(rect.x, rect.y));
            CHECK(rect.contains(rect.x + rect.w - 1, rect.y + rect.h - 1));
            CHECK(!rect.contains(rect.x + rect.w, rect.y));
            CHECK(!rect.contains(rect.x, rect.y + rect.h));
            CHECK(!rect.contains(rect.x - 1, rect.y));
            CHECK(!rect.contains(rect.x, rect.y - 1));
        }
        const Rect invalid_low = wifiButtonRect(layout, -1);
        const Rect invalid_high = wifiButtonRect(layout, 3);
        CHECK_EQ(invalid_low.w, 0);
        CHECK_EQ(invalid_low.h, 0);
        CHECK(!invalid_low.contains(0, 0));
        CHECK_EQ(invalid_high.w, 0);
        CHECK(!invalid_high.contains(60, 250));
        const Rect invalid_layout = wifiButtonRect(static_cast<Layout>(99), 0);
        CHECK_EQ(invalid_layout.w, 0);
        CHECK_EQ(invalid_layout.h, 0);
        CHECK_EQ(
            hitTest(Screen::Wifi, static_cast<Layout>(99), WifiPhase::Offline, 248, 258).kind,
            HitKind::None);
        CHECK_EQ(
            hitTest(Screen::Menu, static_cast<Layout>(99), WifiPhase::Offline, 30, 210).kind,
            HitKind::None);

        for (WifiPhase phase : kPhases) {
            for (int slot = -1; slot <= 3; ++slot) {
                const WifiButtonAction action = wifiButtonAction(phase, slot);
                const WifiButtonAction expected = expectedWifiAction(phase, slot);
                CHECK(action == expected);
                const char *label = wifiButtonLabel(phase, slot);
                const char *expected_label = expectedWifiLabel(phase, slot);
                CHECK_STR_EQ(label, expected_label);
                CHECK_EQ(label != nullptr, action != WifiButtonAction::None);

                if (slot >= 0 && slot < 3) {
                    const Rect rect = wifiButtonRect(layout, slot);
                    const int cx = rect.x + rect.w / 2;
                    const int cy = rect.y + rect.h / 2;
                    const Hit hit = hitTest(Screen::Wifi, layout, phase, cx, cy);
                    if (action == WifiButtonAction::None) {
                        CHECK_EQ(hit.kind, HitKind::None);
                        CHECK_EQ(hit.index, -1);
                    } else {
                        CHECK_EQ(hit.kind, HitKind::WifiButton);
                        CHECK_EQ(hit.index, slot);
                    }
                }
            }
        }
        // Inactive slots inside the button strip must not hit (phase gating).
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::NotConfigured, 248, 322).kind,
                 HitKind::None);
        CHECK_EQ(hitTest(Screen::Wifi, layout, WifiPhase::Connected, 248, 386).kind,
                 HitKind::None);
        for (int slot = 0; slot < 3; ++slot) {
            const Rect rect = wifiButtonRect(layout, slot);
            const int cx = rect.x + rect.w / 2;
            const int cy = rect.y + rect.h / 2;
            for (WifiPhase phase : {WifiPhase::Connecting, WifiPhase::BleSetup,
                                    WifiPhase::BleConnecting, WifiPhase::BleFailed}) {
                CHECK_EQ(hitTest(Screen::Wifi, layout, phase, cx, cy).kind, HitKind::None);
            }
        }
    }
}

void testOrientationAndSwipe()
{
    CHECK(layoutFromOrientation(Orientation::ArrowDown, Layout::PortraitCW) ==
          Layout::Landscape);
    CHECK(layoutFromOrientation(Orientation::ArrowUp, Layout::PortraitCCW) ==
          Layout::Landscape180);
    CHECK(layoutFromOrientation(Orientation::ArrowRight, Layout::Landscape) ==
          Layout::PortraitCCW);
    CHECK(layoutFromOrientation(Orientation::ArrowLeft, Layout::Landscape180) ==
          Layout::PortraitCW);
    for (Orientation pass_through :
         {Orientation::Unknown, Orientation::FaceUp, Orientation::FaceDown}) {
        for (Layout current : kLayouts) {
            CHECK(layoutFromOrientation(pass_through, current) == current);
        }
    }

    CHECK(swipeLeftIsNext(Layout::Landscape));
    CHECK(swipeLeftIsNext(Layout::PortraitCCW));
    CHECK(!swipeLeftIsNext(Layout::Landscape180));
    CHECK(!swipeLeftIsNext(Layout::PortraitCW));
}

void testPanelToLogical()
{
    int lx = -99;
    int ly = -99;

    // Identity copy.
    CHECK(panelToLogical(Layout::Landscape, 0, 0, lx, ly));
    CHECK_EQ(lx, 0);
    CHECK_EQ(ly, 0);
    CHECK(panelToLogical(Layout::Landscape, 799, 479, lx, ly));
    CHECK_EQ(lx, 799);
    CHECK_EQ(ly, 479);
    CHECK(panelToLogical(Layout::Landscape, 123, 456, lx, ly));
    CHECK_EQ(lx, 123);
    CHECK_EQ(ly, 456);

    // Landscape 180: (x,y) -> (799-x, 479-y).
    CHECK(panelToLogical(Layout::Landscape180, 0, 0, lx, ly));
    CHECK_EQ(lx, 799);
    CHECK_EQ(ly, 479);
    CHECK(panelToLogical(Layout::Landscape180, 799, 479, lx, ly));
    CHECK_EQ(lx, 0);
    CHECK_EQ(ly, 0);
    CHECK(panelToLogical(Layout::Landscape180, 10, 20, lx, ly));
    CHECK_EQ(lx, 789);
    CHECK_EQ(ly, 459);

    // Portrait CCW: panel (x,y) = logical (y, 479-x) -> (479-y, x).
    CHECK(panelToLogical(Layout::PortraitCCW, 0, 0, lx, ly));
    CHECK_EQ(lx, 479);
    CHECK_EQ(ly, 0);
    CHECK(panelToLogical(Layout::PortraitCCW, 799, 0, lx, ly));
    CHECK_EQ(lx, 479);
    CHECK_EQ(ly, 799);
    CHECK(panelToLogical(Layout::PortraitCCW, 0, 479, lx, ly));
    CHECK_EQ(lx, 0);
    CHECK_EQ(ly, 0);
    CHECK(panelToLogical(Layout::PortraitCCW, 799, 479, lx, ly));
    CHECK_EQ(lx, 0);
    CHECK_EQ(ly, 799);
    CHECK(panelToLogical(Layout::PortraitCCW, 100, 200, lx, ly));
    CHECK_EQ(lx, 279);
    CHECK_EQ(ly, 100);

    // Portrait CW: panel (x,y) = logical (799-y, x) -> (y, 799-x).
    CHECK(panelToLogical(Layout::PortraitCW, 0, 0, lx, ly));
    CHECK_EQ(lx, 0);
    CHECK_EQ(ly, 799);
    CHECK(panelToLogical(Layout::PortraitCW, 799, 0, lx, ly));
    CHECK_EQ(lx, 0);
    CHECK_EQ(ly, 0);
    CHECK(panelToLogical(Layout::PortraitCW, 0, 479, lx, ly));
    CHECK_EQ(lx, 479);
    CHECK_EQ(ly, 799);
    CHECK(panelToLogical(Layout::PortraitCW, 799, 479, lx, ly));
    CHECK_EQ(lx, 479);
    CHECK_EQ(ly, 0);
    CHECK(panelToLogical(Layout::PortraitCW, 100, 200, lx, ly));
    CHECK_EQ(lx, 200);
    CHECK_EQ(ly, 699);

    // Out-of-panel coordinates are rejected instead of wrapping.
    for (Layout layout : kLayouts) {
        CHECK(!panelToLogical(layout, -1, 0, lx, ly));
        CHECK(!panelToLogical(layout, 0, -1, lx, ly));
        CHECK(!panelToLogical(layout, 800, 0, lx, ly));
        CHECK(!panelToLogical(layout, 0, 480, lx, ly));
        CHECK(!panelToLogical(layout, 800, 480, lx, ly));
    }
    CHECK(!panelToLogical(static_cast<Layout>(99), 10, 10, lx, ly));

    // Every panel pixel maps to a valid logical pixel and the mapping is a
    // bijection over the logical frame for all four layouts.
    for (Layout layout : kLayouts) {
        const int width = logicalWidth(layout);
        const int height = logicalHeight(layout);
        std::vector<uint8_t> seen(static_cast<size_t>(width) * height, 0);
        int mapped = 0;
        int out_of_range = 0;
        int duplicate = 0;
        for (int py = 0; py < kLandH; ++py) {
            for (int px = 0; px < kLandW; ++px) {
                if (!panelToLogical(layout, px, py, lx, ly)) {
                    ++out_of_range;
                    continue;
                }
                if (lx < 0 || ly < 0 || lx >= width || ly >= height) {
                    ++out_of_range;
                    continue;
                }
                const size_t index = static_cast<size_t>(ly) * width + lx;
                if (seen[index] != 0) {
                    ++duplicate;
                }
                seen[index] = 1;
                ++mapped;
            }
        }
        CHECK_EQ(out_of_range, 0);
        CHECK_EQ(duplicate, 0);
        CHECK_EQ(mapped, width * height);
    }
}

std::vector<uint8_t> makePattern(size_t size, uint8_t seed)
{
    std::vector<uint8_t> out(size);
    uint32_t state = static_cast<uint32_t>(seed) * 2654435761U + 0x9E3779B9U;
    for (size_t i = 0; i < size; ++i) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        out[i] = static_cast<uint8_t>(state & 0xFFU);
    }
    return out;
}

void testBlitLogicalToDisplay()
{
    constexpr int kGuard = 32;
    constexpr uint8_t kGuardByte = 0xA5U;
    constexpr int kLandBytes = 96000;

    // Landscape: straight byte copy (panel 180-degree rotation is done later
    // in refresh, not here).
    {
        const std::vector<uint8_t> logical = makePattern(kLandBytes, 1);
        const std::vector<uint8_t> source_copy = logical;
        std::vector<uint8_t> display(kLandBytes + 2 * kGuard, kGuardByte);
        blitLogicalToDisplay(logical.data(), Layout::Landscape, display.data() + kGuard);
        CHECK(frameEqual(logical.data(), display.data() + kGuard, kLandBytes));
        CHECK_EQ(display[kGuard - 1], kGuardByte);
        CHECK_EQ(display[kGuard + kLandBytes], kGuardByte);
        CHECK(frameEqual(logical.data(), source_copy.data(), kLandBytes));
    }

    // Landscape180: every pixel goes to (799-x, 479-y).
    {
        const std::vector<uint8_t> logical = makePattern(kLandBytes, 2);
        std::vector<uint8_t> display(kLandBytes + 2 * kGuard, kGuardByte);
        blitLogicalToDisplay(logical.data(), Layout::Landscape180,
                             display.data() + kGuard);
        const uint8_t *out = display.data() + kGuard;
        int mismatches = 0;
        for (int y = 0; y < kLandH; ++y) {
            for (int x = 0; x < kLandW; ++x) {
                if (pixelAtRaw(out, kLandW, 799 - x, 479 - y) !=
                    pixelAtRaw(logical.data(), kLandW, x, y)) {
                    ++mismatches;
                }
            }
        }
        CHECK_EQ(mismatches, 0);
        CHECK_EQ(display[kGuard - 1], kGuardByte);
        CHECK_EQ(display[kGuard + kLandBytes], kGuardByte);
    }

    // PortraitCW: logical (x,y) -> panel (799-y, x), 480x800 stride 120.
    {
        const std::vector<uint8_t> logical = makePattern(kLandBytes, 3);
        std::vector<uint8_t> display(kLandBytes + 2 * kGuard, kGuardByte);
        blitLogicalToDisplay(logical.data(), Layout::PortraitCW, display.data() + kGuard);
        const uint8_t *out = display.data() + kGuard;
        int mismatches = 0;
        for (int y = 0; y < kPortH; ++y) {
            for (int x = 0; x < kPortW; ++x) {
                if (pixelAtRaw(out, kLandW, kPortH - 1 - y, x) !=
                    pixelAtRaw(logical.data(), kPortW, x, y)) {
                    ++mismatches;
                }
            }
        }
        CHECK_EQ(mismatches, 0);
        CHECK_EQ(display[kGuard - 1], kGuardByte);
        CHECK_EQ(display[kGuard + kLandBytes], kGuardByte);
    }

    // PortraitCCW: logical (x,y) -> panel (y, 479-x).
    {
        const std::vector<uint8_t> logical = makePattern(kLandBytes, 4);
        std::vector<uint8_t> display(kLandBytes + 2 * kGuard, kGuardByte);
        blitLogicalToDisplay(logical.data(), Layout::PortraitCCW,
                             display.data() + kGuard);
        const uint8_t *out = display.data() + kGuard;
        int mismatches = 0;
        for (int y = 0; y < kPortH; ++y) {
            for (int x = 0; x < kPortW; ++x) {
                if (pixelAtRaw(out, kLandW, y, kPortW - 1 - x) !=
                    pixelAtRaw(logical.data(), kPortW, x, y)) {
                    ++mismatches;
                }
            }
        }
        CHECK_EQ(mismatches, 0);
        CHECK_EQ(display[kGuard - 1], kGuardByte);
        CHECK_EQ(display[kGuard + kLandBytes], kGuardByte);
    }

    // Known MSB-first byte packing: source byte 0x1B = pixels 0,1,2,3 at
    // (0..3,0). A 180-degree rotate reverses both axes, so the destination
    // byte at row 479 / column 799..796 becomes 0xE4 (pixel order 3,2,1,0).
    {
        std::vector<uint8_t> logical(kLandBytes, 0U);
        logical[0] = 0x1BU;
        std::vector<uint8_t> display(kLandBytes, 0U);
        blitLogicalToDisplay(logical.data(), Layout::Landscape180, display.data());
        CHECK_EQ(display[479 * 200 + 199], 0xE4U);
        CHECK_EQ(pixelAtRaw(logical.data(), kLandW, 0, 0), 0U);
        CHECK_EQ(pixelAtRaw(logical.data(), kLandW, 1, 0), 1U);
        CHECK_EQ(pixelAtRaw(logical.data(), kLandW, 2, 0), 2U);
        CHECK_EQ(pixelAtRaw(logical.data(), kLandW, 3, 0), 3U);
        CHECK_EQ(pixelAtRaw(display.data(), kLandW, 799, 479), 0U);
        CHECK_EQ(pixelAtRaw(display.data(), kLandW, 798, 479), 1U);
        CHECK_EQ(pixelAtRaw(display.data(), kLandW, 797, 479), 2U);
        CHECK_EQ(pixelAtRaw(display.data(), kLandW, 796, 479), 3U);
    }
    // PortraitCW with the same source byte: a source row becomes a panel
    // column: (x,0) -> (799, x). Rows 0..3 at byte column 199 therefore hold
    // values 0,1,2,3 in their lowest two bits.
    {
        std::vector<uint8_t> logical(kLandBytes, 0U);
        logical[0] = 0x1BU;
        std::vector<uint8_t> display(kLandBytes, 0U);
        blitLogicalToDisplay(logical.data(), Layout::PortraitCW, display.data());
        CHECK_EQ(display[0 * 200 + 199], 0x00U);
        CHECK_EQ(display[1 * 200 + 199], 0x01U);
        CHECK_EQ(display[2 * 200 + 199], 0x02U);
        CHECK_EQ(display[3 * 200 + 199], 0x03U);
        CHECK_EQ(pixelAtRaw(display.data(), kLandW, 799, 0), 0U);
        CHECK_EQ(pixelAtRaw(display.data(), kLandW, 799, 1), 1U);
        CHECK_EQ(pixelAtRaw(display.data(), kLandW, 799, 2), 2U);
        CHECK_EQ(pixelAtRaw(display.data(), kLandW, 799, 3), 3U);
    }
    // PortraitCCW with the same source byte: x=0..3 -> panel (0,479),(0,478),
    // (0,477),(0,476); the MSB two bits of rows 476..479 hold 3,2,1,0.
    {
        std::vector<uint8_t> logical(kLandBytes, 0U);
        logical[0] = 0x1BU;
        std::vector<uint8_t> display(kLandBytes, 0U);
        blitLogicalToDisplay(logical.data(), Layout::PortraitCCW, display.data());
        CHECK_EQ(display[476 * 200 + 0], 0xC0U);
        CHECK_EQ(display[477 * 200 + 0], 0x80U);
        CHECK_EQ(display[478 * 200 + 0], 0x40U);
        CHECK_EQ(display[479 * 200 + 0], 0x00U);
        CHECK_EQ(pixelAtRaw(display.data(), kLandW, 0, 479), 0U);
        CHECK_EQ(pixelAtRaw(display.data(), kLandW, 0, 478), 1U);
        CHECK_EQ(pixelAtRaw(display.data(), kLandW, 0, 477), 2U);
        CHECK_EQ(pixelAtRaw(display.data(), kLandW, 0, 476), 3U);
    }

    // panelToLogical + blitLogicalToDisplay are consistent: reading the panel
    // pixel (px,py) through panelToLogical yields the logical source pixel.
    for (Layout layout : kLayouts) {
        const int width = logicalWidth(layout);
        const std::vector<uint8_t> logical = makePattern(kLandBytes, 10 + static_cast<int>(layout));
        std::vector<uint8_t> display(kLandBytes, 0U);
        blitLogicalToDisplay(logical.data(), layout, display.data());

        int mismatches = 0;
        for (int py = 0; py < kLandH; ++py) {
            for (int px = 0; px < kLandW; ++px) {
                int lx = 0;
                int ly = 0;
                CHECK(panelToLogical(layout, px, py, lx, ly));
                if (pixelAtRaw(display.data(), kLandW, px, py) !=
                    pixelAtRaw(logical.data(), width, lx, ly)) {
                    ++mismatches;
                }
            }
        }
        CHECK_EQ(mismatches, 0);
    }

    // Null buffers are a safe no-op (the renderer validates before calling).
    blitLogicalToDisplay(nullptr, Layout::Landscape180, nullptr);
    std::vector<uint8_t> scratch(kLandBytes, 0x5AU);
    blitLogicalToDisplay(nullptr, Layout::PortraitCW, scratch.data());
    CHECK_EQ(scratch[0], 0x5AU);
    blitLogicalToDisplay(scratch.data(), Layout::PortraitCCW, nullptr);
    CHECK_EQ(scratch[0], 0x5AU);
}

}  // namespace

int main()
{
    testRectContains();
    testTargetedBoundaries();
    testWifiButtonsAndActions();
    testOrientationAndSwipe();
    testSettingsWindow();
    testPanelToLogical();
    testBlitLogicalToDisplay();
    testExhaustiveHitTesting();
    return finishTest("test_ui_geometry");
}
