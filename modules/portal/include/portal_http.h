#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "time_settings.h"
#include "wifi_types.h"

// Unified setup portal HTTP server (WiFi + TIME tabs), scan endpoint and DNS
// task. Owned by the ESP WiFi adapter and started/stopped only from the main
// task.
//
// Threading contract: HTTP handlers run on the httpd task and only
//   - refresh the portal activity timestamp (g_last_activity_us),
//   - read a thread-safe WifiInfo snapshot through Hooks::info(),
//   - validate input and enqueue connect requests through Hooks::submit(),
//   - validate TIME forms and enqueue them under the time-save mutex.
// They never change WiFi state, NVS credentials, Clock config or AP/portal
// lifecycle; TIME saves are applied on the main task through pollTime(). The
// only driver call made off the main task is the blocking scan used by /scan;
// teardown always happens after httpd_stop() has joined the HTTP task.
class PortalHttp {
public:
    struct Hooks {
        // Thread-safe current snapshot (WifiService::info()).
        std::function<WifiInfo()> info;
        // Enqueues a validated portal connect request for the main task; returns
        // false when the portal is no longer accepting input.
        std::function<bool(const std::string &ssid, const std::string &password)> submit;
        // True between accepting /connect and the main task publishing the
        // resulting state; /scan and another /connect must not slip into that
        // window and interrupt the queued association.
        std::function<bool()> connectPending;
        // SoftAP SSID for the page placeholders/instructions.
        std::string ap_ssid;
        // lwIP interface name of the AP netif, used to bind the HTTP server to
        // the setup interface. Empty means default (all-interface) binding.
        std::string ap_ifname;
        // Unified setup portal: serves /wifi and /time pages with tabs. The
        // root path opens the entry tab; both tabs stay functional.
        bool default_time_tab = false;
        TimeConfig time_current;
        // Called from the main task through pollTime(), never from the HTTP
        // task. Empty hook makes /time/save fail with SETTINGS NOT SAVED.
        std::function<bool(const TimeConfig &config, std::string &error)> time_apply;
    };

    PortalHttp();
    ~PortalHttp();
    PortalHttp(const PortalHttp &) = delete;
    PortalHttp &operator=(const PortalHttp &) = delete;

    // Starts the HTTP server, the portal DNS task and the 404 captive redirect.
    // Returns false when the HTTP server (the portal itself) cannot start; a
    // DNS failure is logged and degrades to manual-URL access only. Idempotent.
    bool start(const Hooks &hooks);
    // Stops HTTP first, then DNS, with bounded waits. Safe to call repeatedly.
    void stop();
    // Main-task pump: applies any queued TIME-tab save through Hooks::time_apply.
    void pollTime();

    bool running() const;
    // Thread-safe TIME-tab snapshot for App/UI (active/save_pending/saved/error).
    SetupPortalInfo timeInfo() const;
    // Monotonic timestamp (esp_timer_get_time) of the last HTTP request,
    // including 404 captive probes. 0 before the first request.
    int64_t lastActivityUs() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
