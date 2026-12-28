#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "wifi_types.h"

// Pure WiFi provisioning state machine. No ESP-IDF dependencies: the ESP
// adapter feeds driver/portal events with a monotonic clock and executes the
// returned actions from the main task, reporting the few asynchronous results
// (NVS save, connect-request failure, setup-service start failure) back.
//
// One instance is the single owner of:
//   - phases (NotConfigured / Connecting / Connected / Setup / Failed / Offline),
//   - stored / pending / active credentials (never mixed),
//   - retry attempts (3 total for boot / reconnect / post-drop; none for portal
//     attempts, which go straight to Failed with the portal kept open),
//   - per-attempt connect/DHCP timeout, setup inactivity timeout (180 s) and
//     setup hard cap (600 s),
//   - stale-event guards (events are only accepted when an attempt is really in
//     flight / a link is really connected),
//   - portal activity / AP SSID snapshot for WifiInfo.

// User-facing errors produced by the core that are not shared portal strings
// (those live in wifi_types.h).

// Tunables (also the production defaults; tests may override via WifiCoreConfig
// or use the defaults and drive the clock explicitly).
constexpr int64_t kWifiSetupInactivityTimeoutUs = 180LL * 1000 * 1000;  // 3 min idle
constexpr int64_t kWifiSetupHardCapUs = 600LL * 1000 * 1000;            // 10 min AP
constexpr int64_t kWifiConnectTimeoutUs = 20LL * 1000 * 1000;           // assoc + DHCP
constexpr int64_t kWifiRetryDelayUs = 300LL * 1000;                     // retry backoff
constexpr int64_t kWifiReconnectDisconnectTimeoutUs = 1500LL * 1000;    // wait ack
constexpr int kWifiMaxConnectAttempts = 3;                              // initial + 2

struct WifiCredentials {
    std::string ssid;
    std::string password;

    bool empty() const { return ssid.empty(); }
    bool operator==(const WifiCredentials &other) const
    {
        return ssid == other.ssid && password == other.password;
    }
    bool operator!=(const WifiCredentials &other) const { return !(*this == other); }
};

struct WifiCoreConfig {
    int64_t setup_inactivity_timeout_us = kWifiSetupInactivityTimeoutUs;
    int64_t setup_hard_cap_us = kWifiSetupHardCapUs;
    int64_t connect_timeout_us = kWifiConnectTimeoutUs;
    int64_t retry_delay_us = kWifiRetryDelayUs;
    int64_t reconnect_disconnect_timeout_us = kWifiReconnectDisconnectTimeoutUs;
    int max_attempts = kWifiMaxConnectAttempts;
};

enum class WifiEventType {
    StaDisconnected,  // driver/WIFI_EVENT_STA_DISCONNECTED (reason)
    GotIp,            // IP_EVENT_STA_GOT_IP (ip)
    PortalConnect,    // phone submitted credentials on the portal
};

struct WifiEvent {
    WifiEventType type = WifiEventType::StaDisconnected;
    int reason = 0;
    std::string ip;
    WifiCredentials creds;
    // Driver events are stamped by the adapter with the connect generation
    // current when they were enqueued; late events from an older association
    // are ignored. 0 means "unstamped" (pure host tests / synthetic events).
    uint32_t generation = 0;

    static WifiEvent disconnected(int reason);
    static WifiEvent gotIp(std::string ip);
    static WifiEvent portalConnect(std::string ssid, std::string password);
};

// Explicit effects for the ESP adapter. All AP/portal/HTTP/DNS/NVS/STA
// teardown, start and connect operations are driven by these actions on the
// main task; the core never touches hardware or NVS itself.
enum class WifiActionType {
    ApplyStaConfig,      // program STA config with `creds` (full 32B SSID / 64B PSK)
    ConnectSta,          // esp_wifi_connect()
    DisconnectSta,       // esp_wifi_disconnect()
    ClearStaConfig,      // wipe STA config (forget)
    StartSetupServices,  // SoftAP + HTTP + DNS; failure reported via onSetupStartFailed()
    StopSetupServices,   // HTTP + DNS stopped, AP off, STA-only mode restored
    RestoreStaMode,      // ensure STA-only mode and WiFi started (setup-start rollback)
    SaveCredentials,     // persist `creds` to NVS; result reported via onSaveResult()
    StopWifiDriver,      // stop/deinit WiFi driver (shutdown)
};

struct WifiAction {
    WifiActionType type = WifiActionType::ConnectSta;
    WifiCredentials creds;

    static WifiAction simple(WifiActionType type);
    static WifiAction withCredentials(WifiActionType type, const WifiCredentials &creds);
};

// Why a result happened. Used by the adapter for precise logging and by tests
// to assert the exact transition without guessing from timing.
enum class WifiNotice {
    None,
    // setup lifecycle
    SetupStarted,
    SetupStartFailed,
    SetupCancelled,
    CancelIgnoredConnected,  // cancel arrived after Connected: safe no-op
    // portal connect attempts
    PortalConnectAccepted,
    PortalConnectIgnored,    // busy (attempt in flight) or portal not active
    StaConnected,
    SaveFailed,
    // connection failures / retries
    StaDropped,              // connected link dropped -> reconnect attempt 1
    RetryScheduled,          // non-portal attempt failed; retry pending
    AttemptsExhausted,       // non-portal attempts exhausted -> Offline
    PortalAttemptFailed,     // portal attempt failed -> Failed, AP/portal stays
    ConnectTimeout,          // per-attempt assoc/DHCP timeout (check phase/attempt)
    // setup timers
    SetupIdleTimeout,        // 180 s without any HTTP request
    SetupHardCapTimeout,     // 600 s since AP start (even with activity)
    // reconnect
    ReconnectDisconnectTimeout,  // disconnect ack wait elapsed; proceeding
    ReconnectRequested,
    ReconnectRejected,       // no stored credentials
    // other commands
    CredentialsForgotten,
    Shutdown,
};

struct WifiResult {
    std::vector<WifiAction> actions;
    WifiNotice notice = WifiNotice::None;
    bool ok = true;
    int attempt = 0;  // 1-based attempt associated with the notice (0 if n/a)
};

class WifiCore {
public:
    explicit WifiCore(WifiCoreConfig config = WifiCoreConfig{});

    // Setup SoftAP SSID (INKSTICK-<MAC>) for WifiInfo::ap_ssid while the portal
    // is active. Set once during init before boot()/initFailed().
    void setApSsid(std::string ap_ssid);

    // ---- lifecycle / commands (main task only) -----------------------------
    // Starts the boot auto-connect episode when stored credentials exist.
    WifiResult boot(int64_t now_us, const WifiCredentials &stored);
    // Marks the service unusable after an ESP init failure (Offline/NotConfigured
    // + kWifiErrorSetup, no actions).
    WifiResult initFailed(const WifiCredentials &stored);

    WifiResult startSetup(int64_t now_us);
    // Rollback after StartSetupServices failed: restores STA mode/start, keeps
    // stored credentials, phase Offline/NotConfigured, error kWifiErrorSetup.
    WifiResult onSetupStartFailed();
    WifiResult cancelSetup();
    WifiResult reconnect(int64_t now_us);
    WifiResult forget();
    WifiResult shutdown();
    // ---- asynchronous inputs -------------------------------------------------
    WifiResult handleEvent(const WifiEvent &event, int64_t now_us);
    // The adapter failed to apply the STA config / issue esp_wifi_connect().
    // ApplyStaConfig failure is reported with config_failed=true so the next
    // retry re-applies the credentials before ConnectSta (the driver may still
    // hold an empty/old STA config after a rejected set_config).
    WifiResult onConnectActionFailed(int64_t now_us, bool config_failed = false);
    // Result of the SaveCredentials action emitted after a portal GOT_IP.
    WifiResult onSaveResult(bool saved);
    // Drains timers (connect timeout, retry delay, setup idle / hard cap).
    // last_activity_us is the monotonic timestamp of the last portal HTTP request
    // (0 when no portal request has happened).
    WifiResult poll(int64_t now_us, int64_t last_activity_us);

    // Records a user-facing error without changing state (e.g. NVS erase failed
    // in forget()).
    void noteError(const std::string &error);

    // ---- observation ---------------------------------------------------------
    // Snapshot derived from core state; the adapter publishes a copy under its
    // own mutex so HTTP /status and the UI can read it from other tasks.
    WifiInfo info() const;
    int attemptNumber() const { return attempt_; }
    int maxAttempts() const { return config_.max_attempts; }
    uint32_t connectGeneration() const { return connect_generation_; }
    bool hasStoredCredentials() const { return !stored_.ssid.empty(); }
    bool portalActive() const { return portal_active_; }

private:
    WifiResult attemptFailed(int64_t now_us, bool disconnect_needed, bool timed_out);
    void pushConnect(WifiResult &result);
    std::string displaySsid() const;
    void clearAttemptState();
    void clearPortalState();

    WifiCoreConfig config_;
    std::string ap_ssid_;

    // Credential sets are intentionally separate: stored = last committed NVS
    // credentials; pending = portal submission awaiting save; active = the
    // credentials of the current attempt.
    WifiCredentials stored_;
    WifiCredentials pending_;
    WifiCredentials active_;

    WifiPhase phase_ = WifiPhase::NotConfigured;
    bool portal_active_ = false;
    bool in_flight_ = false;           // connect request outstanding
    bool awaiting_disconnect_ = false; // reconnect wants disconnect ack first
    bool retry_pending_ = false;       // waiting retry_delay before next connect
    bool retry_apply_config_ = false;  // retry must re-send ApplyStaConfig first
    uint32_t connect_generation_ = 1;  // increments whenever ConnectSta is emitted
    bool saving_ = false;              // portal GOT_IP accepted; waiting for NVS
    bool shutdown_done_ = false;

    int attempt_ = 0;  // 1..max_attempts, 0 = idle
    int64_t attempt_started_us_ = 0;
    int64_t retry_at_us_ = 0;
    int64_t reconnect_deadline_us_ = 0;
    int64_t setup_started_us_ = 0;
    int64_t last_activity_us_ = 0;

    std::string pending_ip_;  // held between GOT_IP and save result
    std::string ip_;          // exposed only while phase_ == Connected
    std::string error_;
    std::string failed_ssid_;  // attempted SSID shown while phase_ == Failed
};
