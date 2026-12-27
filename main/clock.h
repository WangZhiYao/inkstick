#pragma once

#include <memory>
#include <string>

#include "time_settings.h"
#include "wall_clock.h"

// Deep module seam: the application only asks for a clock snapshot and asks
// the service to start/shut down SNTP and to read/update the persisted time
// settings (UTC offset, NTP servers, DASHBOARD-page refresh interval). RTC I/O, the
// NVS flags/settings, demo-epoch seeding and SNTP live behind this interface
// (production adapter: EspClock).
class Clock {
public:
    virtual ~Clock() = default;

    // Reads the RTC, seeds the far-past demo sentinel if invalid, loads the
    // trust flag. Safe to call once at boot.
    virtual bool init() = 0;

    // Reads the RTC and returns a complete snapshot (local time, arrival lock,
    // deck start hour, power-off day/night, MENU refresh key).
    virtual ClockSnapshot snapshot() = 0;

    // Current persisted/active time settings.
    virtual TimeConfig config() const = 0;

    // Validates, persists to NVS and applies the settings. On failure `error`
    // receives a user-facing kTimeError* string and the old config stays
    // active. SNTP server changes are picked up by the next service() call.
    virtual bool setConfig(const TimeConfig &config, std::string &error) = 0;

    // Starts SNTP when WiFi is connected, and restarts it with the configured
    // servers whenever they changed. Safe to call repeatedly.
    virtual void service(bool wifi_connected) = 0;

    // Stops SNTP before deep sleep / power off.
    virtual void shutdown() = 0;
};

std::unique_ptr<Clock> createClockService();
