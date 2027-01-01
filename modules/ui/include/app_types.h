#pragma once

#include <cstdint>
#include <string>

#include "time_settings.h"
#include "wall_clock.h"
#include "wifi_types.h"

constexpr size_t kLogicalBytes = 96000;  // 800x480 or 480x800 at 2bpp

enum class Layout { Landscape, Landscape180, PortraitCW, PortraitCCW };

enum class Screen {
    Menu,
    LightDay,
    Dashboard,
    Settings,
    TimeSetup,
    Wifi,
    Device,
    About,
    PowerMenu,
    PowerOffConfirm,
    Sleeping,
    PoweredOff,
};

enum class Orientation {
    Unknown,
    ArrowUp,
    ArrowDown,
    ArrowLeft,
    ArrowRight,
    FaceUp,
    FaceDown,
};

// Application-level input vocabulary. The production platform maps the HAL
// AppEvent enum into this type; host tests feed it directly.
enum class InputEvent {
    PreviousPage,
    NextPage,
    RefreshPage,
    OrientationChanged,
    ClockMinuteTick,
    EnterDeepSleep,
    SwipeLeft,
    SwipeRight,
    Tap,
};

enum class SoundCue { Tap, Key, System };

struct TapPoint {
    uint16_t x = 0;
    uint16_t y = 0;
};

struct SensorSnapshot {
    bool battery_ok = false;
    int battery_percent = 0;
    bool charger_ok = false;
    bool external_power = false;
    bool sht_ok = false;
    float temperature_c = 0.0F;
    float humidity_percent = 0.0F;
    bool imu_ok = false;
    Orientation orientation = Orientation::Unknown;
};

struct TimeSetupView {
    bool active = false;
    bool saved = false;
    bool timed_out = false;
    std::string error;
    std::string ap_ssid;
};

// Complete description of one frame. The renderer is a pure function of this
// view (plus the assets-partition frames), which keeps dynamic pages and status strips
// testable on the host.
struct AppView {
    Screen screen = Screen::Menu;
    Layout layout = Layout::Landscape;
    int menu_index = 0;
    int settings_index = 0;
    int poweroff_index = 1;  // 0 = POWER OFF, 1 = CANCEL (default)
    int power_menu_index = 0;  // 0 = SLEEP (default), 1 = POWER OFF, 2 = CANCEL
    int deck_page = 0;
    bool sound_enabled = true;
    bool arrival_locked = false;
    bool poweroff_day = false;
    int poweroff_variant = 0;
    WifiInfo wifi;
    SensorSnapshot sensors;
    ClockSnapshot clock;
    TimeConfig time;
    int dashboard_refresh_key = 0;
    TimeSetupView time_setup;
};

inline const char *screenName(Screen screen)
{
    switch (screen) {
    case Screen::Menu: return "MENU";
    case Screen::LightDay: return "A LIGHT-DAY OF FACTS";
    case Screen::Dashboard: return "DASHBOARD";
    case Screen::Settings: return "SETTINGS";
    case Screen::TimeSetup: return "TIME SETUP";
    case Screen::PowerMenu: return "POWER";
    case Screen::Wifi: return "WIFI";
    case Screen::Device: return "DEVICE";
    case Screen::About: return "ABOUT";
    case Screen::PowerOffConfirm: return "POWER OFF?";
    case Screen::Sleeping: return "SLEEP";
    case Screen::PoweredOff: return "POWER OFF";
    }
    return "?";
}

inline const char *layoutName(Layout layout)
{
    switch (layout) {
    case Layout::Landscape: return "landscape";
    case Layout::Landscape180: return "landscape 180";
    case Layout::PortraitCW: return "portrait CW";
    case Layout::PortraitCCW: return "portrait CCW";
    }
    return "?";
}

inline const char *orientationName(Orientation orientation)
{
    switch (orientation) {
    case Orientation::ArrowUp: return "arrow up";
    case Orientation::ArrowDown: return "arrow down";
    case Orientation::ArrowLeft: return "arrow left";
    case Orientation::ArrowRight: return "arrow right";
    case Orientation::FaceUp: return "face up";
    case Orientation::FaceDown: return "face down";
    case Orientation::Unknown: return "unknown";
    }
    return "unknown";
}

inline bool isPortrait(Layout layout)
{
    return layout == Layout::PortraitCW || layout == Layout::PortraitCCW;
}
