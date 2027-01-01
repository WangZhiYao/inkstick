#pragma once

#include "app_types.h"
#include "ui_display.h"

// Deep rendering module: turns an AppView into a refreshed e-paper frame.
// It owns static asset composition, dynamic pages (MENU status strip, DEVICE,
// WIFI list + BLE pairing, read-only TIME info), 2bpp layout rotation and
// refresh selection. Callers only pass a view and get success/failure back.
class UiRenderer {
public:
    explicit UiRenderer(UiDisplay &display);

    bool render(const AppView &view);
    // Mode reported by the display for the most recent successful refresh, for
    // the "Page painted" diagnostic log (e.g. "gray4 full", "mono full").
    const char *lastRefreshMode() const;

private:
    UiDisplay &display_;

    bool renderMenu(const AppView &view, int logical_width, int logical_height, bool portrait);
    bool renderLightDay(const AppView &view, int logical_width, int logical_height, bool portrait);
    bool renderSettings(const AppView &view, int logical_width, int logical_height, bool portrait);
    bool renderDashboard(const AppView &view, int logical_width, int logical_height,
                         bool portrait);
    bool renderTimeInfo(const AppView &view, int logical_width, int logical_height,
                        bool portrait);
    bool renderWifi(const AppView &view, int logical_width, int logical_height, bool portrait);
    bool renderDevice(const AppView &view, int logical_width, int logical_height, bool portrait);
    bool renderAbout(const AppView &view, int logical_width, int logical_height, bool portrait);
    bool renderPowerMenu(const AppView &view, int logical_width, int logical_height, bool portrait);
    bool renderPowerOffConfirm(const AppView &view, int logical_width, int logical_height, bool portrait);
    bool renderSleepPage(const AppView &view, int logical_width, int logical_height, bool portrait);
    bool renderPoweredOffPage(const AppView &view, int logical_width, int logical_height, bool portrait);
};
