#include "ui_geometry.h"

#include <cstring>

#include "app_types.h"

// Single source of truth for all tap targets and for the 2bpp layout
// transforms shared by the renderer and hit-testing.
//
// Row hit boxes are derived from the pre-rendered frames (tools/art/
// render_ui.py and render_lightday.py):
//   MENU      landscape visual rows y=180..244 / 244..308 (h=64, step 64, no gap)
//             portrait  visual rows y=210..274 / 274..338 (h=64, step 64, no gap)
//   SETTINGS  landscape visual rows 148..212 / 212..276 / 276..340 / 340..404
//                                  (double-line, 4 visible slots; h=64, step 64)
//             portrait  visual rows 166..230 / 230..294 / 294..358 / 358..422 /
//                                  422..486 / 486..550
//   POWER     landscape visual rows 196..260 / 268..332 / 340..404
//             portrait  visual rows 210..296 / 304..390 / 398..484
//   POWER OFF? landscape visual rows 286..346 / 358..418
//             portrait  visual rows 330..408 / 432..510
// Inter-row gaps are split halfway so the whole strip is forgiving to taps:
// the box starts slightly above the visual row and ends at the midpoint of the
// gap to the next row. Outer edges are padded by the same small amount as the
// old hit boxes intended (4 px above the first visual row).
//
// Each row below is a half-open rectangle [x, x+w) x [y, y+h).

namespace {

constexpr int kPanelWidth = 800;
constexpr int kPanelHeight = 480;
constexpr int kFrameStride = 200;  // 800 px / 4 px per byte
constexpr int kMaxRows = kSettingsVisibleRowsPortrait;
constexpr int kWifiButtons = 3;

struct HitStrip {
    Rect rows[kMaxRows];
    int count;
};

// MENU (64 px bars, step 64, rows touch at y=244 / 274; 4 px outer padding):
//       landscape x=24..776, rows 176..244 / 244..312;
//       portrait  x=20..460, rows 206..274 / 274..342.
constexpr HitStrip kMenuLandscape{
    {{24, 176, 752, 68}, {24, 244, 752, 68}}, 2};
constexpr HitStrip kMenuPortrait{
    {{20, 206, 440, 68}, {20, 274, 440, 68}}, 2};

// SETTINGS (double-line rows, 64 px bars, step 64, rows touch; current items
// WIFI / TIME / DEVICE / SOUND / ABOUT): landscape x=24..776, 4 visible rows
// 144..212 / 212..276 / 276..340 / 340..408; portrait x=20..460, 6 visible rows
// 162..230 / 230..294 / 294..358 / 358..422 / 422..486 / 486..554. Portrait's
// last slot is reserved for the 6th item; App ignores empty slots.
constexpr HitStrip kSettingsLandscape{
    {{24, 144, 752, 68},
     {24, 212, 752, 64},
     {24, 276, 752, 64},
     {24, 340, 752, 68}},
    4};
constexpr HitStrip kSettingsPortrait{
    {{20, 162, 440, 68},
     {20, 230, 440, 64},
     {20, 294, 440, 64},
     {20, 358, 440, 64},
     {20, 422, 440, 64},
     {20, 486, 440, 68}},
    6};

// POWER menu (SLEEP / POWER OFF / CANCEL): landscape x=24..776,
// rows 192..264 / 264..336 / 336..408; portrait x=20..460,
// rows 206..300 / 300..394 / 394..488.
constexpr HitStrip kPowerMenuLandscape{
    {{24, 192, 752, 72}, {24, 264, 752, 72}, {24, 336, 752, 72}}, 3};
constexpr HitStrip kPowerMenuPortrait{
    {{20, 206, 440, 94}, {20, 300, 440, 94}, {20, 394, 440, 94}}, 3};

// POWER OFF? (0 = POWER OFF top row, 1 = CANCEL bottom row): landscape
// x=24..776, rows 282..352 / 352..422; portrait x=20..460,
// rows 326..420 / 420..514.
constexpr HitStrip kPowerOffLandscape{
    {{24, 282, 752, 70}, {24, 352, 752, 70}}, 2};
constexpr HitStrip kPowerOffPortrait{
    {{20, 326, 440, 94}, {20, 420, 440, 94}}, 2};

// Dynamic WIFI buttons: landscape x=56..440 (w=384), y=236/300/364 (h=44);
// portrait x=40..440 (w=400), y=420/490/560 (h=50). Both the renderer and
// hitTest consume these exact rectangles.
constexpr Rect kWifiButtonsLandscape[kWifiButtons] = {
    {56, 236, 384, 44},
    {56, 300, 384, 44},
    {56, 364, 384, 44},
};
constexpr Rect kWifiButtonsPortrait[kWifiButtons] = {
    {40, 420, 400, 50},
    {40, 490, 400, 50},
    {40, 560, 400, 50},
};

// ABOUT's THE DECK block (column between the two dividers in render_ui.py):
// landscape x=38..764, y=258..370; portrait x=30..450, y=346..510. This is
// the hidden entry into the A LIGHT-DAY OF FACTS book; the rest of ABOUT
// stays inert.
constexpr Rect kAboutDeckLandscape{38, 258, 726, 112};
constexpr Rect kAboutDeckPortrait{30, 346, 420, 164};

const HitStrip &stripFor(const HitStrip &landscape, const HitStrip &portrait, Layout layout)
{
    return isPortrait(layout) ? portrait : landscape;
}

Hit hitStrip(const HitStrip &strip, int x, int y, HitKind kind)
{
    for (int i = 0; i < strip.count; ++i) {
        if (strip.rows[i].contains(x, y)) {
            return Hit{kind, i};
        }
    }
    return Hit{};
}

inline uint8_t getPixel(const uint8_t *frame, int stride, int x, int y)
{
    const uint8_t byte = frame[static_cast<size_t>(y) * static_cast<size_t>(stride) +
                               static_cast<size_t>(x >> 2)];
    return static_cast<uint8_t>((byte >> ((3 - (x & 3)) * 2)) & 0x03U);
}

inline void setPixel(uint8_t *frame, int stride, int x, int y, uint8_t value)
{
    uint8_t *ptr = frame + static_cast<size_t>(y) * static_cast<size_t>(stride) +
                   static_cast<size_t>(x >> 2);
    const uint8_t shift = static_cast<uint8_t>((3 - (x & 3)) * 2);
    *ptr = static_cast<uint8_t>((*ptr & ~(0x03U << shift)) | ((value & 0x03U) << shift));
}

// Logical -> panel transforms. The panel axis is always 800x480; the physical
// 180-degree panel rotation happens later in sticky_display_refresh(), so this
// only undoes the layout rotation baked into the logical frame.
void blitLandscape180(const uint8_t *logical, uint8_t *display)
{
    for (int y = 0; y < kPanelHeight; ++y) {
        for (int x = 0; x < kPanelWidth; ++x) {
            const uint8_t value = getPixel(logical, kFrameStride, x, y);
            setPixel(display, kFrameStride, kPanelWidth - 1 - x, kPanelHeight - 1 - y, value);
        }
    }
}

void blitPortraitCw(const uint8_t *logical, uint8_t *display)
{
    // 480x800 portrait logical frame (stride 120) pre-rotated clockwise:
    // logical (x, y) -> panel (799 - y, x).
    constexpr int kPortraitWidth = 480;
    constexpr int kPortraitHeight = 800;
    constexpr int kPortraitStride = 120;
    for (int y = 0; y < kPortraitHeight; ++y) {
        for (int x = 0; x < kPortraitWidth; ++x) {
            const uint8_t value = getPixel(logical, kPortraitStride, x, y);
            setPixel(display, kFrameStride, kPortraitHeight - 1 - y, x, value);
        }
    }
}

void blitPortraitCcw(const uint8_t *logical, uint8_t *display)
{
    // 480x800 portrait logical frame (stride 120) pre-rotated counter-clockwise:
    // logical (x, y) -> panel (y, 479 - x).
    constexpr int kPortraitWidth = 480;
    constexpr int kPortraitHeight = 800;
    constexpr int kPortraitStride = 120;
    for (int y = 0; y < kPortraitHeight; ++y) {
        for (int x = 0; x < kPortraitWidth; ++x) {
            const uint8_t value = getPixel(logical, kPortraitStride, x, y);
            setPixel(display, kFrameStride, y, kPortraitWidth - 1 - x, value);
        }
    }
}

}  // namespace

Rect wifiButtonRect(Layout layout, int slot)
{
    if (slot < 0 || slot >= kWifiButtons) {
        return Rect{};
    }
    if (isPortrait(layout)) {
        return kWifiButtonsPortrait[slot];
    }
    if (layout == Layout::Landscape || layout == Layout::Landscape180) {
        return kWifiButtonsLandscape[slot];
    }
    return Rect{};
}

WifiButtonAction wifiButtonAction(WifiPhase phase, int slot)
{
    if (slot < 0 || slot >= kWifiButtons) {
        return WifiButtonAction::None;
    }
    switch (phase) {
    case WifiPhase::NotConfigured:
        return slot == 0 ? WifiButtonAction::StartSetup : WifiButtonAction::None;
    case WifiPhase::Connected:
        if (slot == 0) return WifiButtonAction::Reconnect;
        if (slot == 1) return WifiButtonAction::Forget;
        return WifiButtonAction::None;
    case WifiPhase::Offline:
        if (slot == 0) return WifiButtonAction::Reconnect;
        if (slot == 1) return WifiButtonAction::StartSetup;
        if (slot == 2) return WifiButtonAction::Forget;
        return WifiButtonAction::None;
    case WifiPhase::Connecting:
    case WifiPhase::BleSetup:
    case WifiPhase::BleConnecting:
    case WifiPhase::BleFailed:
        // Auto-connect in progress or the BLE pairing page is up: AI cancels
        // or backs out, so no in-page buttons are active.
        return WifiButtonAction::None;
    }
    return WifiButtonAction::None;
}

const char *wifiButtonLabel(WifiPhase phase, int slot)
{
    switch (wifiButtonAction(phase, slot)) {
    case WifiButtonAction::StartSetup: return "SET UP WIFI";
    case WifiButtonAction::Reconnect: return "RECONNECT";
    case WifiButtonAction::Forget: return "FORGET WIFI";
    case WifiButtonAction::None: break;
    }
    return nullptr;
}

Hit hitTest(Screen screen, Layout layout, WifiPhase phase, int logical_x, int logical_y)
{
    if (layout != Layout::Landscape && layout != Layout::Landscape180 &&
        layout != Layout::PortraitCW && layout != Layout::PortraitCCW) {
        return Hit{};
    }
    switch (screen) {
    case Screen::Menu:
        return hitStrip(stripFor(kMenuLandscape, kMenuPortrait, layout), logical_x,
                        logical_y, HitKind::MenuItem);
    case Screen::Settings:
        return hitStrip(stripFor(kSettingsLandscape, kSettingsPortrait, layout), logical_x,
                        logical_y, HitKind::SettingsRow);
    case Screen::PowerMenu:
        return hitStrip(stripFor(kPowerMenuLandscape, kPowerMenuPortrait, layout),
                        logical_x, logical_y, HitKind::PowerMenuChoice);
    case Screen::PowerOffConfirm:
        return hitStrip(stripFor(kPowerOffLandscape, kPowerOffPortrait, layout),
                        logical_x, logical_y, HitKind::PowerOffChoice);
    case Screen::Wifi: {
        for (int slot = 0; slot < kWifiButtons; ++slot) {
            if (wifiButtonAction(phase, slot) == WifiButtonAction::None) {
                continue;
            }
            if (wifiButtonRect(layout, slot).contains(logical_x, logical_y)) {
                return Hit{HitKind::WifiButton, slot};
            }
        }
        return Hit{};
    }
    case Screen::About: {
        const Rect &deck = isPortrait(layout) ? kAboutDeckPortrait : kAboutDeckLandscape;
        if (deck.contains(logical_x, logical_y)) {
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
        // Content and transient pages ignore taps.
        return Hit{};
    }
    return Hit{};
}

int settingsVisibleRows(Layout layout)
{
    return isPortrait(layout) ? kSettingsVisibleRowsPortrait
                              : kSettingsVisibleRowsLandscape;
}

int settingsWindowStart(Layout layout, int selected, int row_count)
{
    const int visible = settingsVisibleRows(layout);
    if (row_count <= visible) {
        return 0;
    }
    const int max_start = row_count - visible;
    const int start = selected - (visible - 1);
    if (start < 0) {
        return 0;
    }
    return start > max_start ? max_start : start;
}

bool panelToLogical(Layout layout, int panel_x, int panel_y, int &logical_x, int &logical_y)
{
    if (panel_x < 0 || panel_x >= kPanelWidth || panel_y < 0 || panel_y >= kPanelHeight) {
        return false;
    }
    switch (layout) {
    case Layout::Landscape:
        logical_x = panel_x;
        logical_y = panel_y;
        return true;
    case Layout::Landscape180:
        logical_x = kPanelWidth - 1 - panel_x;
        logical_y = kPanelHeight - 1 - panel_y;
        return true;
    case Layout::PortraitCCW:
        // Inverse of blitPortraitCcw: panel (x, y) = logical (y, 479 - x).
        logical_x = 479 - panel_y;
        logical_y = panel_x;
        return true;
    case Layout::PortraitCW:
        // Inverse of blitPortraitCw: panel (x, y) = logical (799 - y, x).
        logical_x = panel_y;
        logical_y = 799 - panel_x;
        return true;
    }
    return false;
}

Layout layoutFromOrientation(Orientation orientation, Layout current)
{
    // IMU axes: -X is normal landscape down, -Y is portrait ground.
    //   ArrowDown  -> landscape (canvas upright)
    //   ArrowUp    -> landscape rotated 180
    //   ArrowRight -> normal portrait (pre-rotate CCW into the panel canvas)
    //   ArrowLeft  -> opposite portrait (pre-rotate CW)
    // FaceUp / FaceDown / Unknown keep the current layout.
    switch (orientation) {
    case Orientation::ArrowDown: return Layout::Landscape;
    case Orientation::ArrowUp: return Layout::Landscape180;
    case Orientation::ArrowRight: return Layout::PortraitCCW;
    case Orientation::ArrowLeft: return Layout::PortraitCW;
    case Orientation::Unknown:
    case Orientation::FaceUp:
    case Orientation::FaceDown:
        return current;
    }
    return current;
}

bool swipeLeftIsNext(Layout layout)
{
    // Panel-left means next in Landscape and PortraitCCW; it means previous in
    // Landscape180 and PortraitCW. Buttons are already logical and bypass this.
    return layout == Layout::Landscape || layout == Layout::PortraitCCW;
}

void blitLogicalToDisplay(const uint8_t *logical, Layout layout, uint8_t *display)
{
    if (logical == nullptr || display == nullptr) {
        return;
    }
    switch (layout) {
    case Layout::Landscape:
        if (display != logical) {
            std::memcpy(display, logical, kLogicalBytes);
        }
        break;
    case Layout::Landscape180:
        blitLandscape180(logical, display);
        break;
    case Layout::PortraitCW:
        blitPortraitCw(logical, display);
        break;
    case Layout::PortraitCCW:
        blitPortraitCcw(logical, display);
        break;
    }
}
