#pragma once

#include "app_platform.h"
#include "clock.h"
#include "ui_geometry.h"
#include "wifi_setup.h"

// Deep application module: screen state machine, input routing, refresh
// scheduling/bookkeeping, sound feedback and power flows. Its interface is
// just boot/step/run; all hardware work goes through AppPlatform/WifiService/
// Clock seams.
class App {
public:
    App(AppPlatform &platform, WifiService &wifi, Clock &clock);

    // Production loop: boot() followed by step() forever.
    void run();

    // Boot actions (700 ms IMU settle, initial orientation, first frame).
    // Public so host tests can drive the loop deterministically.
    void boot();

    // One iteration: poll WiFi/clock, run periodic refresh checks, wait for an
    // event, handle it and complete it. Public for host tests.
    void step();

private:
    struct State {
        Screen screen = Screen::Menu;
        int menu_index = 0;
        int settings_index = 0;
        int poweroff_index = 1;
        int power_menu_index = 0;
        Screen power_return_screen = Screen::Menu;
        int deck_page = 0;
        Layout layout = Layout::Landscape;
    };

    AppPlatform &platform_;
    WifiService &wifi_;
    Clock &clock_;
    State state_;

    // Refresh bookkeeping is only committed after a successful refresh.
    bool display_stale_ = false;
    int64_t retry_at_us_ = 0;
    int menu_key_rendered_ = -1;
    bool menu_valid_rendered_ = false;
    int arrival_state_rendered_ = -1;  // -1 n/a, 0 locked, 1 unlocked
    bool arrival_bell_pending_ = false;  // one bell per successful arrival paint
    // Returning from POWER menu CANCEL repaints the arrival page silently even
    // if the clock unlocked while the menu was open; cleared after the paint.
    bool suppress_arrival_bell_once_ = false;
    int64_t device_render_us_ = 0;
    WifiInfo wifi_rendered_;
    // A failed IMU read must not leave the layout stuck until the next physical
    // rotation: retry shortly in step().
    bool orientation_refresh_pending_ = false;
    int64_t orientation_retry_at_us_ = 0;
    int dashboard_key_rendered_ = -1;
    bool dashboard_valid_rendered_ = false;
    bool dashboard_sntp_rendered_ = false;
    int dashboard_offset_rendered_ = 0;
    int dashboard_refresh_rendered_ = 0;
    int64_t time_setup_saved_at_us_ = 0;
    std::string time_setup_error_;

    AppView makeView() const;
    bool renderCurrent();
    void syncLayoutFromImu();
    void navigate(int delta);
    void enterSelected();
    void enterSettingsRow(int row);
    SetupPortalRequest makeSetupPortalRequest(bool default_time_tab);
    void openTimeSetup();
    void stopTimeSetup();
    void handleTimeSetupState(int64_t now);
    void toggleSound();
    void executePowerMenuChoice();
    void executePowerOffChoice();
    void openPowerMenu();
    void enterDeepSleep();
    void performPowerOff();

    void handleEvent(InputEvent event, const TapPoint &tap);
    void handleTap(const TapPoint &tap);
    void handleOrientationChanged();
    void handleEnterDeepSleep();
    void handleRefreshPage();
    void handleNavigate(int delta, bool from_swipe);
};
