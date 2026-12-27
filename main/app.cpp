#include "app.h"

#include <utility>

#include "esp_log.h"

namespace {

constexpr char kTag[] = "ink.app";

constexpr uint32_t kDisplayIdleWaitMs = 1000;
constexpr uint32_t kImuSettleMs = 700;
constexpr int64_t kDeviceRefreshIntervalUs = 60LL * 1000 * 1000;
constexpr int64_t kRetryIntervalUs = 1000LL * 1000;
constexpr int64_t kOrientationRetryIntervalUs = 200LL * 1000;
constexpr int64_t kTimeSetupSaveGraceUs = 5LL * 1000 * 1000;

constexpr int kMenuItems = 2;
constexpr int kSettingsRows = 5;
constexpr int kPowerOffChoices = 2;  // 0 = POWER OFF, 1 = CANCEL (default)
constexpr int kPowerMenuItems = 3;   // 0 = SLEEP, 1 = POWER OFF, 2 = CANCEL
constexpr int kDeckCards = 25;
constexpr int kSoundRow = 3;
constexpr int kTimeSettingsRow = 1;

int wrapIndex(int value, int count)
{
    value %= count;
    return value < 0 ? value + count : value;
}

bool screenHasNavigation(Screen screen)
{
    return screen == Screen::Menu || screen == Screen::Settings ||
           screen == Screen::PowerOffConfirm || screen == Screen::PowerMenu ||
           screen == Screen::LightDay;
}

}  // namespace

App::App(AppPlatform &platform, WifiService &wifi, Clock &clock)
    : platform_(platform), wifi_(wifi), clock_(clock)
{
}

void App::run()
{
    boot();
    while (true) {
        step();
    }
}

void App::boot()
{
    // Ignore input from the moment boot starts: anything tapped while the first
    // frame is being prepared must not replay on the freshly painted MENU.
    platform_.setInputBusy(true);

    // The IMU driver debounces five stable samples (~600 ms) before publishing
    // an orientation. Wait for that before the first frame.
    platform_.delayMs(kImuSettleMs);

    Orientation orientation = Orientation::Unknown;
    if (platform_.readOrientation(orientation)) {
        orientation_refresh_pending_ = false;
        state_.layout = layoutFromOrientation(orientation, Layout::Landscape);
        ESP_LOGI(kTag, "Boot orientation: %s -> %s", orientationName(orientation),
                 layoutName(state_.layout));
    } else {
        ESP_LOGW(kTag, "IMU not ready; booting in landscape");
        state_.layout = Layout::Landscape;
        orientation_refresh_pending_ = true;
        orientation_retry_at_us_ = platform_.nowUs() + kOrientationRetryIntervalUs;
    }

    state_.screen = Screen::Dashboard;
    dashboard_key_rendered_ = -1;
    state_.menu_index = 0;
    ESP_LOGI(kTag, "Open %s (%s)", screenName(state_.screen), layoutName(state_.layout));

    // Consume any WiFi events queued during init and start SNTP if already
    // connected, so the first frame already shows the current state.
    wifi_.poll();
    clock_.service(wifi_.info().phase == WifiPhase::Connected);
    (void)renderCurrent();
}

bool App::renderCurrent()
{
    const AppView view = makeView();
    const bool arrival_page = state_.screen == Screen::LightDay &&
                              state_.deck_page == kDeckCards - 1;
    // Any paint of the arrival page that would show the unlocked page after a
    // locked/unknown paint requests one bell (covers orientation changes, stale
    // retries and the 23:00 transition), unless this is the silent POWER-menu
    // CANCEL return. Navigate-to-arrival additionally requests a bell for
    // revisits where the page was already rendered unlocked.
    if (arrival_page) {
        if (suppress_arrival_bell_once_) {
            arrival_bell_pending_ = false;
        } else if (view.clock.arrival_unlocked && arrival_state_rendered_ != 1) {
            arrival_bell_pending_ = true;
        }
    } else {
        arrival_bell_pending_ = false;
    }

    // Automatic/event-driven paints both hold the input guard: taps posted
    // while the panel refreshes are dropped, and taps queued just before an
    // automatic refresh cannot hit the newly painted screen.
    platform_.setInputBusy(true);
    const bool painted = platform_.present(view);
    platform_.setInputBusy(false);
    if (!painted) {
        ESP_LOGE(kTag, "Page refresh failed for %s (%s)", screenName(view.screen),
                 layoutName(view.layout));
        display_stale_ = true;
        retry_at_us_ = platform_.nowUs() + kRetryIntervalUs;
        return false;
    }

    display_stale_ = false;
    switch (state_.screen) {
    case Screen::Menu:
        menu_key_rendered_ = view.clock.menu_refresh_key;
        menu_valid_rendered_ = view.clock.valid;
        wifi_rendered_ = view.wifi;
        break;
    case Screen::Wifi:
        wifi_rendered_ = view.wifi;
        break;
    case Screen::LightDay:
        if (arrival_page) {
            arrival_state_rendered_ = view.clock.arrival_unlocked ? 1 : 0;
            if (suppress_arrival_bell_once_) {
                suppress_arrival_bell_once_ = false;
                arrival_bell_pending_ = false;
            } else if (arrival_bell_pending_) {
                // Ring only for a paint that actually shows the unlocked page.
                if (arrival_state_rendered_ == 1) {
                    platform_.playSound(SoundCue::System);
                }
                arrival_bell_pending_ = false;
            }
        }
        break;
    case Screen::Device:
        device_render_us_ = platform_.nowUs();
        break;
    case Screen::Dashboard:
        dashboard_key_rendered_ = view.dashboard_refresh_key;
        dashboard_valid_rendered_ = view.clock.valid;
        dashboard_sntp_rendered_ = view.clock.sntp_synced;
        dashboard_offset_rendered_ = view.time.utc_offset_minutes;
        dashboard_refresh_rendered_ = view.time.refresh_minutes;
        break;
    default:
        break;
    }
    return true;
}

AppView App::makeView() const
{
    AppView view;
    view.screen = state_.screen;
    view.layout = state_.layout;
    view.menu_index = state_.menu_index;
    view.settings_index = state_.settings_index;
    view.poweroff_index = state_.poweroff_index;
    view.power_menu_index = state_.power_menu_index;
    view.deck_page = state_.deck_page;
    view.sound_enabled = platform_.soundEnabled();
    view.wifi = wifi_.info();
    view.clock = clock_.snapshot();
    view.time = clock_.config();
    view.dashboard_refresh_key = wall_clock::dashboardRefreshKey(
        view.clock.local, view.clock.valid, view.time.refresh_minutes, platform_.nowUs());

    if (state_.screen == Screen::Menu) {
        view.sensors = platform_.readSensors(false);
    } else if (state_.screen == Screen::Device || state_.screen == Screen::Dashboard) {
        view.sensors = platform_.readSensors(true);
    }

    if (state_.screen == Screen::TimeSetup) {
        const SetupPortalInfo portal = wifi_.setupPortalInfo();
        const WifiInfo wifi = wifi_.info();
        view.time_setup.active = portal.active;
        view.time_setup.saved = portal.saved;
        view.time_setup.timed_out = portal.timed_out;
        view.time_setup.ap_ssid = wifi.ap_ssid;
        view.time_setup.error =
            !time_setup_error_.empty() ? time_setup_error_ : portal.error;
    }

    view.arrival_locked = state_.screen == Screen::LightDay &&
                          state_.deck_page == kDeckCards - 1 &&
                          !view.clock.arrival_unlocked;
    return view;
}

void App::step()
{
    wifi_.poll();
    clock_.service(wifi_.info().phase == WifiPhase::Connected);

    const int64_t now = platform_.nowUs();
    handleTimeSetupState(now);
    if (orientation_refresh_pending_ && now >= orientation_retry_at_us_) {
        Orientation orientation = Orientation::Unknown;
        if (platform_.readOrientation(orientation)) {
            orientation_refresh_pending_ = false;
            const Layout next = layoutFromOrientation(orientation, state_.layout);
            if (next != state_.layout) {
                ESP_LOGI(kTag, "Orientation: %s -> %s", orientationName(orientation),
                         layoutName(next));
                state_.layout = next;
                if (!display_stale_) {
                    (void)renderCurrent();
                }
                // If a paint is already stale, its retry picks up the new layout.
            }
        } else {
            orientation_retry_at_us_ = now + kOrientationRetryIntervalUs;
        }
    }
    if (display_stale_) {
        if (now >= retry_at_us_) {
            (void)renderCurrent();
        }
    } else if (state_.screen == Screen::Menu) {
        const ClockSnapshot clock = clock_.snapshot();
        if (clock.valid != menu_valid_rendered_ ||
            clock.menu_refresh_key != menu_key_rendered_ ||
            wifi_.info() != wifi_rendered_) {
            (void)renderCurrent();
        }
    } else if (state_.screen == Screen::Device) {
        if (now - device_render_us_ >= kDeviceRefreshIntervalUs) {
            (void)renderCurrent();
        }
    } else if (state_.screen == Screen::Dashboard) {
        const ClockSnapshot clock = clock_.snapshot();
        const TimeConfig config = clock_.config();
        const int key = wall_clock::dashboardRefreshKey(
            clock.local, clock.valid, config.refresh_minutes, now);
        if (key != dashboard_key_rendered_ || clock.valid != dashboard_valid_rendered_ ||
            clock.sntp_synced != dashboard_sntp_rendered_ ||
            config.utc_offset_minutes != dashboard_offset_rendered_ ||
            config.refresh_minutes != dashboard_refresh_rendered_) {
            (void)renderCurrent();
        }
    } else if (state_.screen == Screen::LightDay &&
               state_.deck_page == kDeckCards - 1) {
        const ClockSnapshot clock = clock_.snapshot();
        const int unlocked = clock.arrival_unlocked ? 1 : 0;
        if (unlocked != arrival_state_rendered_) {
            (void)renderCurrent();
        }
    } else if (state_.screen == Screen::Wifi) {
        if (wifi_.info() != wifi_rendered_) {
            (void)renderCurrent();
        }
    }

    InputEvent event = InputEvent::ClockMinuteTick;
    TapPoint tap;
    if (!platform_.waitEvent(event, tap, kDisplayIdleWaitMs)) {
        platform_.displayStandby();
        return;
    }
    handleEvent(event, tap);
    platform_.completeEvent(event);
}

void App::handleEvent(InputEvent event, const TapPoint &tap)
{
    // While the panel still shows an older screen (a paint failed and the 1 s
    // retry has not succeeded yet), taps/refresh/navigation must not be matched
    // against the intended new screen: that could bypass POWER OFF? or trigger
    // FORGET/SLEEP on a page the user never saw. Orientation and the power key
    // remain live; they repaint or open the POWER menu explicitly.
    if (display_stale_ && event != InputEvent::OrientationChanged &&
        event != InputEvent::EnterDeepSleep) {
        ESP_LOGI(kTag, "Input dropped while page refresh is pending");
        return;
    }

    switch (event) {
    case InputEvent::PreviousPage:
        handleNavigate(-1, false);
        break;
    case InputEvent::NextPage:
        handleNavigate(1, false);
        break;
    case InputEvent::SwipeLeft:
    case InputEvent::SwipeRight: {
        if (state_.screen == Screen::Settings) {
            ESP_LOGI(kTag, "Swipe ignored in SETTINGS; use UP / DOWN");
            break;
        }
        const bool left = event == InputEvent::SwipeLeft;
        const bool left_next = swipeLeftIsNext(state_.layout);
        const int delta = (left == left_next) ? 1 : -1;
        ESP_LOGI(kTag, "Swipe %s -> %s (%s)", left ? "left" : "right",
                 delta > 0 ? "next" : "previous", layoutName(state_.layout));
        handleNavigate(delta, true);
        break;
    }
    case InputEvent::RefreshPage:
        handleRefreshPage();
        break;
    case InputEvent::Tap:
        handleTap(tap);
        break;
    case InputEvent::OrientationChanged:
        handleOrientationChanged();
        break;
    case InputEvent::EnterDeepSleep:
        handleEnterDeepSleep();
        break;
    case InputEvent::ClockMinuteTick:
        // MENU refresh is driven by the 5-minute bucket in step().
        break;
    }
}

void App::handleNavigate(int delta, bool from_swipe)
{
    if (!screenHasNavigation(state_.screen)) {
        return;
    }
    if (from_swipe) {
        platform_.playSound(SoundCue::Tap);
    } else {
        platform_.playSound(SoundCue::Key);
    }
    navigate(delta);
}

void App::navigate(int delta)
{
    switch (state_.screen) {
    case Screen::Menu:
        state_.menu_index = wrapIndex(state_.menu_index + delta, kMenuItems);
        ESP_LOGI(kTag, "Menu select %d", state_.menu_index);
        (void)renderCurrent();
        break;
    case Screen::Settings:
        state_.settings_index = wrapIndex(state_.settings_index + delta, kSettingsRows);
        ESP_LOGI(kTag, "Settings select %d", state_.settings_index);
        (void)renderCurrent();
        break;
    case Screen::PowerOffConfirm:
        state_.poweroff_index = wrapIndex(state_.poweroff_index + delta, kPowerOffChoices);
        ESP_LOGI(kTag, "Power off select %d", state_.poweroff_index);
        (void)renderCurrent();
        break;
    case Screen::PowerMenu:
        state_.power_menu_index = wrapIndex(state_.power_menu_index + delta, kPowerMenuItems);
        ESP_LOGI(kTag, "Power menu select %d", state_.power_menu_index);
        (void)renderCurrent();
        break;
    case Screen::LightDay: {
        state_.deck_page = wrapIndex(state_.deck_page + delta, kDeckCards);
        const bool arrival = state_.deck_page == kDeckCards - 1;
        arrival_bell_pending_ = arrival;
        const ClockSnapshot clock = clock_.snapshot();
        const bool unlocked = arrival && clock.arrival_unlocked;
        ESP_LOGI(kTag, "Deck -> HOUR %02d%s", state_.deck_page,
                 arrival ? (unlocked ? " (arrival)" : " (locked)") : "");
        (void)renderCurrent();
        break;
    }
    default:
        break;
    }
}

void App::enterSelected()
{
    if (state_.menu_index == 0) {
        state_.screen = Screen::Dashboard;
        dashboard_key_rendered_ = -1;
        ESP_LOGI(kTag, "Enter %s", screenName(state_.screen));
    } else {
        state_.screen = Screen::Settings;
        state_.settings_index = 0;
        ESP_LOGI(kTag, "Enter %s", screenName(state_.screen));
    }
}

void App::enterSettingsRow(int row)
{
    switch (row) {
    case 0:
        state_.screen = Screen::Wifi;
        ESP_LOGI(kTag, "Enter %s", screenName(state_.screen));
        break;
    case 1:
        openTimeSetup();
        break;
    case 2:
        state_.screen = Screen::Device;
        ESP_LOGI(kTag, "Enter %s", screenName(state_.screen));
        break;
    case 4:
        state_.screen = Screen::About;
        ESP_LOGI(kTag, "Enter %s", screenName(state_.screen));
        break;
    default:
        break;
    }
}

SetupPortalRequest App::makeSetupPortalRequest(bool default_time_tab)
{
    SetupPortalRequest request;
    request.default_time_tab = default_time_tab;
    request.time_current = clock_.config();
    request.time_apply = [this](const TimeConfig &config, std::string &error) {
        return clock_.setConfig(config, error);
    };
    return request;
}

void App::openTimeSetup()
{
    time_setup_error_.clear();
    time_setup_saved_at_us_ = 0;
    state_.screen = Screen::TimeSetup;
    state_.settings_index = kTimeSettingsRow;

    if (!wifi_.startSetup(makeSetupPortalRequest(true))) {
        time_setup_error_ = kWifiErrorSetup;
        ESP_LOGW(kTag, "TIME setup failed: %s", wifi_.info().error.c_str());
        return;
    }
    const WifiInfo info = wifi_.info();
    ESP_LOGI(kTag, "Open TIME setup (SSID %s, portal %s)", info.ap_ssid.c_str(),
             kWifiSetupUrl);
}

void App::stopTimeSetup()
{
    wifi_.cancelSetup();
    // TIME setup uses the same APSTA setup session as WiFi provisioning. After
    // it ends, resume the stored Wi-Fi connection (the old dedicated settings
    // AP did this in WifiCore::resumeAfterSettingsAp).
    if (wifi_.info().phase == WifiPhase::Offline) {
        (void)wifi_.reconnect();
    }
    time_setup_saved_at_us_ = 0;
    time_setup_error_.clear();
}

void App::handleTimeSetupState(int64_t now)
{
    const bool in_time_setup = state_.screen == Screen::TimeSetup;
    const bool in_power_flow =
        state_.screen == Screen::PowerMenu || state_.screen == Screen::PowerOffConfirm;
    const bool returning_to_time_setup =
        in_power_flow && state_.power_return_screen == Screen::TimeSetup;
    if (!in_time_setup && !returning_to_time_setup) {
        time_setup_saved_at_us_ = 0;
        return;
    }

    const SetupPortalInfo info = wifi_.setupPortalInfo();
    if (info.timed_out) {
        ESP_LOGW(kTag, "TIME setup timed out; returning to settings");
        stopTimeSetup();
        if (in_time_setup) {
            state_.screen = Screen::Settings;
            state_.settings_index = kTimeSettingsRow;
            (void)renderCurrent();
        } else {
            state_.power_return_screen = Screen::Settings;
        }
        return;
    }
    if (info.saved) {
        if (time_setup_saved_at_us_ == 0) {
            time_setup_saved_at_us_ = now;
        }
        if (now - time_setup_saved_at_us_ >= kTimeSetupSaveGraceUs) {
            stopTimeSetup();
            if (in_time_setup) {
                state_.screen = Screen::Dashboard;
                dashboard_key_rendered_ = -1;
                ESP_LOGI(kTag, "TIME settings saved; open %s", screenName(state_.screen));
                (void)renderCurrent();
            } else {
                state_.power_return_screen = Screen::Dashboard;
            }
        }
        return;
    }
    time_setup_saved_at_us_ = 0;

    // The unified portal can end from its WIFI tab (credentials saved) or
    // from the setup timeout. Those paths stop the portal without going
    // through App's TIME-save grace.
    if (!info.active && time_setup_error_.empty()) {
        const WifiInfo wifi = wifi_.info();
        if (in_time_setup) {
            if (wifi.phase == WifiPhase::Connecting || wifi.phase == WifiPhase::Connected) {
                stopTimeSetup();
                state_.screen = Screen::Wifi;
                ESP_LOGI(kTag, "WIFI setup finished; open %s", screenName(state_.screen));
                (void)renderCurrent();
            } else if (wifi.phase == WifiPhase::Offline ||
                       wifi.phase == WifiPhase::NotConfigured) {
                stopTimeSetup();
                state_.screen = Screen::Settings;
                state_.settings_index = kTimeSettingsRow;
                ESP_LOGW(kTag, "TIME setup ended; returning to settings");
                (void)renderCurrent();
            }
        } else {
            if (wifi.phase == WifiPhase::Connecting || wifi.phase == WifiPhase::Connected) {
                stopTimeSetup();
                state_.power_return_screen = Screen::Wifi;
            } else if (wifi.phase == WifiPhase::Offline ||
                       wifi.phase == WifiPhase::NotConfigured) {
                stopTimeSetup();
                state_.power_return_screen = Screen::Settings;
            }
        }
    }
}

void App::toggleSound()
{
    if (platform_.soundEnabled()) {
        platform_.playSound(SoundCue::Tap);
        (void)platform_.setSoundEnabled(false);
        ESP_LOGI(kTag, "Sound OFF");
    } else {
        (void)platform_.setSoundEnabled(true);
        platform_.playSound(SoundCue::Tap);
        ESP_LOGI(kTag, "Sound ON");
    }
}

void App::handleTap(const TapPoint &tap)
{
    int lx = 0;
    int ly = 0;
    if (!panelToLogical(state_.layout, tap.x, tap.y, lx, ly)) {
        return;
    }

    const WifiInfo wifi_info = wifi_.info();
    const Hit hit = hitTest(state_.screen, state_.layout, wifi_info.phase, lx, ly);

    switch (state_.screen) {
    case Screen::Menu:
        ESP_LOGI(kTag, "Tap panel(%u,%u) -> logical(%d,%d) -> menu item %d", tap.x, tap.y,
                 lx, ly, hit.index);
        break;
    case Screen::Settings: {
        const int row =
            settingsWindowStart(state_.layout, state_.settings_index, kSettingsRows) +
            hit.index;
        ESP_LOGI(kTag, "Tap panel(%u,%u) -> logical(%d,%d) -> settings row %d", tap.x,
                 tap.y, lx, ly, row);
        break;
    }
    case Screen::PowerOffConfirm:
        ESP_LOGI(kTag, "Tap panel(%u,%u) -> logical(%d,%d) -> poweroff choice %d", tap.x,
                 tap.y, lx, ly, hit.index);
        break;
    case Screen::PowerMenu:
        ESP_LOGI(kTag, "Tap panel(%u,%u) -> logical(%d,%d) -> power menu %d", tap.x, tap.y,
                 lx, ly, hit.index);
        break;
    case Screen::Wifi:
        ESP_LOGI(kTag, "Tap panel(%u,%u) -> logical(%d,%d) -> wifi button %d (%s)", tap.x,
                 tap.y, lx, ly, hit.index, wifi_phase_name(wifi_info.phase));
        break;
    case Screen::About:
        if (hit.kind == HitKind::AboutDeck) {
            ESP_LOGI(kTag, "Tap panel(%u,%u) -> logical(%d,%d) -> about deck", tap.x, tap.y,
                     lx, ly);
        } else {
            ESP_LOGI(kTag, "Tap panel(%u,%u) -> logical(%d,%d) in ABOUT (ignored)", tap.x,
                     tap.y, lx, ly);
        }
        break;
    default:
        ESP_LOGI(kTag, "Tap panel(%u,%u) -> logical(%d,%d) in %s (ignored)", tap.x, tap.y,
                 lx, ly, screenName(state_.screen));
        break;
    }

    if (hit.kind == HitKind::None || hit.index < 0) {
        return;
    }

    switch (hit.kind) {
    case HitKind::MenuItem:
        state_.menu_index = hit.index;
        platform_.playSound(SoundCue::Tap);
        enterSelected();
        (void)renderCurrent();
        break;
    case HitKind::SettingsRow: {
        const int row =
            settingsWindowStart(state_.layout, state_.settings_index, kSettingsRows) +
            hit.index;
        if (row < 0 || row >= kSettingsRows) {
            break;  // reserved/empty slot below the last row
        }
        state_.settings_index = row;
        if (row == kSoundRow) {
            toggleSound();
            (void)renderCurrent();
        } else {
            platform_.playSound(SoundCue::Tap);
            enterSettingsRow(row);
            (void)renderCurrent();
        }
        break;
    }
    case HitKind::PowerMenuChoice:
        state_.power_menu_index = hit.index;
        platform_.playSound(SoundCue::Tap);
        executePowerMenuChoice();
        break;
    case HitKind::PowerOffChoice:
        state_.poweroff_index = hit.index;
        platform_.playSound(SoundCue::Tap);
        executePowerOffChoice();
        break;
    case HitKind::WifiButton: {
        const WifiButtonAction action = wifiButtonAction(wifi_info.phase, hit.index);
        if (action == WifiButtonAction::None) {
            break;
        }
        platform_.playSound(SoundCue::Tap);
        if (action == WifiButtonAction::StartSetup) {
            if (!wifi_.startSetup(makeSetupPortalRequest(false))) {
                ESP_LOGW(kTag, "WIFI setup could not start: %s", wifi_.info().error.c_str());
            }
        } else if (action == WifiButtonAction::Reconnect) {
            if (!wifi_.reconnect()) {
                ESP_LOGW(kTag, "WIFI reconnect rejected: %s", wifi_.info().error.c_str());
            }
        } else if (action == WifiButtonAction::Forget) {
            if (!wifi_.forget()) {
                ESP_LOGW(kTag, "WIFI forget failed: %s", wifi_.info().error.c_str());
            }
        }
        (void)renderCurrent();
        break;
    }
    case HitKind::AboutDeck:
        platform_.playSound(SoundCue::Tap);
        state_.screen = Screen::LightDay;
        state_.deck_page = clock_.snapshot().deck_start_hour;
        ESP_LOGI(kTag, "Enter %s at HOUR %02d (from ABOUT)", screenName(state_.screen),
                 state_.deck_page);
        (void)renderCurrent();
        break;
    case HitKind::None:
        break;
    }
}

void App::handleRefreshPage()
{
    platform_.playSound(SoundCue::Key);

    switch (state_.screen) {
    case Screen::Menu:
        enterSelected();
        (void)renderCurrent();
        break;
    case Screen::PowerMenu:
        executePowerMenuChoice();
        break;
    case Screen::PowerOffConfirm:
        executePowerOffChoice();
        break;
    case Screen::Wifi: {
        const WifiInfo info = wifi_.info();
        const bool portal = info.ap_active &&
                            (info.phase == WifiPhase::Setup ||
                             info.phase == WifiPhase::Connecting ||
                             info.phase == WifiPhase::Failed);
        if (portal) {
            ESP_LOGI(kTag, "Cancel WIFI setup");
            wifi_.cancelSetup();
        } else {
            ESP_LOGI(kTag, "Back to settings");
            state_.screen = Screen::Settings;
            state_.settings_index = 0;
        }
        (void)renderCurrent();
        break;
    }
    case Screen::Settings:
        ESP_LOGI(kTag, "Back to menu");
        state_.screen = Screen::Menu;
        (void)renderCurrent();
        break;
    case Screen::Device:
    case Screen::About:
        ESP_LOGI(kTag, "Back to settings");
        state_.screen = Screen::Settings;
        (void)renderCurrent();
        break;
    case Screen::TimeSetup:
        ESP_LOGI(kTag, "TIME setup cancelled");
        stopTimeSetup();
        state_.screen = Screen::Settings;
        state_.settings_index = kTimeSettingsRow;
        (void)renderCurrent();
        break;
    case Screen::LightDay:
    case Screen::Dashboard:
        if (state_.screen == Screen::LightDay) {
            ESP_LOGI(kTag, "Back to about");
            state_.screen = Screen::About;
        } else {
            ESP_LOGI(kTag, "Back to menu");
            state_.screen = Screen::Menu;
        }
        (void)renderCurrent();
        break;
    default:
        break;
    }
}

void App::handleOrientationChanged()
{
    Orientation orientation = Orientation::Unknown;
    if (!platform_.readOrientation(orientation)) {
        orientation_refresh_pending_ = true;
        orientation_retry_at_us_ = platform_.nowUs() + kOrientationRetryIntervalUs;
        ESP_LOGW(kTag, "IMU read failed; orientation retry scheduled");
        return;
    }
    orientation_refresh_pending_ = false;
    const Layout next = layoutFromOrientation(orientation, state_.layout);
    ESP_LOGI(kTag, "Orientation: %s -> %s", orientationName(orientation), layoutName(next));
    if (next == state_.layout) {
        return;
    }
    state_.layout = next;
    (void)renderCurrent();
}

void App::syncLayoutFromImu()
{
    Orientation orientation = Orientation::Unknown;
    if (!platform_.readOrientation(orientation)) {
        orientation_refresh_pending_ = true;
        orientation_retry_at_us_ = platform_.nowUs() + kOrientationRetryIntervalUs;
        ESP_LOGW(kTag, "IMU read failed; orientation retry scheduled");
        return;
    }
    orientation_refresh_pending_ = false;
    const Layout next = layoutFromOrientation(orientation, state_.layout);
    if (next != state_.layout) {
        ESP_LOGI(kTag, "Orientation: %s -> %s", orientationName(orientation), layoutName(next));
        state_.layout = next;
    }
}

void App::handleEnterDeepSleep()
{
    if (state_.screen != Screen::PowerMenu && state_.screen != Screen::PowerOffConfirm) {
        platform_.playSound(SoundCue::Key);
    }
    // Consume the pending deep-sleep request; the long press opens the POWER
    // menu instead of sleeping directly.
    platform_.clearSleepRequest();

    // An OrientationChanged may have been coalesced/dropped while the sleep
    // flag was pending. Re-read the IMU so the menu never opens in a stale
    // layout, and repaint if that changed it while already in a power screen.
    const Layout before = state_.layout;
    syncLayoutFromImu();
    if (state_.screen == Screen::PowerMenu || state_.screen == Screen::PowerOffConfirm) {
        if (state_.layout != before) {
            (void)renderCurrent();
        }
        return;
    }
    openPowerMenu();
}

void App::openPowerMenu()
{
    state_.power_return_screen = state_.screen;
    state_.screen = Screen::PowerMenu;
    state_.power_menu_index = 0;  // SLEEP default
    ESP_LOGI(kTag, "Open POWER menu (return=%s)", screenName(state_.power_return_screen));
    (void)renderCurrent();
}

void App::executePowerMenuChoice()
{
    switch (state_.power_menu_index) {
    case 0:
        ESP_LOGI(kTag, "Power menu: SLEEP");
        enterDeepSleep();
        break;
    case 1:
        ESP_LOGI(kTag, "Power menu: POWER OFF -> confirm");
        state_.screen = Screen::PowerOffConfirm;
        state_.poweroff_index = 1;  // CANCEL default (last row)
        (void)renderCurrent();
        break;
    default:
        ESP_LOGI(kTag, "Power menu: CANCEL -> %s", screenName(state_.power_return_screen));
        state_.screen = state_.power_return_screen;
        if (state_.screen == Screen::LightDay && state_.deck_page == kDeckCards - 1) {
            suppress_arrival_bell_once_ = true;
            arrival_bell_pending_ = false;
        }
        (void)renderCurrent();
        break;
    }
}

void App::executePowerOffChoice()
{
    if (state_.poweroff_index == 0) {
        performPowerOff();
        return;
    }
    ESP_LOGI(kTag, "Power off cancelled; back to POWER menu");
    state_.screen = Screen::PowerMenu;
    state_.power_menu_index = 1;  // keep POWER OFF highlighted in the menu
    (void)renderCurrent();
}

void App::enterDeepSleep()
{
    ESP_LOGI(kTag, "Preparing for deep sleep");

    AppView view = makeView();
    view.screen = Screen::Sleeping;
    platform_.setInputBusy(true);
    const bool painted = platform_.present(view);
    platform_.setInputBusy(false);
    if (!painted) {
        // Don't sleep without a sleep page and don't beep on failure. Mark the
        // display stale so the POWER menu (or confirm page) is repainted by the
        // normal 1 s retry, with input blocked until it succeeds.
        ESP_LOGE(kTag, "Sleep page render failed; resuming main loop");
        display_stale_ = true;
        retry_at_us_ = platform_.nowUs() + kRetryIntervalUs;
        return;
    }
    platform_.playSound(SoundCue::System);

    // End the setup AP/portal before handing control to the power HAL. This
    // also covers the case where sticky_power waits indefinitely for AI release.
    wifi_.shutdown();
    clock_.shutdown();
    platform_.enterDeepSleep();  // production does not return
}

void App::performPowerOff()
{
    const SensorSnapshot sensors = platform_.readSensors(false);
    const bool usb = sensors.charger_ok && sensors.external_power;
    const ClockSnapshot clock = clock_.snapshot();
    const bool day = clock.power_off_day;
    const int hour = clock.valid ? clock.local.hour : 0;
    const int variant = static_cast<int>(platform_.randomBelow(3));
    ESP_LOGI(kTag, "Power off: page=%s/%d hour=%02d external=%s", day ? "day" : "night",
             variant, hour, usb ? "USB" : "battery");

    // Leave a quiet ending page on the panel; e-ink keeps it after the latch drops.
    AppView view;
    view.screen = Screen::PoweredOff;
    view.layout = state_.layout;
    view.sound_enabled = platform_.soundEnabled();
    view.poweroff_day = day;
    view.poweroff_variant = variant;
    platform_.setInputBusy(true);
    const bool painted = platform_.present(view);
    platform_.setInputBusy(false);
    if (!painted) {
        ESP_LOGW(kTag, "Power-off page refresh failed; continuing to power off");
    }

    // Give the panel waveform time to settle before the rail / latch drops.
    platform_.delayMs(400);
    ESP_LOGI(kTag, "Power-off page settled; dropping rails");

    platform_.playSound(SoundCue::System);
    wifi_.shutdown();
    clock_.shutdown();
    platform_.powerOff();  // production does not return
}
