#pragma once

#include <memory>

#include "wifi_types.h"

// Start options for a BLE pairing session. The power source is sampled once
// when the session starts: on USB power the session has no timeout; on battery
// it has a 180 s inactivity limit plus a 600 s hard cap.
struct BleSetupRequest {
    bool external_power = false;
};

// Deep WiFi provisioning module seam. Callers (App) only see a thread-safe
// snapshot and lifecycle/action commands. ESP-IDF WiFi/NimBLE events, the
// network_provisioning manager (SESSION_ONLY), SRP6a PIN/salt/verifier, the
// device-token endpoint, NVS credentials/token, retries, timeouts and
// teardown ordering all live behind this interface.
//
// Online reconfiguration is not supported: BLE starts only while the phase is
// NotConfigured or Offline. A connected device must FORGET WIFI first.
class WifiService {
public:
    virtual ~WifiService() = default;

    // Initializes ESP-IDF WiFi/NVS/event loop and starts connecting with any
    // stored credentials. Returns false when the service cannot be used.
    virtual bool init() = 0;

    // Main-task pump: drains queued driver/BLE events, applies timeouts and
    // executes teardown/connect actions. Must only be called from the main task.
    virtual void poll() = 0;

    // Thread-safe snapshot for the UI.
    virtual WifiInfo info() const = 0;

    // Main-task RSSI query for the currently connected AP, in dBm. Returns
    // false when not Connected or while a BLE provisioning session owns the
    // STA (or the driver rejects the query); callers must not fake 0 dBm.
    virtual bool rssi(int &dbm) const = 0;

    // Main-task actions. Each applies its state transition synchronously and
    // returns false when it was rejected or failed (info().error explains).
    // startBleSetup starts a BLE pairing session (random PIN on screen); it is
    // rejected from Connecting / Connected.
    virtual bool startBleSetup(const BleSetupRequest &request = BleSetupRequest{}) = 0;
    // Cancels the BLE setup session (BLE stops, state returns to the resting
    // Offline / NotConfigured state for the stored credentials). No-op while
    // already Connected.
    virtual void cancelSetup() = 0;
    virtual bool reconnect() = 0;
    virtual bool forget() = 0;

    // Stops any BLE session and the WiFi driver (called before sleep/power
    // off). Idempotent.
    virtual void shutdown() = 0;
};

std::unique_ptr<WifiService> createWifiService();
