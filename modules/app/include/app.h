#pragma once

#include "app_platform.h"
#include "clock.h"
#include "lan_service.h"
#include "ui_geometry.h"
#include "wifi_setup.h"

// Deep application module: screen state machine, input routing, refresh
// scheduling/bookkeeping, sound feedback and power flows. Its interface is
// just boot/step/run; all hardware work goes through AppPlatform/WifiService/
// Clock seams.
class App {
public:
    App(AppPlatform &platform, WifiService &wifi, Clock &clock, LanService &lan);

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
    LanService &lan_;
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
    TimeConfig time_info_rendered_;
    bool time_info_rendered_valid_ = false;

    AppView makeView() const;
    bool renderCurrent();
    void syncLayoutFromImu();
    void navigate(int delta);
    void enterSelected();
    void enterSettingsRow(int row);
    // Samples the charger/USB state once (light sensor read) for a new BLE
    // pairing session: on USB the session has no timeout, on battery it does.
    bool externalPowerPresent();
    // Main-task LAN pump: samples the status inputs and applies a pending time
    // config through Clock::setConfig before releasing the HTTP response.
    void pollLan();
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
