#pragma once

#include <atomic>
#include <string>

#include "clock.h"

struct timeval;

// Production Clock adapter: PCF8563 RTC (UTC) + NVS trust flag + SNTP.
//
// Created through createClockService() (clock.h). Keep a single live instance:
// the SNTP sync callback is a C trampoline into the active instance.
class EspClock : public Clock {
public:
    EspClock();
    ~EspClock() override;

    // Reads the RTC and the persisted trust flag, seeds the far-past sentinel
    // when the RTC is invalid/legacy-untrusted, and clears stale trust. Safe to
    // call once at boot after app_main has initialized NVS and sticky_rtc_init.
    bool init() override;

    // Reads the RTC per call and returns a complete snapshot; RTC failures yield
    // an invalid snapshot with the MENU refresh key falling back to uptime.
    ClockSnapshot snapshot() override;

    TimeConfig config() const override;
    bool setConfig(const TimeConfig &config, std::string &error) override;

    // Starts SNTP when WiFi is connected and restarts it if the configured
    // servers changed. Safe to call repeatedly.
    void service(bool wifi_connected) override;

    // Stops SNTP before deep sleep / power off. Idempotent.
    void shutdown() override;

private:
    static void sntpSyncCallback(struct timeval *tv);
    void handleSntpSync(struct timeval *tv);

    std::atomic<bool> time_trusted_{false};
    std::atomic<bool> sntp_synced_{false};
    bool sntp_started_ = false;
    TimeConfig config_;
    // lwIP's SNTP keeps raw pointers to server-name strings; keep the active
    // names in stable members until esp_netif_sntp_deinit() has stopped it.
    std::string active_ntp_[2];
};
