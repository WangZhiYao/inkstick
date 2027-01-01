#pragma once

#include <cstdint>
#include <string>

// Device identity and BLE pairing naming.
//   BLE broadcast name: kDeviceNamePrefix + last 3 bytes of the Wi-Fi STA MAC
//   as uppercase hex (e.g. INKSTICK-99151C).
//   device_id:          kDeviceIdPrefix + all 6 MAC bytes as lowercase hex
//   (e.g. inkstick-aabbccddeeff).
// The SRP6a username is fixed for every device; the per-session PIN is six
// digits (leading zeros allowed) shown on the device screen.
constexpr char kDeviceNamePrefix[] = "INKSTICK-";
constexpr char kDeviceIdPrefix[] = "inkstick-";
constexpr char kProvUsername[] = "inkpost";
constexpr int kBlePinDigits = 6;
constexpr int kBlePinSaltLen = 16;

// User-facing error strings shared by the core state machine and the UI.
constexpr char kWifiErrorConnect[] = "COULD NOT CONNECT";
constexpr char kWifiErrorSave[] = "CREDENTIALS NOT SAVED";
constexpr char kWifiErrorSetup[] = "SETUP FAILED";
constexpr char kWifiErrorNoCredentials[] = "NO WIFI CONFIGURED";
constexpr char kWifiErrorForgetFailed[] = "COULD NOT FORGET WIFI";
// Online reconfiguration is rejected: BLE only starts from NotConfigured /
// Offline; a connected device must be forgotten first.
constexpr char kWifiErrorForgetFirst[] = "FORGET WIFI FIRST";
constexpr char kWifiErrorBusy[] = "CONNECT IN PROGRESS";

enum class WifiPhase : uint8_t {
    NotConfigured,  // no credentials stored
    Connecting,     // STA connecting with stored credentials (boot/reconnect)
    Connected,      // STA got an IP (may still have a BLE token-grace session)
    Offline,        // credentials stored but not connected
    BleSetup,       // BLE pairing session up, waiting for the phone
    BleConnecting,  // phone submitted credentials; manager connecting to `ssid`
    BleFailed,      // provisioning connect failed; BLE session + PIN kept for retry
};

struct WifiInfo {
    WifiPhase phase = WifiPhase::NotConfigured;
    // STA target/stored/active SSID. BleSetup / BleFailed expose an empty SSID;
    // BleConnecting exposes the attempted SSID (UI shows CONNECTING TO <SSID>).
    std::string ssid;
    // Only ever populated while Connected.
    std::string ip;
    // User-facing error row (non-empty on failures such as SETUP FAILED or
    // CREDENTIALS NOT SAVED).
    std::string error;
    // Six-digit pairing PIN while a BLE session is active (BleSetup /
    // BleConnecting / BleFailed, and the token-grace tail of Connected); empty
    // once the BLE session has stopped. Never logged.
    std::string pin;
    // BLE broadcast name (INKSTICK-xxxxxx); known from init onward.
    std::string ble_name;

    bool operator==(const WifiInfo &other) const
    {
        return phase == other.phase && ssid == other.ssid && ip == other.ip &&
               error == other.error && pin == other.pin && ble_name == other.ble_name;
    }
    bool operator!=(const WifiInfo &other) const { return !(*this == other); }
};

inline const char *wifi_phase_name(WifiPhase phase)
{
    switch (phase) {
    case WifiPhase::NotConfigured: return "not_configured";
    case WifiPhase::Connecting: return "connecting";
    case WifiPhase::Connected: return "connected";
    case WifiPhase::Offline: return "offline";
    case WifiPhase::BleSetup: return "ble_setup";
    case WifiPhase::BleConnecting: return "ble_connecting";
    case WifiPhase::BleFailed: return "ble_failed";
    }
    return "unknown";
}
