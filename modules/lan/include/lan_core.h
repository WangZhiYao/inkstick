#pragma once

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>

#include "lan_protocol.h"
#include "lan_types.h"
#include "time_settings.h"

// Pure LAN request/snapshot core. Main task calls poll()/completeTimeConfig()
// (via LanService); the HTTP adapter calls handle() from the server task.
// handle() only parses, checks auth, enqueues a validated time config and waits
// for the main task's Clock::setConfig result; GET handlers only read the
// thread-safe status/time snapshots. No NVS / GPIO / I2C / Clock calls here.
//
// Shutdown wakes a handler blocked on a time-config save; it responds
// 500 SETTINGS NOT SAVED (never a fake success).

struct LanHttpRequest {
    std::string method;
    std::string path;
    bool has_token_header = false;
    std::string token;
    std::string body;
};

struct LanHttpResponse {
    int status = 500;
    std::string body;
    // Short internal reason for the adapter log (never the token or body).
    std::string reason;
};

class LanCore {
public:
    explicit LanCore(LanIdentity identity);

    // Main task: token cache + snapshots + pending config handoff.
    void refreshToken(const std::string &token);
    void clearToken();
    // Publishes the latest observation/time config snapshot and returns one
    // pending validated time config when a PUT is waiting for application.
    void poll(const LanObservation &observation, const TimeConfig &config,
              bool &has_pending_config, TimeConfig &pending_config);
    // Main task: result of Clock::setConfig for the pending request. The HTTP
    // response is released only after this call.
    void completeTimeConfig(bool ok, const std::string &error,
                            const TimeConfig &applied);

    void shutdown();
    bool shuttingDown() const;

    // HTTP server task.
    LanHttpResponse handle(const LanHttpRequest &request, uint32_t timeout_ms = 5000);

    LanIdentity identity() const { return identity_; }

private:
    LanHttpResponse handleImmediate(const LanHttpRequest &request) const;
    LanHttpResponse handleTimePut(const TimeConfig &config, uint32_t timeout_ms);

    const LanIdentity identity_;
    LanTokenCache token_cache_;

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    LanStatus status_;
    TimeConfig config_;
    bool shutting_down_ = false;

    // Single pending time-config application (the HTTP server handles one
    // request at a time; a second request waits for the slot).
    bool pending_valid_ = false;
    bool pending_taken_ = false;
    bool pending_done_ = false;
    bool pending_ok_ = false;
    std::string pending_error_;
    TimeConfig pending_config_;
    TimeConfig pending_applied_;
};
