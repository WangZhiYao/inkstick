#pragma once

#include <cstdint>
#include <string>

// Data crossing the LAN seam.
//
// `LanObservation` is what the main task samples from the existing seams
// (AppPlatform::readSensors(false), WifiService::info()/rssi(), Clock::config())
// and hands to LanService::poll(). `LanIdentity` is immutable device identity
// owned by the LAN adapter (STA MAC rule + firmware version). `LanStatus` is the
// merged snapshot kept behind the thread-safe HTTP snapshot; the pure protocol
// layer serializes it to JSON.

struct LanObservation {
    uint64_t uptime_s = 0;

    bool wifi_connected = false;
    std::string ssid;
    std::string ip;
    bool rssi_ok = false;
    int rssi = 0;

    bool battery_ok = false;
    bool battery_percent_ok = false;
    int battery_percent = 0;
    bool charging = false;
    bool external_power = false;
};

struct LanIdentity {
    std::string device_id;
    std::string model;
    std::string fw;
};

struct LanStatus {
    LanIdentity identity;
    LanObservation observed;
};
