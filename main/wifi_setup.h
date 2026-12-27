#pragma once

#include <functional>
#include <memory>
#include <string>

#include "time_settings.h"
#include "wifi_types.h"

// Setup-portal launch options. Both WiFi provisioning and TIME settings use the
// same SoftAP/HTTP portal; this selects the initial tab and supplies the TIME
// tab's current values + main-task apply callback.
struct SetupPortalRequest {
    bool default_time_tab = false;
    TimeConfig time_current;
    std::function<bool(const TimeConfig &config, std::string &error)> time_apply;
};

// Deep WiFi provisioning module seam. Callers (App, portal HTTP) only see a
// thread-safe snapshot and lifecycle/action commands. ESP-IDF WiFi
// events, AP/STA mode changes, captive HTTP/DNS, NVS credentials, retries,
// timeouts and teardown ordering all live behind this interface.
class WifiService {
public:
    virtual ~WifiService() = default;

    // Initializes ESP-IDF WiFi/NVS/event loop and starts connecting with any
    // stored credentials. Returns false when the service cannot be used.
    virtual bool init() = 0;

    // Main-task pump: drains queued driver/portal events, applies timeouts and
    // executes teardown/connect actions. Must only be called from the main task.
    virtual void poll() = 0;

    // Thread-safe snapshot for the UI and the portal /status handler.
    virtual WifiInfo info() const = 0;

    // Main-task actions. Each applies its state transition synchronously and
    // returns false when it was rejected or failed (info().error explains).
    virtual bool startSetup(const SetupPortalRequest &request = SetupPortalRequest{}) = 0;
    // Snapshot of the TIME tab's save state for the active setup portal.
    virtual SetupPortalInfo setupPortalInfo() const = 0;
    virtual void cancelSetup() = 0;
    virtual bool reconnect() = 0;
    virtual bool forget() = 0;

    // Stops portal/AP/HTTP/DNS and the WiFi driver (called before sleep/power
    // off). Idempotent.
    virtual void shutdown() = 0;
};

std::unique_ptr<WifiService> createWifiService();
