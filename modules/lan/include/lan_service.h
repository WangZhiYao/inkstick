#pragma once

#include <memory>
#include <string>

#include "lan_types.h"
#include "time_settings.h"

// Deep LAN module seam. Callers (App) only observe the device in the main task
// and apply a pending time config through Clock::setConfig. HTTP server, mDNS
// responder, NVS token reads, request parsing and thread-safe snapshots live
// behind this interface (production adapter: EspLan in esp_lan.cpp).
class LanService {
public:
    virtual ~LanService() = default;

    // Starts the HTTP server (port 80) and mDNS responder; called from the
    // main task after WiFi and Clock init. `initial_config` seeds the GET
    // /api/v1/config/time snapshot so it never reports defaults before the
    // first main-task poll. Returns false when the HTTP server could not be
    // started (mDNS failure is logged but still allows HTTP service).
    virtual bool init(const TimeConfig &initial_config) = 0;

    // Main-task pump. Refreshes the auth token cache from NVS, publishes the
    // status/time snapshots served by GET, and returns true when a validated
    // PUT /api/v1/config/time waits for Clock::setConfig. The PUT response is
    // held until completeTimeConfig() is called.
    virtual bool poll(const LanObservation &observation, const TimeConfig &config,
                      TimeConfig &pending_config) = 0;

    // Main-task result of Clock::setConfig for the pending request.
    virtual void completeTimeConfig(bool ok, const std::string &error,
                                    const TimeConfig &applied) = 0;

    // Stops HTTP server and mDNS before sleep/power-off hands over to the power
    // HAL. Idempotent; any waiting PUT returns 500 SETTINGS NOT SAVED.
    virtual void shutdown() = 0;
};

std::unique_ptr<LanService> createLanService();
