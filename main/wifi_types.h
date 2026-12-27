#pragma once

#include <cstdint>
#include <string>

// Setup access point: SSID is unique per device, derived from the last 3 bytes
// of the Wi-Fi STA MAC, e.g. INKSTICK-99151C. The setup password is shared.
constexpr char kWifiSetupSsidPrefix[] = "INKSTICK-";
constexpr char kWifiSetupPassword[] = "lightday";
constexpr char kWifiSetupHost[] = "192.168.4.1";
constexpr char kWifiSetupUrl[] = "http://192.168.4.1";

// User-facing error strings shared by the portal, /status JSON and UI.
constexpr char kWifiErrorConnect[] = "COULD NOT CONNECT";
constexpr char kWifiErrorSave[] = "CREDENTIALS NOT SAVED";
constexpr char kWifiErrorSetup[] = "SETUP FAILED";
constexpr char kWifiErrorBusy[] = "CONNECT IN PROGRESS";
constexpr char kWifiErrorSsid[] = "INVALID NETWORK NAME";
constexpr char kWifiErrorPassword[] = "PASSWORD MUST BE 8+ CHARS";
constexpr char kWifiErrorNoCredentials[] = "NO WIFI CONFIGURED";
constexpr char kWifiErrorForgetFailed[] = "COULD NOT FORGET WIFI";

enum class WifiPhase : uint8_t {
    NotConfigured,  // no credentials stored
    Connecting,     // trying stored / submitted credentials
    Connected,      // STA got an IP
    Setup,          // SoftAP + portal active, waiting for the phone
    Failed,         // setup attempt failed; AP + portal still active for retry
    Offline,        // credentials stored but not connected; AP is off
};

struct WifiInfo {
    WifiPhase phase = WifiPhase::NotConfigured;
    bool ap_active = false;
    // SoftAP SSID while the setup portal is active (Setup / Connecting / Failed
    // during provisioning); empty otherwise. The WIFI Setup page uses this for
    // the QR code and "JOIN <AP>" instruction, so it must not be mixed with the
    // STA target/stored SSID below.
    std::string ap_ssid;
    // STA target/stored/active SSID for the list-style phases and /status.
    std::string ssid;
    std::string ip;
    std::string error;

    bool operator==(const WifiInfo &other) const
    {
        return phase == other.phase && ap_active == other.ap_active &&
               ap_ssid == other.ap_ssid && ssid == other.ssid && ip == other.ip &&
               error == other.error;
    }
    bool operator!=(const WifiInfo &other) const { return !(*this == other); }
};

// Snapshot of the unified setup portal's TIME tab. The AP/HTTP session itself
// is still owned by WifiService; this is the time-save state that App/UI need.
struct SetupPortalInfo {
    bool active = false;
    bool save_pending = false;
    bool saved = false;
    bool timed_out = false;
    std::string error;

    bool operator==(const SetupPortalInfo &other) const
    {
        return active == other.active && save_pending == other.save_pending &&
               saved == other.saved && timed_out == other.timed_out &&
               error == other.error;
    }
    bool operator!=(const SetupPortalInfo &other) const { return !(*this == other); }
};

inline const char *wifi_phase_name(WifiPhase phase)
{
    switch (phase) {
    case WifiPhase::NotConfigured: return "not_configured";
    case WifiPhase::Connecting: return "connecting";
    case WifiPhase::Connected: return "connected";
    case WifiPhase::Setup: return "setup";
    case WifiPhase::Failed: return "failed";
    case WifiPhase::Offline: return "offline";
    }
    return "unknown";
}
