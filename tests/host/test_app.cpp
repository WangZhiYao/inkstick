// Host tests for the deep App module. Fake AppPlatform / WifiService / Clock
// adapters let us drive screen transitions, refresh bookkeeping, sound cues and
// power flows deterministically without an ESP32.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <string>
#include <utility>
#include <vector>

#include "app.h"
#include "ui_geometry.h"

namespace {

int g_failures = 0;

#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) {                                                            \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                                         \
        }                                                                         \
    } while (0)

#define CHECK_EQ(actual, expected)                                                \
    do {                                                                          \
        const auto a_ = (actual);                                                 \
        const auto e_ = (expected);                                               \
        if (!(a_ == e_)) {                                                        \
            std::fprintf(stderr, "FAIL %s:%d: %s == %s\n", __FILE__, __LINE__,   \
                         #actual, #expected);                                     \
            ++g_failures;                                                         \
        }                                                                         \
    } while (0)

struct QueuedInput {
    InputEvent event = InputEvent::Tap;
    TapPoint tap;
};

struct PresentCall {
    AppView view;
    bool ok = false;
    bool input_busy = false;
};

class FakePlatform : public AppPlatform {
public:
    int64_t now_us = 1000000;
    std::deque<QueuedInput> queue;
    std::vector<PresentCall> presents;
    std::vector<std::string> calls;
    std::vector<SoundCue> cues;
    std::vector<uint32_t> delays;
    std::vector<bool> sensor_full_calls;
    int standby_calls = 0;
    int complete_calls = 0;
    int clear_sleep_calls = 0;
    int enter_sleep_calls = 0;
    int power_off_calls = 0;
    int fail_present_count = 0;
    bool fail_present_forever = false;
    bool input_busy = false;
    int busy_calls = 0;
    bool sound_enabled = true;
    SensorSnapshot sensors;
    bool orientation_ok = true;
    int orientation_fail_count = 0;
    Orientation orientation = Orientation::ArrowDown;
    uint32_t random_value = 1;

    void push(InputEvent event, TapPoint tap = {})
    {
        queue.push_back(QueuedInput{event, tap});
    }
    void pushTap(int panel_x, int panel_y)
    {
        TapPoint tap;
        tap.x = static_cast<uint16_t>(panel_x);
        tap.y = static_cast<uint16_t>(panel_y);
        queue.push_back(QueuedInput{InputEvent::Tap, tap});
    }
    void pushTapLogical(Layout layout, int logical_x, int logical_y)
    {
        int px = 0;
        int py = 0;
        switch (layout) {
        case Layout::Landscape:
            px = logical_x;
            py = logical_y;
            break;
        case Layout::Landscape180:
            px = 799 - logical_x;
            py = 479 - logical_y;
            break;
        case Layout::PortraitCCW:
            px = logical_y;
            py = 479 - logical_x;
            break;
        case Layout::PortraitCW:
            px = 799 - logical_y;
            py = logical_x;
            break;
        }
        pushTap(px, py);
    }

    int64_t nowUs() override { return now_us; }

    bool waitEvent(InputEvent &event, TapPoint &tap, uint32_t timeout_ms) override
    {
        (void)timeout_ms;
        if (queue.empty()) {
            return false;
        }
        queued_input = queue.front();
        queue.pop_front();
        event = queued_input.event;
        tap = queued_input.tap;
        return true;
    }

    void completeEvent(InputEvent event) override
    {
        (void)event;
        ++complete_calls;
        calls.push_back("complete");
    }

    void clearSleepRequest() override
    {
        ++clear_sleep_calls;
        calls.push_back("clearSleep");
    }

    void setInputBusy(bool busy) override
    {
        input_busy = busy;
        ++busy_calls;
        calls.push_back(busy ? "inputBusy:on" : "inputBusy:off");
    }

    bool present(const AppView &view) override
    {
        const bool ok = !fail_present_forever && fail_present_count == 0;
        if (!ok && fail_present_count > 0) {
            --fail_present_count;
        }
        presents.push_back(PresentCall{view, ok, input_busy});
        calls.push_back(std::string("present:") + screenName(view.screen));
        return ok;
    }

    void displayStandby() override
    {
        ++standby_calls;
        calls.push_back("standby");
    }

    bool soundEnabled() override { return sound_enabled; }

    bool setSoundEnabled(bool enabled) override
    {
        sound_enabled = enabled;
        calls.push_back(std::string("setSound:") + (enabled ? "on" : "off"));
        return true;
    }

    void playSound(SoundCue cue) override
    {
        cues.push_back(cue);
        const char *name = cue == SoundCue::Tap ? "tap"
                            : cue == SoundCue::Key ? "key" : "system";
        calls.push_back(std::string("sound:") + name);
    }

    SensorSnapshot readSensors(bool full) override
    {
        sensor_full_calls.push_back(full);
        calls.push_back(full ? "readSensors:full" : "readSensors:light");
        return sensors;
    }

    bool readOrientation(Orientation &out) override
    {
        if (!orientation_ok) {
            return false;
        }
        if (orientation_fail_count > 0) {
            --orientation_fail_count;
            return false;
        }
        out = orientation;
        return true;
    }

    void delayMs(uint32_t ms) override
    {
        delays.push_back(ms);
        now_us += static_cast<int64_t>(ms) * 1000;
        calls.push_back("delay:" + std::to_string(ms));
    }

    uint32_t randomBelow(uint32_t n) override
    {
        return n == 0 ? 0 : random_value % n;
    }

    void enterDeepSleep() override
    {
        ++enter_sleep_calls;
        calls.push_back("enterDeepSleep");
    }

    void powerOff() override
    {
        ++power_off_calls;
        calls.push_back("powerOff");
    }

    QueuedInput queued_input;
};

class FakeWifi : public WifiService {
public:
    WifiInfo state;
    // Stored credential presence: BLE pairing never exposes a stored SSID, so
    // cancelSetup()/shutdown() need to know what the resting state is.
    std::string stored_ssid = "HOME";
    std::string ble_name = "INKSTICK-TEST";
    std::string pin = "123456";
    std::deque<WifiInfo> poll_sequence;
    int poll_calls = 0;
    int init_calls = 0;
    int start_ble_setup_calls = 0;
    int cancel_setup_calls = 0;
    int reconnect_calls = 0;
    int forget_calls = 0;
    int shutdown_calls = 0;
    BleSetupRequest last_ble_request;
    bool start_ble_setup_result = true;
    bool reconnect_result = true;
    bool forget_result = true;
    bool rssi_ok = true;
    int rssi_value = -55;
    std::vector<std::string> *calls = nullptr;

    FakeWifi()
    {
        // Default device: stored credentials, currently offline. App::boot()
        // therefore stays on DASHBOARD; BLE-specific tests set the phase.
        setOffline();
    }

    void setNotConfigured()
    {
        stored_ssid.clear();
        state = WifiInfo{};
        state.phase = WifiPhase::NotConfigured;
        state.ble_name = ble_name;
    }

    void setOffline(const std::string &ssid = "HOME")
    {
        stored_ssid = ssid;
        state = WifiInfo{};
        state.phase = WifiPhase::Offline;
        state.ssid = ssid;
        state.ble_name = ble_name;
    }

    void setConnecting(const std::string &ssid = "HOME")
    {
        stored_ssid = ssid;
        state = WifiInfo{};
        state.phase = WifiPhase::Connecting;
        state.ssid = ssid;
        state.ble_name = ble_name;
    }

    void setConnected(const std::string &ssid = "HOME",
                      const std::string &ip = "192.168.1.42",
                      const std::string &pin_value = "")
    {
        stored_ssid = ssid;
        state = WifiInfo{};
        state.phase = WifiPhase::Connected;
        state.ssid = ssid;
        state.ip = ip;
        state.pin = pin_value;
        state.ble_name = ble_name;
    }

    // BleSetup / BleFailed expose an empty SSID; BleConnecting exposes the
    // attempted one.
    void setBle(WifiPhase phase, const std::string &ssid = "")
    {
        state = WifiInfo{};
        state.phase = phase;
        state.ssid = phase == WifiPhase::BleConnecting ? ssid : std::string();
        state.pin = pin;
        state.ble_name = ble_name;
    }

    WifiInfo infoWith(WifiPhase phase, const std::string &ssid = "") const
    {
        WifiInfo out;
        out.phase = phase;
        out.ssid = ssid;
        out.ble_name = ble_name;
        return out;
    }

    bool init() override
    {
        ++init_calls;
        return true;
    }

    void poll() override
    {
        ++poll_calls;
        if (!poll_sequence.empty()) {
            state = poll_sequence.front();
            poll_sequence.pop_front();
        }
    }

    WifiInfo info() const override { return state; }

    bool rssi(int &dbm) const override
    {
        if (!rssi_ok || state.phase != WifiPhase::Connected || state.ip.empty()) {
            return false;
        }
        dbm = rssi_value;
        return true;
    }

    bool startBleSetup(const BleSetupRequest &request) override
    {
        ++start_ble_setup_calls;
        last_ble_request = request;
        if (calls) calls->push_back("wifi_startBleSetup");
        if (!start_ble_setup_result) {
            state.error = kWifiErrorSetup;
            return false;
        }
        state.phase = WifiPhase::BleSetup;
        state.pin = pin;
        state.ble_name = ble_name;
        state.ssid.clear();
        state.ip.clear();
        state.error.clear();
        return true;
    }

    void cancelSetup() override
    {
        ++cancel_setup_calls;
        if (calls) calls->push_back("wifi_cancelSetup");
        if (state.phase == WifiPhase::Connected) {
            return;  // BLE cancel is a no-op once connected.
        }
        state.phase = stored_ssid.empty() ? WifiPhase::NotConfigured : WifiPhase::Offline;
        state.ssid = stored_ssid;
        state.ip.clear();
        state.pin.clear();
        state.error.clear();
    }

    bool reconnect() override
    {
        ++reconnect_calls;
        if (calls) calls->push_back("wifi_reconnect");
        if (!reconnect_result) {
            state.error = kWifiErrorNoCredentials;
            return false;
        }
        state.phase = WifiPhase::Connecting;
        state.ssid = stored_ssid;
        state.ip.clear();
        state.pin.clear();
        state.error.clear();
        return true;
    }

    bool forget() override
    {
        ++forget_calls;
        if (calls) calls->push_back("wifi_forget");
        if (!forget_result) {
            state.error = kWifiErrorForgetFailed;
            return false;
        }
        stored_ssid.clear();
        state = WifiInfo{};
        state.phase = WifiPhase::NotConfigured;
        state.ble_name = ble_name;
        return true;
    }

    void shutdown() override
    {
        ++shutdown_calls;
        if (calls) calls->push_back("wifi_shutdown");
        state.phase = stored_ssid.empty() ? WifiPhase::NotConfigured : WifiPhase::Offline;
        state.ssid = stored_ssid;
        state.ip.clear();
        state.pin.clear();
        state.error.clear();
    }
};

class FakeClock : public Clock {
public:
    ClockSnapshot snap;
    TimeConfig config_state;
    int init_calls = 0;
    int service_calls = 0;
    bool last_connected = false;
    int shutdown_calls = 0;
    int set_config_calls = 0;
    bool set_config_result = true;
    std::string set_config_error;
    std::vector<std::string> *calls = nullptr;

    bool init() override
    {
        ++init_calls;
        return true;
    }

    ClockSnapshot snapshot() override { return snap; }

    TimeConfig config() const override { return config_state; }

    bool setConfig(const TimeConfig &config, std::string &error) override
    {
        ++set_config_calls;
        if (calls) calls->push_back("clock_setConfig");
        if (!set_config_result) {
            error = set_config_error.empty() ? kTimeErrorSave : set_config_error;
            return false;
        }
        if (!time_settings::validate(config, error)) return false;
        config_state = config;
        error.clear();
        return true;
    }

    void service(bool wifi_connected) override
    {
        ++service_calls;
        last_connected = wifi_connected;
    }

    void shutdown() override
    {
        ++shutdown_calls;
        if (calls) calls->push_back("clock_shutdown");
    }
};

class FakeLan : public LanService {
public:
    int init_calls = 0;
    int poll_calls = 0;
    int complete_calls = 0;
    int shutdown_calls = 0;
    LanObservation last_observation;
    TimeConfig last_config;
    TimeConfig last_pending;
    TimeConfig last_applied;
    bool last_complete_ok = false;
    std::string last_error;
    std::deque<TimeConfig> pending_configs;
    std::vector<std::string> *calls = nullptr;

    bool init(const TimeConfig &initial_config) override
    {
        ++init_calls;
        last_config = initial_config;
        return true;
    }

    bool poll(const LanObservation &observation, const TimeConfig &config,
              TimeConfig &pending_config) override
    {
        ++poll_calls;
        last_observation = observation;
        last_config = config;
        if (pending_configs.empty()) return false;
        pending_config = pending_configs.front();
        pending_configs.pop_front();
        last_pending = pending_config;
        if (calls) calls->push_back("lan_pending");
        return true;
    }

    void completeTimeConfig(bool ok, const std::string &error,
                            const TimeConfig &applied) override
    {
        ++complete_calls;
        last_complete_ok = ok;
        last_error = error;
        last_applied = applied;
        if (calls) calls->push_back("lan_complete");
    }

    void shutdown() override
    {
        ++shutdown_calls;
        if (calls) calls->push_back("lan_shutdown");
    }
};

struct Harness {
    FakePlatform platform;
    FakeWifi wifi;
    FakeClock clock;
    FakeLan lan;
    App app;

    Harness() : app(platform, wifi, clock, lan)
    {
        wifi.calls = &platform.calls;
        clock.calls = &platform.calls;
        lan.calls = &platform.calls;
    }

    void boot()
    {
        app.boot();
    }

    void step()
    {
        app.step();
    }

    void tapLogical(int logical_x, int logical_y)
    {
        platform.pushTapLogical(Layout::Landscape, logical_x, logical_y);
        step();
    }

    const AppView &lastView() const { return platform.presents.back().view; }
};

// Logical row centers matching the current geometry (landscape).
constexpr int kMenuSettingsX = 400, kMenuSettingsY = 282;
constexpr int kMenuSettingsPortraitY = 310;
constexpr int kSettingsWifiX = 400, kSettingsWifiY = 178;
constexpr int kSettingsTimeX = 400, kSettingsTimeY = 248;
constexpr int kSettingsDeviceX = 400, kSettingsDeviceY = 318;
constexpr int kSettingsSoundX = 400, kSettingsSoundY = 388;
constexpr int kSettingsAboutX = 400, kSettingsAboutY = 388;
constexpr int kAboutDeckX = 400, kAboutDeckY = 320;
constexpr int kAboutDeckPortraitX = 240, kAboutDeckPortraitY = 430;
// SETTINGS row position (y=372) overlaps WIFI's FORGET button (y=364..408);
// used by the stale-display test.
constexpr int kSettingsForgetOverlapY = 372;
constexpr int kConfirmPowerOffX = 400, kConfirmPowerOffY = 317;
constexpr int kConfirmCancelX = 400, kConfirmCancelY = 387;
constexpr int kWifiButtonX = 248;
constexpr int kWifiButton0Y = 258;
constexpr int kWifiButton1Y = 322;
constexpr int kWifiButton2Y = 386;

void setClock(Harness &h, bool valid, int hour, int minute = 0, bool sntp = false)
{
    ClockSnapshot &s = h.clock.snap;
    s = ClockSnapshot{};
    s.valid = valid;
    s.utc = valid ? RtcTime{2026, 12, 26, hour >= 8 ? hour - 8 : hour + 16, minute, 0}
                  : RtcTime{2000, 1, 1, 0, 0, 0};
    s.local = valid ? LocalTime{2026, 12, 26, hour, minute, 0} : LocalTime{};
    s.sntp_synced = sntp;
    s.arrival_unlocked = valid && hour == 23;
    s.deck_start_hour = valid ? hour : 0;
    s.power_off_day = valid && hour >= 5 && hour < 18;
    s.menu_refresh_key = valid ? (hour * 60 + minute) / 5 : 0;
}

void enterMenu(Harness &h)
{
    if (h.lastView().screen == Screen::Dashboard) {
        h.platform.push(InputEvent::RefreshPage);
        h.step();
        CHECK_EQ(h.lastView().screen, Screen::Menu);
    }
}

void openSettingsIn(Harness &h, Layout layout)
{
    enterMenu(h);
    h.platform.pushTapLogical(layout, kMenuSettingsX,
                              isPortrait(layout) ? kMenuSettingsPortraitY
                                                 : kMenuSettingsY);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::Settings);
}

void openSettings(Harness &h)
{
    openSettingsIn(h, Layout::Landscape);
}

int settingsRowCenterY(Layout layout, int slot)
{
    return (isPortrait(layout) ? 198 : 178) + slot * 64;
}

void openAboutIn(Harness &h, Layout layout)
{
    openSettingsIn(h, layout);
    for (int i = 0; i < 4; ++i) {
        h.platform.push(InputEvent::NextPage);
        h.step();
    }
    CHECK_EQ(h.lastView().settings_index, 4);
    const int start = settingsWindowStart(layout, 4, 5);
    const int slot = 4 - start;
    CHECK(slot >= 0 && slot < settingsVisibleRows(layout));
    h.platform.pushTapLogical(layout, kSettingsAboutX, settingsRowCenterY(layout, slot));
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::About);
}

void openBookIn(Harness &h, Layout layout)
{
    const bool portrait = isPortrait(layout);
    openAboutIn(h, layout);
    h.platform.pushTapLogical(layout, portrait ? kAboutDeckPortraitX : kAboutDeckX,
                              portrait ? kAboutDeckPortraitY : kAboutDeckY);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::LightDay);
}

void openWifi(Harness &h)
{
    openSettings(h);
    h.platform.pushTapLogical(Layout::Landscape, kSettingsWifiX, kSettingsWifiY);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::Wifi);
}

void testBootAndMenu()
{
    Harness h;
    setClock(h, true, 12, 0);
    h.boot();

    CHECK_EQ(h.platform.presents.size(), 1U);
    CHECK_EQ(h.lastView().screen, Screen::Dashboard);
    CHECK_EQ(h.lastView().layout, Layout::Landscape);
    CHECK_EQ(h.lastView().menu_index, 0);
    CHECK_EQ(h.lastView().clock.valid, true);
    CHECK_EQ(h.platform.delays.size(), 1U);
    CHECK_EQ(h.platform.delays[0], 700U);
    CHECK_EQ(h.wifi.poll_calls, 1);
    CHECK_EQ(h.clock.service_calls, 1);
    CHECK_EQ(h.platform.presents[0].input_busy, true);
    CHECK_EQ(h.platform.input_busy, false);
    CHECK_EQ(h.clock.last_connected, false);
    // Boot samples only charger/USB for a possible BLE session; stored
    // credentials (Offline here) never auto-enter BLE.
    CHECK_EQ(h.wifi.start_ble_setup_calls, 0);
    CHECK_EQ(h.platform.sensor_full_calls.size(), 3U);
    CHECK_EQ(h.platform.sensor_full_calls[0], false);  // LAN status sampling
    CHECK_EQ(h.platform.sensor_full_calls[1], false);  // BLE power sampling
    CHECK_EQ(h.platform.sensor_full_calls[2], true);   // DASHBOARD sensors

    // No changes, no events: standby only, no repaint.
    h.step();
    CHECK_EQ(h.platform.presents.size(), 1U);
    CHECK_EQ(h.platform.standby_calls, 1);

    // WiFi connects while on DASHBOARD: no repaint (status strip is MENU-only).
    WifiInfo connected;
    connected.phase = WifiPhase::Connected;
    connected.ssid = "HOME";
    connected.ip = "192.168.1.42";
    h.wifi.poll_sequence.push_back(connected);
    h.step();
    CHECK_EQ(h.platform.presents.size(), 1U);
    CHECK_EQ(h.clock.last_connected, true);
    h.step();
    CHECK_EQ(h.platform.presents.size(), 1U);

    // AI short on DASHBOARD enters MENU (one paint, including current WiFi).
    h.platform.push(InputEvent::RefreshPage);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::Menu);
    CHECK_EQ(h.lastView().wifi.phase, WifiPhase::Connected);
    CHECK_EQ(h.lastView().wifi.ip, std::string("192.168.1.42"));
    CHECK_EQ(h.platform.presents.size(), 2U);

    // MENU 5-minute bucket change triggers exactly one repaint.
    setClock(h, true, 12, 6);
    h.wifi.poll_sequence.push_back(connected);
    h.step();
    CHECK_EQ(h.platform.presents.size(), 3U);
    h.step();
    CHECK_EQ(h.platform.presents.size(), 3U);

    // Valid flag flip (--:-- -> time) repaints on DASHBOARD.
    Harness h2;
    setClock(h2, false, 0, 0);
    h2.boot();
    CHECK_EQ(h2.lastView().screen, Screen::Dashboard);
    CHECK_EQ(h2.platform.presents.size(), 1U);
    setClock(h2, true, 12, 0);
    h2.step();
    CHECK_EQ(h2.platform.presents.size(), 2U);
    CHECK_EQ(h2.lastView().clock.valid, true);
}

void testMenuNavigationAndGeometry()
{
    Harness h;
    setClock(h, true, 12, 0);
    h.boot();

    // Dead margin and ignored content taps cause no action/repaint.
    h.platform.pushTapLogical(Layout::Landscape, 10, 100);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::Dashboard);
    CHECK_EQ(h.platform.presents.size(), 1U);

    // AI short opens MENU; DOWN selects SETTINGS, UP wraps back to DASHBOARD.
    enterMenu(h);
    h.platform.push(InputEvent::NextPage);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::Menu);
    CHECK_EQ(h.lastView().menu_index, 1);
    h.platform.push(InputEvent::PreviousPage);
    h.step();
    CHECK_EQ(h.lastView().menu_index, 0);

    // Tap SETTINGS enters SETTINGS (row 0).
    h.platform.pushTapLogical(Layout::Landscape, kMenuSettingsX, kMenuSettingsY);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::Settings);
    CHECK_EQ(h.lastView().settings_index, 0);

    // MENU rows touch at y=244: 244 hits SETTINGS, 243 hits DASHBOARD.
    Harness g;
    setClock(g, true, 12, 0);
    g.boot();
    enterMenu(g);
    g.platform.pushTapLogical(Layout::Landscape, 400, 244);
    g.step();
    CHECK_EQ(g.lastView().screen, Screen::Settings);
    Harness g2;
    setClock(g2, true, 12, 0);
    g2.boot();
    enterMenu(g2);
    g2.platform.pushTapLogical(Layout::Landscape, 400, 243);
    g2.step();
    CHECK_EQ(g2.lastView().screen, Screen::Dashboard);

    // SETTINGS rows (landscape shows 4 visible rows): DEVICE / ABOUT via taps,
    // with the window scrolling to ABOUT when selected.
    Harness s;
    setClock(s, true, 12, 0);
    s.boot();
    openSettings(s);
    s.platform.pushTapLogical(Layout::Landscape, kSettingsDeviceX, kSettingsDeviceY);
    s.step();
    CHECK_EQ(s.lastView().screen, Screen::Device);
    s.platform.push(InputEvent::RefreshPage);  // AI back to SETTINGS
    s.step();
    CHECK_EQ(s.lastView().screen, Screen::Settings);
    // Dead area below the visible row strip is inert.
    const size_t dead_presents = s.platform.presents.size();
    s.platform.pushTapLogical(Layout::Landscape, 400, 430);
    s.step();
    CHECK_EQ(s.platform.presents.size(), dead_presents);
    CHECK_EQ(s.lastView().screen, Screen::Settings);
    CHECK_EQ(s.lastView().settings_index, 2);
    // Scroll to ABOUT (index 4); the 4-row window then starts at TIME.
    s.platform.push(InputEvent::NextPage);
    s.step();
    s.platform.push(InputEvent::NextPage);
    s.step();
    CHECK_EQ(s.lastView().settings_index, 4);
    s.platform.pushTapLogical(Layout::Landscape, kSettingsAboutX, kSettingsAboutY);
    s.step();
    CHECK_EQ(s.lastView().screen, Screen::About);
    s.platform.push(InputEvent::RefreshPage);
    s.step();
    CHECK_EQ(s.lastView().screen, Screen::Settings);
    s.platform.pushTapLogical(Layout::Landscape, 400, 340);  // ABOUT slot first pixel
    s.step();
    CHECK_EQ(s.lastView().screen, Screen::About);
}

void testSoundToggle()
{
    Harness h;
    setClock(h, true, 12, 0);
    h.boot();
    openSettings(h);

    const size_t before_presents = h.platform.presents.size();
    const size_t cues_before = h.platform.cues.size();
    h.platform.pushTapLogical(Layout::Landscape, kSettingsSoundX, kSettingsSoundY);
    h.step();
    CHECK_EQ(h.platform.presents.size(), before_presents + 1);
    CHECK_EQ(h.lastView().screen, Screen::Settings);
    CHECK_EQ(h.lastView().sound_enabled, false);
    CHECK_EQ(h.platform.sound_enabled, false);
    CHECK_EQ(h.platform.cues.size(), cues_before + 1);
    CHECK_EQ(h.platform.cues.back(), SoundCue::Tap);

    h.platform.pushTapLogical(Layout::Landscape, kSettingsSoundX, kSettingsSoundY);
    h.step();
    CHECK_EQ(h.lastView().sound_enabled, true);
    CHECK_EQ(h.platform.sound_enabled, true);
    CHECK_EQ(h.platform.cues.size(), cues_before + 2);
    CHECK_EQ(h.platform.cues.back(), SoundCue::Tap);
}

void testLightDayAndArrivalLock()
{
    Harness h;
    setClock(h, true, 22, 0);
    h.boot();
    openBookIn(h, Layout::Landscape);
    CHECK_EQ(h.lastView().screen, Screen::LightDay);
    CHECK_EQ(h.lastView().deck_page, 22);
    CHECK_EQ(h.lastView().arrival_locked, false);

    h.platform.push(InputEvent::NextPage);
    h.step();
    CHECK_EQ(h.lastView().deck_page, 23);
    h.platform.push(InputEvent::NextPage);
    h.step();
    CHECK_EQ(h.lastView().deck_page, 24);
    CHECK_EQ(h.lastView().arrival_locked, true);
    const size_t cues_before = h.platform.cues.size();
    // NextPage key cue, no system cue when locked.
    CHECK_EQ(h.platform.cues.size(), cues_before);

    // Taps on content pages are ignored (no repaint).
    const size_t presents_before = h.platform.presents.size();
    h.platform.pushTapLogical(Layout::Landscape, 400, 240);
    h.step();
    CHECK_EQ(h.platform.presents.size(), presents_before);

    // 23:00 arrives: periodic check repaints arrival and plays system once.
    setClock(h, true, 23, 0);
    h.step();
    CHECK_EQ(h.lastView().arrival_locked, false);
    CHECK_EQ(h.platform.cues.size(), cues_before + 1);
    CHECK_EQ(h.platform.cues.back(), SoundCue::System);
    const size_t after_unlock = h.platform.presents.size();
    h.step();
    CHECK_EQ(h.platform.presents.size(), after_unlock);

    // Midnight: locked again, no system cue.
    setClock(h, true, 0, 0);
    const size_t cues_at_midnight = h.platform.cues.size();
    h.step();
    CHECK_EQ(h.lastView().arrival_locked, true);
    CHECK_EQ(h.platform.cues.size(), cues_at_midnight);

    // Navigating onto page 24 while unlocked rings and paints unlocked.
    Harness n;
    setClock(n, true, 23, 0);
    n.boot();
    openBookIn(n, Layout::Landscape);
    CHECK_EQ(n.lastView().deck_page, 23);
    n.platform.push(InputEvent::NextPage);
    n.step();
    CHECK_EQ(n.lastView().deck_page, 24);
    CHECK_EQ(n.lastView().arrival_locked, false);
    CHECK_EQ(n.platform.cues.back(), SoundCue::System);
}

void testAboutDeckEntry()
{
    Harness h;
    setClock(h, true, 12, 0);
    h.boot();
    openAboutIn(h, Layout::Landscape);

    // Taps outside THE DECK block stay on ABOUT without a repaint.
    const size_t presents = h.platform.presents.size();
    h.platform.pushTapLogical(Layout::Landscape, 400, 100);
    h.step();
    CHECK_EQ(h.platform.presents.size(), presents);
    CHECK_EQ(h.lastView().screen, Screen::About);

    // Tapping THE DECK opens the book at the current hour.
    h.platform.pushTapLogical(Layout::Landscape, kAboutDeckX, kAboutDeckY);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::LightDay);
    CHECK_EQ(h.lastView().deck_page, 12);

    // AI short returns to ABOUT (not MENU); AI on ABOUT returns to SETTINGS.
    h.platform.push(InputEvent::RefreshPage);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::About);
    h.platform.push(InputEvent::RefreshPage);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::Settings);

    // Portrait uses the portrait deck rectangle.
    Harness p;
    setClock(p, true, 12, 0);
    p.platform.orientation = Orientation::ArrowRight;
    p.boot();
    openAboutIn(p, Layout::PortraitCCW);
    p.platform.pushTapLogical(Layout::PortraitCCW, kAboutDeckPortraitX, kAboutDeckPortraitY);
    p.step();
    CHECK_EQ(p.lastView().screen, Screen::LightDay);
    CHECK_EQ(p.lastView().deck_page, 12);
}

void testSwipeLayoutMapping()
{
    // Landscape: panel-left = next.
    Harness h;
    setClock(h, true, 12, 0);
    h.boot();
    openBookIn(h, Layout::Landscape);
    CHECK_EQ(h.lastView().deck_page, 12);
    h.platform.push(InputEvent::SwipeLeft);
    h.step();
    CHECK_EQ(h.lastView().deck_page, 13);
    h.platform.push(InputEvent::SwipeRight);
    h.step();
    CHECK_EQ(h.lastView().deck_page, 12);

    // Landscape180: panel-left = previous.
    Harness r;
    setClock(r, true, 12, 0);
    r.platform.orientation = Orientation::ArrowUp;
    r.boot();
    CHECK_EQ(r.lastView().layout, Layout::Landscape180);
    openBookIn(r, Layout::Landscape180);
    CHECK_EQ(r.lastView().deck_page, 12);
    r.platform.push(InputEvent::SwipeLeft);
    r.step();
    CHECK_EQ(r.lastView().deck_page, 11);
    r.platform.push(InputEvent::SwipeRight);
    r.step();
    CHECK_EQ(r.lastView().deck_page, 12);

    // OrientationChanged repaints in portrait and keeps the page.
    r.platform.orientation = Orientation::ArrowRight;
    r.platform.push(InputEvent::OrientationChanged);
    r.step();
    CHECK_EQ(r.lastView().layout, Layout::PortraitCCW);
    CHECK_EQ(r.lastView().screen, Screen::LightDay);
    CHECK_EQ(r.lastView().deck_page, 12);
}

void testSettingsSwipeIgnored()
{
    // SETTINGS is key-only: swipe must not move the highlight, repaint or beep.
    Harness h;
    setClock(h, true, 12, 0);
    h.boot();
    openSettings(h);
    const size_t presents = h.platform.presents.size();
    const size_t cues = h.platform.cues.size();
    h.platform.push(InputEvent::SwipeLeft);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::Settings);
    CHECK_EQ(h.lastView().settings_index, 0);
    CHECK_EQ(h.platform.presents.size(), presents);
    CHECK_EQ(h.platform.cues.size(), cues);
    h.platform.push(InputEvent::SwipeRight);
    h.step();
    CHECK_EQ(h.lastView().settings_index, 0);
    CHECK_EQ(h.platform.presents.size(), presents);
    CHECK_EQ(h.platform.cues.size(), cues);

    // UP / DOWN still move the selection and repaint.
    h.platform.push(InputEvent::NextPage);
    h.step();
    CHECK_EQ(h.lastView().settings_index, 1);
    CHECK_EQ(h.platform.presents.size(), presents + 1);
    CHECK_EQ(h.platform.cues.back(), SoundCue::Key);
    h.platform.push(InputEvent::PreviousPage);
    h.step();
    CHECK_EQ(h.lastView().settings_index, 0);
}

void testPowerMenuConfirmAndPowerOff()
{
    Harness h;
    setClock(h, true, 12, 0);
    h.boot();

    // Long press opens POWER menu with SLEEP default; flag cleared; key beep.
    h.platform.push(InputEvent::EnterDeepSleep);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::PowerMenu);
    CHECK_EQ(h.lastView().power_menu_index, 0);
    CHECK_EQ(h.platform.clear_sleep_calls, 1);
    CHECK_EQ(h.platform.cues.back(), SoundCue::Key);
    CHECK_EQ(h.platform.enter_sleep_calls, 0);

    // Repeat long press inside POWER menu is ignored (no repaint, no duplicate flag issue).
    const size_t presents_in_menu = h.platform.presents.size();
    h.platform.push(InputEvent::EnterDeepSleep);
    h.step();
    CHECK_EQ(h.platform.presents.size(), presents_in_menu);
    CHECK_EQ(h.lastView().screen, Screen::PowerMenu);

    // Select POWER OFF -> confirm page defaults to CANCEL (index 1).
    h.platform.push(InputEvent::NextPage);
    h.step();
    CHECK_EQ(h.lastView().power_menu_index, 1);
    h.platform.push(InputEvent::RefreshPage);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::PowerOffConfirm);
    CHECK_EQ(h.lastView().poweroff_index, 1);
    CHECK_EQ(h.platform.power_off_calls, 0);

    // AI on confirm (default CANCEL) returns to POWER menu with POWER OFF selected.
    h.platform.push(InputEvent::RefreshPage);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::PowerMenu);
    CHECK_EQ(h.lastView().power_menu_index, 1);

    // Re-enter confirm, then tap CANCEL row -> back to POWER menu.
    h.platform.push(InputEvent::RefreshPage);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::PowerOffConfirm);
    h.platform.pushTapLogical(Layout::Landscape, kConfirmCancelX, kConfirmCancelY);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::PowerMenu);
    CHECK_EQ(h.lastView().power_menu_index, 1);
    CHECK_EQ(h.platform.power_off_calls, 0);

    // Confirm POWER OFF row: tap top row -> power-off flow.
    h.platform.push(InputEvent::RefreshPage);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::PowerOffConfirm);
    h.platform.pushTapLogical(Layout::Landscape, kConfirmPowerOffX, kConfirmPowerOffY);
    h.step();
    CHECK_EQ(h.platform.power_off_calls, 1);
    CHECK_EQ(h.lastView().screen, Screen::PoweredOff);
    CHECK_EQ(h.lastView().poweroff_day, true);
    CHECK_EQ(h.lastView().poweroff_variant, 1);
    CHECK_EQ(h.platform.delays.back(), 400U);
    CHECK_EQ(h.lan.shutdown_calls, 1);
    CHECK_EQ(h.wifi.shutdown_calls, 1);
    CHECK_EQ(h.clock.shutdown_calls, 1);
    CHECK_EQ(h.platform.cues.back(), SoundCue::System);

    // Ordering: page present -> 400 ms settle -> system beep -> shutdown -> powerOff.
    const auto &calls = h.platform.calls;
    auto find_last = [&](const std::string &needle) {
        for (size_t i = calls.size(); i > 0; --i) {
            if (calls[i - 1] == needle) return static_cast<int>(i - 1);
        }
        return -1;
    };
    const int i_present = find_last("present:POWER OFF");
    const int i_delay = find_last("delay:400");
    const int i_sound = find_last("sound:system");
    const int i_lan = find_last("lan_shutdown");
    const int i_wifi = find_last("wifi_shutdown");
    const int i_clock = find_last("clock_shutdown");
    const int i_power = find_last("powerOff");
    CHECK(i_present >= 0 && i_delay > i_present && i_sound > i_delay && i_lan > i_sound &&
          i_wifi > i_lan && i_clock > i_wifi && i_power > i_clock);

    // CANCEL from POWER menu returns to the original screen (DASHBOARD).
    Harness c;
    setClock(c, true, 12, 0);
    c.boot();
    c.platform.push(InputEvent::EnterDeepSleep);
    c.step();
    c.platform.push(InputEvent::NextPage);
    c.step();
    c.platform.push(InputEvent::NextPage);
    c.step();
    CHECK_EQ(c.lastView().power_menu_index, 2);
    c.platform.push(InputEvent::RefreshPage);
    c.step();
    CHECK_EQ(c.lastView().screen, Screen::Dashboard);
    CHECK_EQ(c.platform.power_off_calls, 0);
    CHECK_EQ(c.platform.enter_sleep_calls, 0);
}

void testDeepSleepFlow()
{
    Harness h;
    setClock(h, true, 12, 0);
    h.boot();
    h.platform.push(InputEvent::EnterDeepSleep);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::PowerMenu);

    // Long-press alone must not sleep; AI short on default SLEEP does.
    CHECK_EQ(h.platform.enter_sleep_calls, 0);
    h.platform.push(InputEvent::RefreshPage);
    h.step();
    CHECK_EQ(h.platform.enter_sleep_calls, 1);
    CHECK_EQ(h.lastView().screen, Screen::Sleeping);
    CHECK_EQ(h.lan.shutdown_calls, 1);
    CHECK_EQ(h.wifi.shutdown_calls, 1);
    CHECK_EQ(h.clock.shutdown_calls, 1);
    CHECK_EQ(h.platform.power_off_calls, 0);

    // Ordering: system beep -> SLEEP page -> shutdown -> deep sleep.
    // The page is painted first; a failed paint must not beep.
    const auto &calls = h.platform.calls;
    auto find_last = [&](const std::string &needle) {
        for (size_t i = calls.size(); i > 0; --i) {
            if (calls[i - 1] == needle) return static_cast<int>(i - 1);
        }
        return -1;
    };
    const int i_sound = find_last("sound:system");
    const int i_page = find_last("present:SLEEP");
    const int i_lan = find_last("lan_shutdown");
    const int i_wifi = find_last("wifi_shutdown");
    const int i_sleep = find_last("enterDeepSleep");
    CHECK(i_page >= 0 && i_sound > i_page && i_lan > i_sound && i_wifi > i_lan &&
          i_sleep > i_wifi);

    // Sleep-page failure must resume without sleeping, shutting WiFi down or
    // beeping; the POWER menu is repainted by the normal retry, and input is
    // ignored while the display is stale.
    Harness f;
    setClock(f, true, 12, 0);
    f.boot();
    f.platform.push(InputEvent::EnterDeepSleep);
    f.step();
    f.platform.fail_present_count = 1;
    f.platform.push(InputEvent::RefreshPage);
    const size_t f_cues_before = f.platform.cues.size();
    f.step();
    CHECK_EQ(f.platform.enter_sleep_calls, 0);
    CHECK_EQ(f.lan.shutdown_calls, 0);
    CHECK_EQ(f.wifi.shutdown_calls, 0);
    CHECK_EQ(f.clock.shutdown_calls, 0);
    CHECK_EQ(f.lastView().screen, Screen::Sleeping);
    CHECK_EQ(f.platform.presents.back().ok, false);
    CHECK_EQ(f.platform.presents.back().input_busy, true);
    CHECK_EQ(f.platform.cues.size(), f_cues_before + 1);  // only the AI key beep
    CHECK_EQ(f.platform.cues.back(), SoundCue::Key);
    const size_t f_presents_after_fail = f.platform.presents.size();
    f.platform.pushTapLogical(Layout::Landscape, kConfirmPowerOffX, kConfirmPowerOffY);
    f.platform.push(InputEvent::NextPage);
    f.step();  // stale display: tap dropped, no repaint yet
    f.step();  // stale display: navigation dropped too
    CHECK_EQ(f.platform.presents.size(), f_presents_after_fail);
    CHECK_EQ(f.platform.enter_sleep_calls, 0);
    f.platform.now_us += 1100000;
    f.step();  // retry repaints the POWER menu
    CHECK_EQ(f.platform.presents.size(), f_presents_after_fail + 1);
    CHECK_EQ(f.platform.presents.back().ok, true);
    CHECK_EQ(f.lastView().screen, Screen::PowerMenu);
    CHECK_EQ(f.platform.enter_sleep_calls, 0);

    // Long press followed by AI while sleep flag is pending: open menu, then
    // the next short press must act on the menu (SLEEP), not replay.
    Harness q;
    setClock(q, true, 12, 0);
    q.boot();
    q.platform.push(InputEvent::EnterDeepSleep);
    q.step();
    q.platform.push(InputEvent::RefreshPage);
    q.step();
    CHECK_EQ(q.platform.enter_sleep_calls, 1);
    CHECK_EQ(q.lastView().screen, Screen::Sleeping);
}

void testEnterDeepSleepSyncsOrientation()
{
    Harness h;
    setClock(h, true, 12, 0);
    h.boot();
    CHECK_EQ(h.lastView().layout, Layout::Landscape);

    // IMU changed to portrait but OrientationChanged was lost while the sleep
    // flag was pending; opening the POWER menu must still use portrait.
    h.platform.orientation = Orientation::ArrowRight;
    h.platform.push(InputEvent::EnterDeepSleep);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::PowerMenu);
    CHECK_EQ(h.lastView().layout, Layout::PortraitCCW);
    CHECK_EQ(h.platform.presents.back().view.layout, Layout::PortraitCCW);
}

int lastCallIndex(const std::vector<std::string> &calls, const std::string &needle)
{
    for (size_t i = calls.size(); i > 0; --i) {
        if (calls[i - 1] == needle) return static_cast<int>(i - 1);
    }
    return -1;
}

void testBootBleAutoEntry()
{
    // Fresh device (NotConfigured) on USB: boot starts the BLE session
    // immediately and opens the WIFI pairing page with the PIN.
    {
        Harness h;
        setClock(h, true, 12, 0);
        h.wifi.setNotConfigured();
        h.platform.sensors.charger_ok = true;
        h.platform.sensors.external_power = true;
        h.boot();
        CHECK_EQ(h.wifi.start_ble_setup_calls, 1);
        CHECK_EQ(h.wifi.last_ble_request.external_power, true);
        CHECK_EQ(h.platform.presents.size(), 1U);
        CHECK_EQ(h.lastView().screen, Screen::Wifi);
        CHECK_EQ(h.lastView().wifi.phase, WifiPhase::BleSetup);
        CHECK_EQ(h.lastView().wifi.pin, std::string("123456"));
        CHECK_EQ(h.lastView().wifi.ble_name, std::string("INKSTICK-TEST"));
        CHECK_EQ(h.platform.presents[0].input_busy, true);
        CHECK_EQ(h.platform.input_busy, false);
        CHECK_EQ(h.clock.last_connected, false);
        CHECK_EQ(h.wifi.poll_calls, 1);
        CHECK_EQ(h.clock.service_calls, 1);
    }
    // Fresh device on battery: the session is started with the timeout flag.
    {
        Harness h;
        setClock(h, true, 12, 0);
        h.wifi.setNotConfigured();
        h.platform.sensors.charger_ok = true;
        h.platform.sensors.external_power = false;
        h.boot();
        CHECK_EQ(h.wifi.start_ble_setup_calls, 1);
        CHECK_EQ(h.wifi.last_ble_request.external_power, false);
        CHECK_EQ(h.lastView().screen, Screen::Wifi);
    }
    // Charger unavailable also counts as battery power.
    {
        Harness h;
        setClock(h, true, 12, 0);
        h.wifi.setNotConfigured();
        h.platform.sensors.charger_ok = false;
        h.platform.sensors.external_power = true;
        h.boot();
        CHECK_EQ(h.wifi.start_ble_setup_calls, 1);
        CHECK_EQ(h.wifi.last_ble_request.external_power, false);
        CHECK_EQ(h.lastView().screen, Screen::Wifi);
    }
    // A failed BLE start still enters the WIFI page, which shows the error and
    // the resting NOT CONFIGURED state.
    {
        Harness h;
        setClock(h, true, 12, 0);
        h.wifi.setNotConfigured();
        h.wifi.start_ble_setup_result = false;
        h.platform.sensors.charger_ok = true;
        h.platform.sensors.external_power = true;
        h.boot();
        CHECK_EQ(h.wifi.start_ble_setup_calls, 1);
        CHECK_EQ(h.wifi.last_ble_request.external_power, true);
        CHECK_EQ(h.lastView().screen, Screen::Wifi);
        CHECK_EQ(h.lastView().wifi.phase, WifiPhase::NotConfigured);
        CHECK_EQ(h.lastView().wifi.error, std::string(kWifiErrorSetup));
    }
    // Stored credentials (Connecting) never auto-start BLE; boot stays on the
    // DASHBOARD and SNTP service sees "not connected".
    {
        Harness h;
        setClock(h, true, 12, 0);
        h.wifi.setConnecting();
        h.boot();
        CHECK_EQ(h.wifi.start_ble_setup_calls, 0);
        CHECK_EQ(h.lastView().screen, Screen::Dashboard);
        CHECK_EQ(h.lastView().wifi.phase, WifiPhase::Connecting);
        CHECK_EQ(h.clock.last_connected, false);
    }
    // Offline (stored credentials) does not auto-enter BLE either.
    {
        Harness h;
        setClock(h, true, 12, 0);
        h.wifi.setOffline();
        h.boot();
        CHECK_EQ(h.wifi.start_ble_setup_calls, 0);
        CHECK_EQ(h.lastView().screen, Screen::Dashboard);
        CHECK_EQ(h.lastView().wifi.phase, WifiPhase::Offline);
    }
}

void testWifiButtonsAndSetupStart()
{
    // NotConfigured: only SET UP WIFI; the power source is sampled at tap time
    // (USB here).
    {
        Harness h;
        setClock(h, true, 12, 0);
        h.wifi.setOffline();
        h.boot();
        h.wifi.setNotConfigured();
        openWifi(h);
        CHECK_EQ(h.lastView().wifi.phase, WifiPhase::NotConfigured);
        h.platform.sensors.charger_ok = true;
        h.platform.sensors.external_power = true;
        const size_t before = h.platform.presents.size();
        h.platform.pushTapLogical(Layout::Landscape, kWifiButtonX, kWifiButton0Y);
        h.step();
        CHECK_EQ(h.wifi.start_ble_setup_calls, 1);
        CHECK_EQ(h.wifi.last_ble_request.external_power, true);
        CHECK_EQ(h.lastView().screen, Screen::Wifi);
        CHECK_EQ(h.lastView().wifi.phase, WifiPhase::BleSetup);
        CHECK_EQ(h.lastView().wifi.pin, std::string("123456"));
        CHECK_EQ(h.platform.presents.size(), before + 1);
        // A poll with the unchanged snapshot does not repaint again.
        h.step();
        CHECK_EQ(h.platform.presents.size(), before + 1);
    }
    // SET UP WIFI start failure keeps NotConfigured + error and repaints once.
    {
        Harness h;
        setClock(h, true, 12, 0);
        h.wifi.setOffline();
        h.boot();
        h.wifi.setNotConfigured();
        openWifi(h);
        h.wifi.start_ble_setup_result = false;
        h.platform.sensors.charger_ok = true;
        h.platform.sensors.external_power = false;
        const size_t before = h.platform.presents.size();
        h.platform.pushTapLogical(Layout::Landscape, kWifiButtonX, kWifiButton0Y);
        h.step();
        CHECK_EQ(h.wifi.start_ble_setup_calls, 1);
        CHECK_EQ(h.wifi.last_ble_request.external_power, false);
        CHECK_EQ(h.lastView().screen, Screen::Wifi);
        CHECK_EQ(h.lastView().wifi.phase, WifiPhase::NotConfigured);
        CHECK_EQ(h.lastView().wifi.error, std::string(kWifiErrorSetup));
        CHECK_EQ(h.platform.presents.size(), before + 1);
    }
    // Offline: SET UP WIFI (slot 1) samples the battery/USB state too.
    {
        Harness h;
        setClock(h, true, 12, 0);
        h.wifi.setOffline("HOME");
        h.boot();
        openWifi(h);
        CHECK_EQ(h.lastView().wifi.phase, WifiPhase::Offline);
        h.platform.sensors.charger_ok = true;
        h.platform.sensors.external_power = false;
        h.platform.pushTapLogical(Layout::Landscape, kWifiButtonX, kWifiButton1Y);
        h.step();
        CHECK_EQ(h.wifi.start_ble_setup_calls, 1);
        CHECK_EQ(h.wifi.last_ble_request.external_power, false);
        CHECK_EQ(h.lastView().wifi.phase, WifiPhase::BleSetup);
    }
    // Offline RECONNECT (slot 0) -> Connecting, one paint.
    {
        Harness h;
        setClock(h, true, 12, 0);
        h.wifi.setOffline("HOME");
        h.boot();
        openWifi(h);
        const size_t before = h.platform.presents.size();
        h.platform.pushTapLogical(Layout::Landscape, kWifiButtonX, kWifiButton0Y);
        h.step();
        CHECK_EQ(h.wifi.reconnect_calls, 1);
        CHECK_EQ(h.lastView().screen, Screen::Wifi);
        CHECK_EQ(h.lastView().wifi.phase, WifiPhase::Connecting);
        CHECK_EQ(h.platform.presents.size(), before + 1);
    }
    // Offline RECONNECT rejection keeps the phase and shows the error.
    {
        Harness h;
        setClock(h, true, 12, 0);
        h.wifi.setOffline("HOME");
        h.boot();
        openWifi(h);
        h.wifi.reconnect_result = false;
        h.platform.pushTapLogical(Layout::Landscape, kWifiButtonX, kWifiButton0Y);
        h.step();
        CHECK_EQ(h.wifi.reconnect_calls, 1);
        CHECK_EQ(h.lastView().wifi.phase, WifiPhase::Offline);
        CHECK_EQ(h.lastView().wifi.error, std::string(kWifiErrorNoCredentials));
    }
    // Offline FORGET WIFI (slot 2) -> NotConfigured.
    {
        Harness h;
        setClock(h, true, 12, 0);
        h.wifi.setOffline("HOME");
        h.boot();
        openWifi(h);
        h.platform.pushTapLogical(Layout::Landscape, kWifiButtonX, kWifiButton2Y);
        h.step();
        CHECK_EQ(h.wifi.forget_calls, 1);
        CHECK_EQ(h.lastView().wifi.phase, WifiPhase::NotConfigured);
    }
    // Connected: RECONNECT / FORGET WIFI; FORGET failure keeps state + error.
    {
        Harness h;
        setClock(h, true, 12, 0);
        h.wifi.setConnected();
        h.boot();
        openWifi(h);
        CHECK_EQ(h.lastView().wifi.phase, WifiPhase::Connected);
        h.platform.pushTapLogical(Layout::Landscape, kWifiButtonX, kWifiButton0Y);
        h.step();
        CHECK_EQ(h.wifi.reconnect_calls, 1);
        CHECK_EQ(h.lastView().wifi.phase, WifiPhase::Connecting);
    }
    {
        Harness h;
        setClock(h, true, 12, 0);
        h.wifi.setConnected();
        h.boot();
        openWifi(h);
        h.platform.pushTapLogical(Layout::Landscape, kWifiButtonX, kWifiButton1Y);
        h.step();
        CHECK_EQ(h.wifi.forget_calls, 1);
        CHECK_EQ(h.lastView().wifi.phase, WifiPhase::NotConfigured);
    }
    {
        Harness h;
        setClock(h, true, 12, 0);
        h.wifi.setConnected();
        h.boot();
        openWifi(h);
        h.wifi.forget_result = false;
        h.platform.pushTapLogical(Layout::Landscape, kWifiButtonX, kWifiButton1Y);
        h.step();
        CHECK_EQ(h.wifi.forget_calls, 1);
        CHECK_EQ(h.lastView().wifi.phase, WifiPhase::Connected);
        CHECK_EQ(h.lastView().wifi.error, std::string(kWifiErrorForgetFailed));
        CHECK_EQ(h.lastView().wifi.ip, std::string("192.168.1.42"));
    }
    // Ble* pages have no tappable buttons: taps on every slot do nothing.
    for (WifiPhase phase : {WifiPhase::BleSetup, WifiPhase::BleConnecting,
                            WifiPhase::BleFailed}) {
        Harness h;
        setClock(h, true, 12, 0);
        h.wifi.setOffline();
        h.boot();
        h.wifi.setBle(phase, phase == WifiPhase::BleConnecting ? "HOME" : "");
        openWifi(h);
        CHECK_EQ(h.lastView().wifi.phase, phase);
        const size_t before = h.platform.presents.size();
        for (int slot = 0; slot < 3; ++slot) {
            h.platform.pushTapLogical(Layout::Landscape, kWifiButtonX,
                                      kWifiButton0Y + slot * 64);
            h.step();
        }
        CHECK_EQ(h.platform.presents.size(), before);
        CHECK_EQ(h.wifi.start_ble_setup_calls, 0);
        CHECK_EQ(h.wifi.reconnect_calls, 0);
        CHECK_EQ(h.wifi.forget_calls, 0);
        CHECK_EQ(h.wifi.cancel_setup_calls, 0);
    }
}

void testWifiBleCancelAndBack()
{
    // In every Ble* phase AI short is CANCEL: cancelSetup() is called and the
    // screen stays on WIFI, which repaints as the resting list page.
    for (WifiPhase phase : {WifiPhase::BleSetup, WifiPhase::BleConnecting,
                            WifiPhase::BleFailed}) {
        Harness h;
        setClock(h, true, 12, 0);
        h.wifi.setOffline();
        h.boot();
        h.wifi.setNotConfigured();
        h.wifi.setBle(phase, phase == WifiPhase::BleConnecting ? "HOME" : "");
        openWifi(h);
        CHECK_EQ(h.lastView().screen, Screen::Wifi);
        CHECK_EQ(h.lastView().wifi.phase, phase);
        const size_t before = h.platform.presents.size();
        h.platform.push(InputEvent::RefreshPage);
        h.step();
        CHECK_EQ(h.wifi.cancel_setup_calls, 1);
        CHECK_EQ(h.lastView().screen, Screen::Wifi);
        CHECK_EQ(h.lastView().wifi.phase, WifiPhase::NotConfigured);
        CHECK_EQ(h.lastView().wifi.pin, std::string());
        CHECK_EQ(h.platform.presents.size(), before + 1);
    }
    // With stored credentials the cancel rests in Offline with the stored SSID.
    {
        Harness h;
        setClock(h, true, 12, 0);
        h.wifi.setOffline("HOME");
        h.boot();
        h.wifi.setBle(WifiPhase::BleFailed);
        openWifi(h);
        CHECK_EQ(h.lastView().wifi.phase, WifiPhase::BleFailed);
        h.platform.push(InputEvent::RefreshPage);
        h.step();
        CHECK_EQ(h.wifi.cancel_setup_calls, 1);
        CHECK_EQ(h.lastView().screen, Screen::Wifi);
        CHECK_EQ(h.lastView().wifi.phase, WifiPhase::Offline);
        CHECK_EQ(h.lastView().wifi.ssid, std::string("HOME"));
        CHECK_EQ(h.lastView().wifi.pin, std::string());
    }
    // Every other phase: AI short goes BACK to SETTINGS, never cancelSetup.
    for (WifiPhase phase : {WifiPhase::NotConfigured, WifiPhase::Connecting,
                            WifiPhase::Connected, WifiPhase::Offline}) {
        Harness h;
        setClock(h, true, 12, 0);
        h.wifi.setOffline();
        h.boot();
        switch (phase) {
        case WifiPhase::NotConfigured: h.wifi.setNotConfigured(); break;
        case WifiPhase::Connecting: h.wifi.setConnecting(); break;
        case WifiPhase::Connected: h.wifi.setConnected(); break;
        case WifiPhase::Offline: h.wifi.setOffline(); break;
        default: break;
        }
        openWifi(h);
        const size_t before = h.platform.presents.size();
        h.platform.push(InputEvent::RefreshPage);
        h.step();
        CHECK_EQ(h.wifi.cancel_setup_calls, 0);
        CHECK_EQ(h.lastView().screen, Screen::Settings);
        CHECK_EQ(h.lastView().settings_index, 0);
        CHECK_EQ(h.platform.presents.size(), before + 1);
    }
    // Connected token-grace tail (BLE session still up, PIN still set): the
    // page stays the CONNECTED list and AI short is BACK, not CANCEL.
    {
        Harness h;
        setClock(h, true, 12, 0);
        h.wifi.setOffline();
        h.boot();
        h.wifi.setConnected("HOME", "192.168.1.42", "654321");
        openWifi(h);
        CHECK_EQ(h.lastView().screen, Screen::Wifi);
        CHECK_EQ(h.lastView().wifi.phase, WifiPhase::Connected);
        CHECK_EQ(h.lastView().wifi.pin, std::string("654321"));
        const size_t before = h.platform.presents.size();
        h.platform.push(InputEvent::RefreshPage);
        h.step();
        CHECK_EQ(h.wifi.cancel_setup_calls, 0);
        CHECK_EQ(h.lastView().screen, Screen::Settings);
        CHECK_EQ(h.platform.presents.size(), before + 1);
    }
    // WIFI info changes (BLE phase, PIN, error, pin clearing on Connected)
    // trigger exactly one repaint each.
    {
        Harness h;
        setClock(h, true, 12, 0);
        h.wifi.setOffline();
        h.boot();
        h.wifi.setNotConfigured();
        h.wifi.setBle(WifiPhase::BleSetup);
        openWifi(h);
        size_t expected = h.platform.presents.size();

        WifiInfo next = h.wifi.infoWith(WifiPhase::BleConnecting, "HOME");
        next.pin = "123456";
        h.wifi.poll_sequence.push_back(next);
        h.step();
        CHECK_EQ(h.platform.presents.size(), expected + 1);
        CHECK_EQ(h.lastView().wifi.phase, WifiPhase::BleConnecting);
        expected = h.platform.presents.size();
        h.step();
        CHECK_EQ(h.platform.presents.size(), expected);

        next = h.wifi.infoWith(WifiPhase::BleFailed);
        next.pin = "123456";
        next.error = kWifiErrorConnect;
        h.wifi.poll_sequence.push_back(next);
        h.step();
        CHECK_EQ(h.platform.presents.size(), expected + 1);
        CHECK_EQ(h.lastView().wifi.phase, WifiPhase::BleFailed);
        expected = h.platform.presents.size();

        next = h.wifi.infoWith(WifiPhase::Connected, "HOME");
        next.ip = "192.168.1.42";
        next.pin.clear();
        h.wifi.poll_sequence.push_back(next);
        h.step();
        CHECK_EQ(h.platform.presents.size(), expected + 1);
        CHECK_EQ(h.lastView().wifi.phase, WifiPhase::Connected);
        CHECK_EQ(h.lastView().wifi.pin, std::string());
        expected = h.platform.presents.size();

        next = h.wifi.infoWith(WifiPhase::Connected, "HOME");
        next.ip = "192.168.1.42";
        next.pin = "654321";
        h.wifi.poll_sequence.push_back(next);
        h.step();
        CHECK_EQ(h.platform.presents.size(), expected + 1);
        CHECK_EQ(h.lastView().wifi.pin, std::string("654321"));
    }
}

void testRefreshFailureAndRetryBookkeeping()
{
    // Arrival unlock refresh fails once -> retried after ~1 s, bookkeeping is
    // only committed on success, bell plays on success (not on failure).
    Harness h;
    setClock(h, true, 22, 0);
    h.boot();
    openBookIn(h, Layout::Landscape);
    h.platform.push(InputEvent::NextPage);
    h.step();
    h.platform.push(InputEvent::NextPage);
    h.step();
    CHECK_EQ(h.lastView().deck_page, 24);
    CHECK_EQ(h.lastView().arrival_locked, true);

    setClock(h, true, 23, 0);
    h.platform.fail_present_count = 1;
    const size_t cues_before = h.platform.cues.size();
    const size_t presents_before = h.platform.presents.size();
    h.step();
    CHECK_EQ(h.platform.presents.size(), presents_before + 1);
    CHECK_EQ(h.platform.presents.back().ok, false);
    CHECK_EQ(h.platform.cues.size(), cues_before);  // no bell on failed paint

    h.platform.now_us += 500000;
    h.step();
    CHECK_EQ(h.platform.presents.size(), presents_before + 1);  // still waiting

    h.platform.now_us += 600000;
    h.step();
    CHECK_EQ(h.platform.presents.size(), presents_before + 2);
    CHECK_EQ(h.platform.presents.back().ok, true);
    CHECK_EQ(h.lastView().arrival_locked, false);
    CHECK_EQ(h.platform.cues.size(), cues_before + 1);
    CHECK_EQ(h.platform.cues.back(), SoundCue::System);

    h.step();
    CHECK_EQ(h.platform.presents.size(), presents_before + 2);

    // Normal revisit rings once; a revisit whose first paint fails rings once
    // on the successful retry too (same user-visible result).
    h.platform.push(InputEvent::PreviousPage);
    h.step();
    CHECK_EQ(h.lastView().deck_page, 23);
    const size_t revisit_cues = h.platform.cues.size();
    h.platform.push(InputEvent::NextPage);
    h.step();
    CHECK_EQ(h.lastView().deck_page, 24);
    CHECK_EQ(h.platform.cues.size(), revisit_cues + 2);  // key + arrival bell
    CHECK_EQ(h.platform.cues.back(), SoundCue::System);

    h.platform.push(InputEvent::PreviousPage);
    h.step();
    const size_t failed_revisit_cues = h.platform.cues.size();
    h.platform.fail_present_count = 1;
    h.platform.push(InputEvent::NextPage);
    h.step();  // key cue only; paint failed
    CHECK_EQ(h.platform.cues.size(), failed_revisit_cues + 1);
    CHECK_EQ(h.platform.cues.back(), SoundCue::Key);
    const size_t failed_revisit_presents = h.platform.presents.size();
    h.platform.now_us += 1100000;
    h.step();  // retry succeeds and rings
    CHECK_EQ(h.platform.presents.size(), failed_revisit_presents + 1);
    CHECK_EQ(h.lastView().deck_page, 24);
    CHECK_EQ(h.lastView().arrival_locked, false);
    CHECK_EQ(h.platform.cues.size(), failed_revisit_cues + 2);  // key + bell
    CHECK_EQ(h.platform.cues.back(), SoundCue::System);

    // MENU refresh failure: not retried before 1 s; succeeds on retry.
    Harness m;
    setClock(m, true, 12, 0);
    m.boot();
    setClock(m, true, 12, 6);
    m.platform.fail_present_count = 1;
    const size_t base = m.platform.presents.size();
    m.step();
    CHECK_EQ(m.platform.presents.size(), base + 1);
    CHECK_EQ(m.platform.presents.back().ok, false);
    m.platform.now_us += 400000;
    m.step();
    CHECK_EQ(m.platform.presents.size(), base + 1);
    m.platform.now_us += 700000;
    m.step();
    CHECK_EQ(m.platform.presents.size(), base + 2);
    CHECK_EQ(m.platform.presents.back().ok, true);
    m.step();
    CHECK_EQ(m.platform.presents.size(), base + 2);

    // DEVICE refresh every 60 s, sensors read in full mode only.
    Harness d;
    setClock(d, true, 12, 0);
    d.boot();
    openSettings(d);
    d.platform.pushTapLogical(Layout::Landscape, kSettingsDeviceX, kSettingsDeviceY);
    d.step();
    CHECK_EQ(d.lastView().screen, Screen::Device);
    CHECK(!d.platform.sensor_full_calls.empty());
    CHECK_EQ(d.platform.sensor_full_calls.back(), true);
    const size_t device_base = d.platform.presents.size();
    d.platform.now_us += 59LL * 1000000;
    d.step();
    CHECK_EQ(d.platform.presents.size(), device_base);
    d.platform.now_us += 2LL * 1000000;
    d.step();
    CHECK_EQ(d.platform.presents.size(), device_base + 1);
    CHECK_EQ(d.lastView().screen, Screen::Device);

    // DASHBOARD (boot) reads sensors in full mode; MENU status strip reads
    // battery/charger only (not SHT40/IMU).
    Harness menu;
    setClock(menu, true, 12, 0);
    menu.boot();
    CHECK(!menu.platform.sensor_full_calls.empty());
    CHECK_EQ(menu.platform.sensor_full_calls.back(), true);
    enterMenu(menu);
    CHECK(!menu.platform.sensor_full_calls.empty());
    CHECK_EQ(menu.platform.sensor_full_calls.back(), false);
}

void testPowerOffDayNightAndFailure()
{
    // Night page, variant 2, and a failed page refresh must still drop rails.
    Harness h;
    setClock(h, true, 20, 0);
    h.platform.random_value = 2;
    h.boot();
    h.platform.push(InputEvent::EnterDeepSleep);
    h.step();
    h.platform.push(InputEvent::NextPage);
    h.step();
    h.platform.push(InputEvent::RefreshPage);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::PowerOffConfirm);
    h.platform.fail_present_count = 1;
    h.platform.pushTapLogical(Layout::Landscape, kConfirmPowerOffX, kConfirmPowerOffY);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::PoweredOff);
    CHECK_EQ(h.lastView().poweroff_day, false);
    CHECK_EQ(h.lastView().poweroff_variant, 2);
    CHECK_EQ(h.platform.power_off_calls, 1);
    CHECK_EQ(h.wifi.shutdown_calls, 1);
    CHECK_EQ(h.clock.shutdown_calls, 1);
    CHECK_EQ(h.platform.cues.back(), SoundCue::System);
}

void testTapCoordinateTransformAcrossLayouts()
{
    // MENU SETTINGS row tap is logical (400,282) landscape / (400,310) portrait;
    // panel coords differ per layout. App must map them through panelToLogical.
    for (Layout layout : {Layout::Landscape, Layout::Landscape180, Layout::PortraitCW,
                          Layout::PortraitCCW}) {
        Harness h;
        setClock(h, true, 12, 0);
        switch (layout) {
        case Layout::Landscape: h.platform.orientation = Orientation::ArrowDown; break;
        case Layout::Landscape180: h.platform.orientation = Orientation::ArrowUp; break;
        case Layout::PortraitCW: h.platform.orientation = Orientation::ArrowLeft; break;
        case Layout::PortraitCCW: h.platform.orientation = Orientation::ArrowRight; break;
        }
        h.boot();
        CHECK_EQ(h.lastView().layout, layout);
        CHECK_EQ(h.lastView().screen, Screen::Dashboard);
        enterMenu(h);
        const int tap_y = isPortrait(layout) ? kMenuSettingsPortraitY : kMenuSettingsY;
        h.platform.pushTapLogical(layout, kMenuSettingsX, tap_y);
        h.step();
        CHECK_EQ(h.lastView().screen, Screen::Settings);
    }
}

void testStaleDisplayDropsInput()
{
    // HIGH-severity regression: if the POWER OFF? page fails to paint, taps on
    // its row 0 coordinates must NOT execute POWER OFF while the old POWER menu
    // is still on the panel; the retry paints the confirm page first.
    Harness h;
    setClock(h, true, 12, 0);
    h.boot();
    h.platform.push(InputEvent::EnterDeepSleep);
    h.step();
    h.platform.push(InputEvent::NextPage);  // POWER OFF row
    h.step();
    CHECK_EQ(h.lastView().power_menu_index, 1);

    h.platform.fail_present_count = 1;
    h.platform.push(InputEvent::RefreshPage);  // -> POWER OFF?; paint fails
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::PowerOffConfirm);
    CHECK_EQ(h.lastView().poweroff_index, 1);
    CHECK_EQ(h.platform.presents.back().ok, false);
    const size_t p = h.platform.presents.size();

    // All stale-window inputs are ignored, including the row-0 tap that would
    // otherwise bypass the confirmation page.
    h.platform.pushTapLogical(Layout::Landscape, kConfirmPowerOffX, kConfirmPowerOffY);
    h.step();
    CHECK_EQ(h.platform.power_off_calls, 0);
    CHECK_EQ(h.platform.presents.size(), p);
    h.platform.push(InputEvent::RefreshPage);
    h.step();
    CHECK_EQ(h.platform.power_off_calls, 0);
    CHECK_EQ(h.platform.presents.size(), p);
    h.platform.push(InputEvent::NextPage);
    h.step();
    CHECK_EQ(h.platform.presents.size(), p);

    // Retry paints the confirm page; then input is live again.
    h.platform.now_us += 1100000;
    h.step();
    CHECK_EQ(h.platform.presents.size(), p + 1);
    CHECK_EQ(h.lastView().screen, Screen::PowerOffConfirm);
    CHECK_EQ(h.lastView().poweroff_index, 1);
    h.platform.pushTapLogical(Layout::Landscape, kConfirmPowerOffX, kConfirmPowerOffY);
    h.step();
    CHECK_EQ(h.platform.power_off_calls, 1);

    // Same stale-window protection for WIFI: SETTINGS -> WIFI paint fails;
    // tapping the SETTINGS row position must not hit WIFI's FORGET button.
    Harness w;
    setClock(w, true, 12, 0);
    w.boot();
    openSettings(w);
    w.wifi.state = WifiInfo{};
    w.wifi.state.phase = WifiPhase::Offline;
    w.wifi.state.ssid = "HomeNet";
    w.platform.fail_present_count = 1;
    w.platform.pushTapLogical(Layout::Landscape, kSettingsWifiX, kSettingsWifiY);
    w.step();
    CHECK_EQ(w.lastView().screen, Screen::Wifi);
    CHECK_EQ(w.platform.presents.back().ok, false);
    const size_t wp = w.platform.presents.size();
    w.platform.pushTapLogical(Layout::Landscape, kSettingsAboutX, kSettingsForgetOverlapY);
    w.step();  // ABOUT position on SETTINGS, FORGET slot on WIFI: must be dropped
    CHECK_EQ(w.wifi.forget_calls, 0);
    CHECK_EQ(w.platform.presents.size(), wp);
    w.platform.now_us += 1100000;
    w.step();  // retry paints WIFI
    CHECK_EQ(w.platform.presents.size(), wp + 1);
    CHECK_EQ(w.lastView().screen, Screen::Wifi);
    CHECK_EQ(w.wifi.forget_calls, 0);
    w.platform.pushTapLogical(Layout::Landscape, kSettingsAboutX, kSettingsForgetOverlapY);
    w.step();  // now the FORGET slot is really visible and live
    CHECK_EQ(w.wifi.forget_calls, 1);
}

void testOrientationReadFailureRetries()
{
    // A single failed I2C read when handling OrientationChanged must not leave
    // the layout stuck; a short retry in step() applies the new orientation.
    Harness h;
    setClock(h, true, 12, 0);
    h.boot();
    CHECK_EQ(h.lastView().layout, Layout::Landscape);
    const size_t before = h.platform.presents.size();

    h.platform.orientation = Orientation::ArrowRight;
    h.platform.orientation_fail_count = 1;
    h.platform.push(InputEvent::OrientationChanged);
    h.step();
    CHECK_EQ(h.platform.presents.size(), before);
    CHECK_EQ(h.lastView().layout, Layout::Landscape);

    h.platform.now_us += 250000;
    h.step();
    CHECK_EQ(h.platform.presents.size(), before + 1);
    CHECK_EQ(h.lastView().screen, Screen::Dashboard);
    CHECK_EQ(h.lastView().layout, Layout::PortraitCCW);
    h.step();
    CHECK_EQ(h.platform.presents.size(), before + 1);

    // Boot read failure: boot in landscape, then pick up the real portrait
    // orientation on the retry instead of waiting for a physical rotation.
    Harness b;
    setClock(b, true, 12, 0);
    b.platform.orientation = Orientation::ArrowRight;
    b.platform.orientation_ok = false;
    b.boot();
    CHECK_EQ(b.lastView().layout, Layout::Landscape);
    const size_t b_presents = b.platform.presents.size();
    b.platform.orientation_ok = true;
    b.platform.now_us += 250000;
    b.step();
    CHECK_EQ(b.platform.presents.size(), b_presents + 1);
    CHECK_EQ(b.lastView().layout, Layout::PortraitCCW);
    CHECK_EQ(b.lastView().screen, Screen::Dashboard);
}

void testArrivalBellAcrossPaths()
{
    const auto count_system = [](const Harness &h) {
        size_t n = 0;
        for (SoundCue cue : h.platform.cues) {
            if (cue == SoundCue::System) ++n;
        }
        return n;
    };
    auto go_to_arrival_locked = [](Harness &h) {
        openBookIn(h, Layout::Landscape);
        h.platform.push(InputEvent::NextPage);
        h.step();
        h.platform.push(InputEvent::NextPage);
        h.step();
    };

    // 23:00 unlock painted first by OrientationChanged: ring once; rotating
    // again while already unlocked must not ring.
    Harness h;
    setClock(h, true, 22, 0);
    h.boot();
    go_to_arrival_locked(h);
    CHECK_EQ(h.lastView().deck_page, 24);
    CHECK_EQ(h.lastView().arrival_locked, true);
    const size_t h_sys = count_system(h);
    setClock(h, true, 23, 0);
    h.platform.orientation = Orientation::ArrowRight;
    h.platform.push(InputEvent::OrientationChanged);
    h.step();
    CHECK_EQ(h.lastView().layout, Layout::PortraitCCW);
    CHECK_EQ(h.lastView().arrival_locked, false);
    CHECK_EQ(count_system(h), h_sys + 1);
    CHECK_EQ(h.platform.cues.back(), SoundCue::System);
    h.platform.orientation = Orientation::ArrowDown;
    h.platform.push(InputEvent::OrientationChanged);
    h.step();
    CHECK_EQ(h.lastView().layout, Layout::Landscape);
    CHECK_EQ(count_system(h), h_sys + 1);
    h.step();
    CHECK_EQ(count_system(h), h_sys + 1);

    // 23:00 unlock first painted by a stale-display retry: the failed paint
    // requests the bell, and the 1 s retry rings once on success.
    Harness s;
    setClock(s, true, 22, 0);
    s.boot();
    go_to_arrival_locked(s);
    const size_t s_sys = count_system(s);
    setClock(s, true, 23, 0);
    s.platform.fail_present_count = 1;
    s.step();
    CHECK_EQ(s.platform.presents.back().ok, false);
    CHECK_EQ(count_system(s), s_sys);
    s.platform.now_us += 1100000;
    s.step();
    CHECK_EQ(s.platform.presents.back().ok, true);
    CHECK_EQ(s.lastView().arrival_locked, false);
    CHECK_EQ(count_system(s), s_sys + 1);
    s.step();
    CHECK_EQ(count_system(s), s_sys + 1);

    // 23:00 unlock first painted by OrientationChanged in a stale window (the
    // periodic check was skipped because the previous paint failed): rings once.
    Harness j;
    setClock(j, true, 22, 0);
    j.boot();
    go_to_arrival_locked(j);
    j.platform.orientation = Orientation::ArrowRight;
    j.platform.fail_present_count = 1;
    j.platform.push(InputEvent::OrientationChanged);
    j.step();  // 22:xx: orientation repaint fails; display becomes stale
    CHECK_EQ(j.platform.presents.back().ok, false);
    CHECK_EQ(j.platform.presents.back().view.layout, Layout::PortraitCCW);
    CHECK_EQ(j.lastView().arrival_locked, true);
    const size_t j_sys = count_system(j);
    setClock(j, true, 23, 0);
    j.platform.orientation = Orientation::ArrowDown;
    j.platform.push(InputEvent::OrientationChanged);
    j.step();  // stale retry not due yet; orientation renders unlocked directly
    CHECK_EQ(j.platform.presents.back().ok, true);
    CHECK_EQ(j.lastView().layout, Layout::Landscape);
    CHECK_EQ(j.lastView().arrival_locked, false);
    CHECK_EQ(count_system(j), j_sys + 1);
    CHECK_EQ(j.platform.cues.back(), SoundCue::System);
    const size_t j_presents = j.platform.presents.size();
    j.step();
    CHECK_EQ(j.platform.presents.size(), j_presents);
    CHECK_EQ(count_system(j), j_sys + 1);

    // Pending IMU retry fires at 23:00 before step()'s arrival check: the
    // orientation-retry paint is the first unlocked paint and rings once.
    Harness k;
    setClock(k, true, 22, 0);
    k.boot();
    go_to_arrival_locked(k);
    const size_t k_sys = count_system(k);
    const size_t k_presents = k.platform.presents.size();
    k.platform.orientation = Orientation::ArrowRight;
    k.platform.orientation_fail_count = 1;
    k.platform.push(InputEvent::OrientationChanged);
    k.step();  // IMU read fails; no present, retry scheduled
    CHECK_EQ(k.platform.presents.size(), k_presents);
    CHECK_EQ(count_system(k), k_sys);
    setClock(k, true, 23, 0);
    k.platform.now_us += 250000;
    k.step();  // orientation retry paints unlocked before the arrival check
    CHECK_EQ(k.platform.presents.size(), k_presents + 1);
    CHECK_EQ(k.platform.presents.back().ok, true);
    CHECK_EQ(k.lastView().layout, Layout::PortraitCCW);
    CHECK_EQ(k.lastView().arrival_locked, false);
    CHECK_EQ(count_system(k), k_sys + 1);
    const size_t k_after = k.platform.presents.size();
    k.step();
    CHECK_EQ(k.platform.presents.size(), k_after);
    CHECK_EQ(count_system(k), k_sys + 1);

    // Orientation paint fails at 22:59 (stale); the 23:00 retry is the first
    // unlocked paint and rings once.
    Harness t;
    setClock(t, true, 22, 0);
    t.boot();
    go_to_arrival_locked(t);
    t.platform.orientation = Orientation::ArrowRight;
    t.platform.fail_present_count = 1;
    t.platform.push(InputEvent::OrientationChanged);
    t.step();
    CHECK_EQ(t.platform.presents.back().ok, false);
    const size_t t_sys = count_system(t);
    setClock(t, true, 23, 0);
    t.platform.now_us += 1100000;
    t.step();  // stale retry paints the unlocked arrival page
    CHECK_EQ(t.platform.presents.back().ok, true);
    CHECK_EQ(t.lastView().layout, Layout::PortraitCCW);
    CHECK_EQ(t.lastView().arrival_locked, false);
    CHECK_EQ(count_system(t), t_sys + 1);
    t.step();
    CHECK_EQ(count_system(t), t_sys + 1);

    // POWER menu CANCEL return repaints the arrival page silently even when
    // 23:00 passed while the menu was open; a later visit rings again.
    Harness c;
    setClock(c, true, 22, 0);
    c.boot();
    go_to_arrival_locked(c);
    c.platform.push(InputEvent::EnterDeepSleep);
    c.step();
    CHECK_EQ(c.lastView().screen, Screen::PowerMenu);
    setClock(c, true, 23, 0);
    c.platform.push(InputEvent::NextPage);
    c.step();
    c.platform.push(InputEvent::NextPage);
    c.step();
    CHECK_EQ(c.lastView().power_menu_index, 2);
    const size_t c_sys = count_system(c);
    const size_t c_cues = c.platform.cues.size();
    c.platform.push(InputEvent::RefreshPage);
    c.step();
    CHECK_EQ(c.lastView().screen, Screen::LightDay);
    CHECK_EQ(c.lastView().deck_page, 24);
    CHECK_EQ(c.lastView().arrival_locked, false);
    CHECK_EQ(count_system(c), c_sys);
    CHECK_EQ(c.platform.cues.size(), c_cues + 1);  // AI key only
    CHECK_EQ(c.platform.cues.back(), SoundCue::Key);
    c.step();
    CHECK_EQ(count_system(c), c_sys);
    c.platform.push(InputEvent::PreviousPage);
    c.step();
    c.platform.push(InputEvent::NextPage);
    c.step();
    CHECK_EQ(c.lastView().deck_page, 24);
    CHECK_EQ(count_system(c), c_sys + 1);
    CHECK_EQ(c.platform.cues.back(), SoundCue::System);
}

void testDashboardPageAndRefresh()
{
    Harness h;
    setClock(h, true, 12, 34, true);
    h.clock.config_state.refresh_minutes = 1;
    h.platform.sensors.sht_ok = true;
    h.platform.sensors.temperature_c = 22.4F;
    h.platform.sensors.humidity_percent = 46.0F;
    h.platform.sensors.battery_ok = true;
    h.platform.sensors.battery_percent = 84;
    h.boot();
    CHECK_EQ(h.lastView().screen, Screen::Dashboard);

    CHECK_EQ(h.lastView().time.refresh_minutes, 1);
    CHECK_EQ(h.lastView().dashboard_refresh_key, 12 * 60 + 34);
    CHECK_EQ(h.lastView().sensors.sht_ok, true);
    CHECK(!h.platform.sensor_full_calls.empty());
    CHECK_EQ(h.platform.sensor_full_calls.back(), true);
    const size_t after_enter = h.platform.presents.size();

    // Same minute/bucket and unchanged settings: no repaint.
    h.step();
    CHECK_EQ(h.platform.presents.size(), after_enter);

    // Next minute with refresh=1 triggers exactly one repaint.
    setClock(h, true, 12, 35, true);
    h.step();
    CHECK_EQ(h.platform.presents.size(), after_enter + 1);
    CHECK_EQ(h.lastView().clock.local.minute, 35);
    h.step();
    CHECK_EQ(h.platform.presents.size(), after_enter + 1);

    // NTP status change repaints even inside the same minute bucket.
    setClock(h, true, 12, 35, false);
    h.step();
    CHECK_EQ(h.platform.presents.size(), after_enter + 2);
    CHECK_EQ(h.lastView().clock.sntp_synced, false);
    setClock(h, true, 12, 35, true);
    h.step();
    CHECK_EQ(h.platform.presents.size(), after_enter + 3);

    // Timezone offset change repaints.
    h.clock.config_state.utc_offset_minutes = 330;
    h.step();
    CHECK_EQ(h.platform.presents.size(), after_enter + 4);
    CHECK_EQ(h.lastView().time.utc_offset_minutes, 330);

    // AI short returns to MENU.
    h.platform.push(InputEvent::RefreshPage);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::Menu);

    // Invalid time: refresh falls back to uptime buckets of the configured size.
    Harness inv;
    setClock(inv, false, 0, 0);
    inv.clock.config_state.refresh_minutes = 5;
    inv.boot();
    inv.platform.now_us = 0;
    CHECK_EQ(inv.lastView().screen, Screen::Dashboard);
    CHECK_EQ(inv.lastView().clock.valid, false);
    const size_t inv_enter = inv.platform.presents.size();
    inv.platform.now_us += 299999999;
    inv.step();
    CHECK_EQ(inv.platform.presents.size(), inv_enter);
    inv.platform.now_us += 1;
    inv.step();
    CHECK_EQ(inv.platform.presents.size(), inv_enter + 1);
}

void testTimeInfoReadOnly()
{
    Harness h;
    setClock(h, true, 12, 0);
    h.wifi.setOffline("HOME");
    h.boot();
    CHECK_EQ(h.lastView().screen, Screen::Dashboard);
    openSettings(h);

    const int start_ble = h.wifi.start_ble_setup_calls;
    const int cancel = h.wifi.cancel_setup_calls;
    const int reconnect = h.wifi.reconnect_calls;
    const int forget = h.wifi.forget_calls;
    const int shutdown = h.wifi.shutdown_calls;
    const int set_config = h.clock.set_config_calls;

    // SETTINGS row 1 (TIME) enters the read-only TIME info page; no WiFi
    // action is triggered and no session is started.
    h.platform.pushTapLogical(Layout::Landscape, kSettingsTimeX, kSettingsTimeY);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::TimeInfo);
    CHECK(std::string(screenName(Screen::TimeInfo)) == "TIME");
    CHECK_EQ(h.lastView().settings_index, 1);
    CHECK_EQ(h.lastView().time.utc_offset_minutes, kDefaultUtcOffsetMinutes);
    CHECK_EQ(h.lastView().time.refresh_minutes, kDefaultTimeRefreshMinutes);
    CHECK_EQ(h.wifi.start_ble_setup_calls, start_ble);
    CHECK_EQ(h.wifi.cancel_setup_calls, cancel);
    CHECK_EQ(h.wifi.reconnect_calls, reconnect);
    CHECK_EQ(h.wifi.forget_calls, forget);
    CHECK_EQ(h.wifi.shutdown_calls, shutdown);
    CHECK_EQ(h.clock.set_config_calls, set_config);
    CHECK_EQ(h.lastView().wifi.phase, WifiPhase::Offline);

    // Taps, UP/DOWN and swipes are ignored on TIME INFO: no repaint, no sound.
    const size_t presents = h.platform.presents.size();
    const size_t cues = h.platform.cues.size();
    h.platform.pushTapLogical(Layout::Landscape, 400, 240);
    h.step();
    h.platform.pushTapLogical(Layout::Landscape, 248, 258);  // WIFI button slot
    h.step();
    h.platform.push(InputEvent::NextPage);
    h.step();
    h.platform.push(InputEvent::PreviousPage);
    h.step();
    h.platform.push(InputEvent::SwipeLeft);
    h.step();
    h.platform.push(InputEvent::SwipeRight);
    h.step();
    CHECK_EQ(h.platform.presents.size(), presents);
    CHECK_EQ(h.platform.cues.size(), cues);
    CHECK_EQ(h.lastView().screen, Screen::TimeInfo);
    CHECK_EQ(h.wifi.start_ble_setup_calls, start_ble);
    CHECK_EQ(h.wifi.cancel_setup_calls, cancel);
    CHECK_EQ(h.wifi.reconnect_calls, reconnect);
    CHECK_EQ(h.wifi.forget_calls, forget);

    // AI short returns to SETTINGS row 1.
    h.platform.push(InputEvent::RefreshPage);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::Settings);
    CHECK_EQ(h.lastView().settings_index, 1);
    CHECK_EQ(h.platform.presents.size(), presents + 1);

    // POWER menu opened from TIME INFO: CANCEL returns to TIME INFO (not
    // SETTINGS) and keeps the row.
    h.platform.pushTapLogical(Layout::Landscape, kSettingsTimeX, kSettingsTimeY);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::TimeInfo);
    h.platform.push(InputEvent::EnterDeepSleep);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::PowerMenu);
    h.platform.push(InputEvent::NextPage);
    h.step();
    h.platform.push(InputEvent::NextPage);
    h.step();
    CHECK_EQ(h.lastView().power_menu_index, 2);
    h.platform.push(InputEvent::RefreshPage);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::TimeInfo);
    CHECK_EQ(h.lastView().settings_index, 1);
    CHECK_EQ(h.wifi.start_ble_setup_calls, start_ble);
    CHECK_EQ(h.wifi.cancel_setup_calls, cancel);
    CHECK_EQ(h.wifi.reconnect_calls, reconnect);
    CHECK_EQ(h.wifi.forget_calls, forget);
    CHECK_EQ(h.wifi.shutdown_calls, shutdown);
    CHECK_EQ(h.platform.enter_sleep_calls, 0);
    CHECK_EQ(h.platform.power_off_calls, 0);

    // Changing the Clock config updates what the read-only page renders (no
    // device-side editing; InkPost writes it).
    h.clock.config_state.utc_offset_minutes = 330;
    h.clock.config_state.ntp_server1 = "time.example.com";
    h.clock.config_state.ntp_server2.clear();
    h.clock.config_state.refresh_minutes = 15;
    h.platform.push(InputEvent::RefreshPage);
    h.step();  // back to SETTINGS
    h.platform.pushTapLogical(Layout::Landscape, kSettingsTimeX, kSettingsTimeY);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::TimeInfo);
    CHECK_EQ(h.lastView().time.utc_offset_minutes, 330);
    CHECK_EQ(h.lastView().time.ntp_server1, std::string("time.example.com"));
    CHECK_EQ(h.lastView().time.ntp_server2, std::string());
    CHECK_EQ(h.lastView().time.refresh_minutes, 15);
    CHECK_EQ(h.clock.set_config_calls, set_config);
}

void testSleepAndPowerOffFromBlePage()
{
    // SLEEP from the BLE pairing page still runs the existing power sequence:
    // SLEEP page -> system beep -> wifi shutdown -> clock shutdown -> HAL.
    {
        Harness h;
        setClock(h, true, 12, 0);
        h.wifi.setNotConfigured();
        h.boot();
        CHECK_EQ(h.lastView().screen, Screen::Wifi);
        CHECK_EQ(h.lastView().wifi.phase, WifiPhase::BleSetup);
        h.platform.push(InputEvent::EnterDeepSleep);
        h.step();
        CHECK_EQ(h.lastView().screen, Screen::PowerMenu);
        h.platform.push(InputEvent::RefreshPage);  // SLEEP (default)
        h.step();
        CHECK_EQ(h.lastView().screen, Screen::Sleeping);
        CHECK_EQ(h.platform.enter_sleep_calls, 1);
        CHECK_EQ(h.lan.shutdown_calls, 1);
        CHECK_EQ(h.wifi.shutdown_calls, 1);
        CHECK_EQ(h.clock.shutdown_calls, 1);
        const int i_page = lastCallIndex(h.platform.calls, "present:SLEEP");
        const int i_sound = lastCallIndex(h.platform.calls, "sound:system");
        const int i_lan = lastCallIndex(h.platform.calls, "lan_shutdown");
        const int i_wifi = lastCallIndex(h.platform.calls, "wifi_shutdown");
        const int i_clock = lastCallIndex(h.platform.calls, "clock_shutdown");
        const int i_sleep = lastCallIndex(h.platform.calls, "enterDeepSleep");
        CHECK(i_page >= 0);
        CHECK(i_sound > i_page);
        CHECK(i_lan > i_sound);
        CHECK(i_wifi > i_lan);
        CHECK(i_clock > i_wifi);
        CHECK(i_sleep > i_clock);
    }
    // POWER OFF from the BLE pairing page: confirming still shuts down BLE/WiFi
    // and SNTP before dropping the rails.
    {
        Harness h;
        setClock(h, true, 12, 0);
        h.wifi.setNotConfigured();
        h.boot();
        CHECK_EQ(h.lastView().wifi.phase, WifiPhase::BleSetup);
        h.platform.push(InputEvent::EnterDeepSleep);
        h.step();
        h.platform.push(InputEvent::NextPage);  // POWER OFF row
        h.step();
        h.platform.push(InputEvent::RefreshPage);  // POWER OFF? confirm
        h.step();
        CHECK_EQ(h.lastView().screen, Screen::PowerOffConfirm);
        h.platform.pushTapLogical(Layout::Landscape, kConfirmPowerOffX, kConfirmPowerOffY);
        h.step();
        CHECK_EQ(h.lastView().screen, Screen::PoweredOff);
        CHECK_EQ(h.platform.power_off_calls, 1);
        CHECK_EQ(h.lan.shutdown_calls, 1);
        CHECK_EQ(h.wifi.shutdown_calls, 1);
        CHECK_EQ(h.clock.shutdown_calls, 1);
        const int i_page = lastCallIndex(h.platform.calls, "present:POWER OFF");
        const int i_delay = lastCallIndex(h.platform.calls, "delay:400");
        const int i_sound = lastCallIndex(h.platform.calls, "sound:system");
        const int i_lan = lastCallIndex(h.platform.calls, "lan_shutdown");
        const int i_wifi = lastCallIndex(h.platform.calls, "wifi_shutdown");
        const int i_clock = lastCallIndex(h.platform.calls, "clock_shutdown");
        const int i_power = lastCallIndex(h.platform.calls, "powerOff");
        CHECK(i_page >= 0);
        CHECK(i_delay > i_page);
        CHECK(i_sound > i_delay);
        CHECK(i_lan > i_sound);
        CHECK(i_wifi > i_lan);
        CHECK(i_clock > i_wifi);
        CHECK(i_power > i_clock);
    }
}

void testLanPumpAndTimeInfo()
{
    Harness h;
    setClock(h, true, 12, 0);
    h.wifi.setConnected("HomeNet", "192.168.1.42");
    h.wifi.rssi_value = -55;
    h.platform.sensors.battery_ok = true;
    h.platform.sensors.battery_percent = 84;
    h.platform.sensors.charger_ok = true;
    h.platform.sensors.external_power = true;
    h.boot();

    CHECK(h.lan.poll_calls >= 1);
    CHECK_EQ(h.lan.last_observation.wifi_connected, true);
    CHECK_EQ(h.lan.last_observation.ssid, std::string("HomeNet"));
    CHECK_EQ(h.lan.last_observation.ip, std::string("192.168.1.42"));
    CHECK_EQ(h.lan.last_observation.rssi_ok, true);
    CHECK_EQ(h.lan.last_observation.rssi, -55);
    CHECK_EQ(h.lan.last_observation.battery_ok, true);
    CHECK_EQ(h.lan.last_observation.battery_percent_ok, true);
    CHECK_EQ(h.lan.last_observation.battery_percent, 84);
    CHECK_EQ(h.lan.last_observation.charging, true);
    CHECK_EQ(h.lan.last_observation.external_power, true);
    CHECK(h.lan.last_observation.uptime_s > 0);
    CHECK_EQ(h.lan.complete_calls, 0);

    // Missing charger/RSSI readings are reported as unavailable, not faked.
    h.platform.sensors.charger_ok = false;
    h.platform.sensors.external_power = true;
    h.wifi.rssi_ok = false;
    h.step();
    CHECK_EQ(h.lan.last_observation.charging, false);
    CHECK_EQ(h.lan.last_observation.external_power, false);
    CHECK_EQ(h.lan.last_observation.rssi_ok, false);

    // A valid LAN PUT is applied by the main task through Clock::setConfig,
    // SNTP is serviced before the response completes, and completion is
    // reported only afterwards.
    TimeConfig requested;
    requested.utc_offset_minutes = 330;
    requested.ntp_server1 = "time.example.com";
    requested.ntp_server2.clear();
    requested.refresh_minutes = 15;
    h.lan.pending_configs.push_back(requested);
    const int set_before = h.clock.set_config_calls;
    const int service_before = h.clock.service_calls;
    h.step();
    CHECK_EQ(h.clock.set_config_calls, set_before + 1);
    CHECK_EQ(h.lan.complete_calls, 1);
    CHECK_EQ(h.lan.last_complete_ok, true);
    CHECK(h.lan.last_applied == requested);
    CHECK(h.clock.config_state == requested);
    CHECK(h.clock.service_calls > service_before);
    CHECK_EQ(h.clock.last_connected, true);
    CHECK_EQ(h.lastView().time.utc_offset_minutes, 330);

    // Save failure: completion reports false/error and the old config stays.
    h.clock.set_config_result = false;
    h.clock.set_config_error = kTimeErrorSave;
    const TimeConfig old = h.clock.config_state;
    h.lan.pending_configs.push_back(requested);
    h.step();
    CHECK_EQ(h.lan.complete_calls, 2);
    CHECK_EQ(h.lan.last_complete_ok, false);
    CHECK_EQ(h.lan.last_error, std::string(kTimeErrorSave));
    CHECK(h.clock.config_state == old);
    h.clock.set_config_result = true;
    h.clock.set_config_error.clear();

    // TIME info page stays read-only but repaints when a LAN-updated config
    // arrives while the page is open.
    openSettings(h);
    h.platform.pushTapLogical(Layout::Landscape, kSettingsTimeX, kSettingsTimeY);
    h.step();
    CHECK_EQ(h.lastView().screen, Screen::TimeInfo);
    const size_t before = h.platform.presents.size();
    TimeConfig second;
    second.utc_offset_minutes = -300;
    second.ntp_server1 = "pool.ntp.org";
    second.ntp_server2 = "ntp.aliyun.com";
    second.refresh_minutes = 30;
    h.lan.pending_configs.push_back(second);
    h.step();
    CHECK_EQ(h.platform.presents.size(), before + 1);
    CHECK_EQ(h.lastView().screen, Screen::TimeInfo);
    CHECK(h.lastView().time == second);
    CHECK_EQ(h.lan.complete_calls, 3);
    // Unchanged config: no extra repaint.
    h.step();
    CHECK_EQ(h.platform.presents.size(), before + 1);
}

}  // namespace

int main()
{
    testBootAndMenu();
    testMenuNavigationAndGeometry();
    testSoundToggle();
    testLightDayAndArrivalLock();
    testAboutDeckEntry();
    testSwipeLayoutMapping();
    testSettingsSwipeIgnored();
    testPowerMenuConfirmAndPowerOff();
    testDeepSleepFlow();
    testEnterDeepSleepSyncsOrientation();
    testBootBleAutoEntry();
    testWifiButtonsAndSetupStart();
    testWifiBleCancelAndBack();
    testRefreshFailureAndRetryBookkeeping();
    testPowerOffDayNightAndFailure();
    testTapCoordinateTransformAcrossLayouts();
    testStaleDisplayDropsInput();
    testOrientationReadFailureRetries();
    testArrivalBellAcrossPaths();
    testDashboardPageAndRefresh();
    testTimeInfoReadOnly();
    testSleepAndPowerOffFromBlePage();
    testLanPumpAndTimeInfo();

    if (g_failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("test_app: all checks passed\n");
    return 0;
}
