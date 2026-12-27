#pragma once

#include <cstdint>

#include "app_types.h"

// Pure UI geometry shared by hit-testing (App) and dynamic-page rendering
// (UiRenderer): a single source of truth for button rectangles, row hit boxes,
// panel/logical coordinate mapping and 2bpp rotation.

struct Rect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;

    bool contains(int px, int py) const
    {
        return px >= x && px < x + w && py >= y && py < y + h;
    }
};

enum class HitKind {
    None,
    MenuItem,
    SettingsRow,
    PowerMenuChoice,
    PowerOffChoice,
    WifiButton,
    AboutDeck,
};

struct Hit {
    HitKind kind = HitKind::None;
    int index = -1;
};

enum class WifiButtonAction { None, StartSetup, Reconnect, Forget };

// Dynamic WIFI buttons are rendered and hit-tested through the same Rect.
Rect wifiButtonRect(Layout layout, int slot);
WifiButtonAction wifiButtonAction(WifiPhase phase, int slot);
const char *wifiButtonLabel(WifiPhase phase, int slot);

// Hit-tests logical (800x480 or 480x800) coordinates for the current screen.
// Content pages and transient pages return HitKind::None (taps ignored);
// ABOUT's THE DECK block is the one tappable area on a content page.
Hit hitTest(Screen screen, Layout layout, WifiPhase phase, int logical_x, int logical_y);

// SETTINGS shows four tall rows in landscape and six in portrait. Rows above
// the visible window scroll a window that follows the selection
// (bottom-anchored): start = clamp(selected - (visible - 1), 0, row_count -
// visible). The hit test returns the visible slot; App maps
// slot + settingsWindowStart() back to the item index.
constexpr int kSettingsVisibleRowsLandscape = 4;
constexpr int kSettingsVisibleRowsPortrait = 6;
int settingsVisibleRows(Layout layout);
int settingsWindowStart(Layout layout, int selected, int row_count);

// Panel/touch coordinates are always the 800x480 landscape panel axis; map
// them back to the logical canvas of the active layout.
bool panelToLogical(Layout layout, int panel_x, int panel_y, int &logical_x, int &logical_y);

Layout layoutFromOrientation(Orientation orientation, Layout current);

// Panel-left swipe means "next" in Landscape and PortraitCCW, "previous" in
// Landscape180 and PortraitCW.
bool swipeLeftIsNext(Layout layout);

// Rotates/copies the 96,000-byte logical 2bpp frame into the 800x480 panel
// framebuffer (stride 200), matching Canvas pixel packing (MSB first).
void blitLogicalToDisplay(const uint8_t *logical, Layout layout, uint8_t *display);
