#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "wifi_types.h"

// Pure WiFi provisioning state machine. No ESP-IDF dependencies: the ESP
// adapter feeds driver/BLE events with a monotonic clock and executes the
// returned actions from the main task, reporting the few asynchronous results
// (NVS save, connect-request failure, BLE-service start failure) back.
//
// One instance is the single owner of:
//   - phases (NotConfigured / Connecting / Connected / Offline / BleSetup /
//     BleConnecting / BleFailed),
//   - stored / pending / active credentials (never mixed),
//   - the BLE pairing session (PIN, activity timers, secure-session flag,
//     token grace),
//   - retry attempts (3 total for boot / reconnect / post-drop; BLE failures
//     do not auto-retry: the BLE session stays up in BleFailed for the phone
//     to pick another network),
//   - per-attempt connect/DHCP timeout (20 s), retry backoff (300 ms),
//     reconnect disconnect-ack wait (1.5 s),
//   - BLE timeouts: battery 180 s idle (exempt once the secure session is
//     established) + 600 s hard cap; USB has no limit. After a successful
//     connection the BLE session stays up for the device-token endpoint and
//     stops ~500 ms after the token is issued, or 30 s after Connected if the
//     token was never fetched (device stays Connected; pairing incomplete),
//   - stale-event guards (events are only accepted when an attempt is really in
//     flight / a link is really connected / a BLE session is really active).

// Tunables (also the production defaults; tests may override via WifiCoreConfig
// or use the defaults and drive the clock explicitly).
constexpr int64_t kBleIdleTimeoutUs = 180LL * 1000 * 1000;        // 3 min idle
constexpr int64_t kBleHardCapUs = 600LL * 1000 * 1000;            // 10 min cap
constexpr int64_t kBleTokenTimeoutUs = 30LL * 1000 * 1000;        // wait for token
constexpr int64_t kBleTokenStopDelayUs = 500LL * 1000;            // after token
constexpr int64_t kWifiConnectTimeoutUs = 20LL * 1000 * 1000;     // assoc + DHCP
constexpr int64_t kWifiRetryDelayUs = 300LL * 1000;               // retry backoff
constexpr int64_t kWifiReconnectDisconnectTimeoutUs = 1500LL * 1000;  // wait ack
constexpr int kWifiMaxConnectAttempts = 3;                        // initial + 2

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
    int64_t ble_idle_timeout_us = kBleIdleTimeoutUs;
    int64_t ble_hard_cap_us = kBleHardCapUs;
    int64_t ble_token_timeout_us = kBleTokenTimeoutUs;
    int64_t ble_token_stop_delay_us = kBleTokenStopDelayUs;
    int64_t connect_timeout_us = kWifiConnectTimeoutUs;
    int64_t retry_delay_us = kWifiRetryDelayUs;
    int64_t reconnect_disconnect_timeout_us = kWifiReconnectDisconnectTimeoutUs;
    int max_attempts = kWifiMaxConnectAttempts;
};

enum class WifiEventType {
    StaDisconnected,  // driver/WIFI_EVENT_STA_DISCONNECTED (reason); ignored during BLE
    GotIp,            // IP_EVENT_STA_GOT_IP (ip); ignored during BLE
    BleCredReceived,  // provisioning manager received credentials from the phone
    BleCredFailed,    // manager exhausted wifi_conn_attempts for those credentials
    BleConnected,     // manager got an IP; carries `ip` and a fresh 64-hex `token`
    BleSecureSession, // SRP6a secure session established (exempts idle timeout)
    BleTokenIssued,   // the device-token endpoint served the token to the phone
    BleStoreFailedIssued,  // the device-token endpoint served STORE_FAILED
};

struct WifiEvent {
    WifiEventType type = WifiEventType::StaDisconnected;
    int reason = 0;
    std::string ip;
    WifiCredentials creds;
    std::string token;  // 64-char lowercase hex, only for BleConnected
    // Driver events are stamped by the adapter with the connect generation
    // current when they were enqueued; late events from an older association
    // are ignored. 0 means "unstamped" (pure host tests / synthetic events).
    uint32_t generation = 0;

    static WifiEvent disconnected(int reason);
    static WifiEvent gotIp(std::string ip);
    static WifiEvent bleCredReceived(std::string ssid, std::string password);
    static WifiEvent bleCredFailed();
    static WifiEvent bleConnected(std::string ip, std::string token);
    static WifiEvent bleSecureSession();
    static WifiEvent bleTokenIssued();
    static WifiEvent bleStoreFailedIssued();
};

// Explicit effects for the ESP adapter. All BLE/NVS/STA teardown, start and
// connect operations are driven by these actions on the main task; the core
// never touches hardware or NVS itself.
enum class WifiActionType {
    ApplyStaConfig,        // program STA config with `creds` (full 32B SSID / 64B PSK)
    ConnectSta,            // esp_wifi_connect()
    DisconnectSta,         // esp_wifi_disconnect()
    ClearStaConfig,        // wipe STA config (forget)
    StartBleServices,      // start network_provisioning BLE session; failure -> onBleStartFailed()
    StopBleServices,       // our StopBleProvisioning: manager deinit, restore RAM storage, STA mode
    ResetBleProvisioningState,  // network_prov_mgr_reset_wifi_sm_state_on_failure()
    SaveCredentials,       // atomically persist wifi_ssid + wifi_pass + device_token (one commit)
    StopWifiDriver,        // stop/deinit WiFi driver (shutdown)
};

struct WifiAction {
    WifiActionType type = WifiActionType::ConnectSta;
    WifiCredentials creds;
    std::string token;  // only for SaveCredentials

    static WifiAction simple(WifiActionType type);
    static WifiAction withCredentials(WifiActionType type, const WifiCredentials &creds);
    static WifiAction saveCredentials(const WifiCredentials &creds, const std::string &token);
};

// Why a result happened. Used by the adapter for precise logging and by tests
// to assert the exact transition without guessing from timing.
enum class WifiNotice {
    None,
    // BLE session lifecycle
    BleStarted,
    BleStartFailed,
    BleStartRejected,        // rejected from Connecting/Connected
    BleCancelled,
    CancelIgnoredConnected,  // cancel arrived after Connected: safe no-op
    // BLE provisioning events
    BleCredsAccepted,
    BleCredsIgnored,         // not in BleSetup/BleFailed or empty SSID
    BleCredFailed,           // -> BleFailed, ResetBleProvisioningState emitted
    BleTokenIssued,          // accepted; 500 ms stop grace scheduled
    BleTokenStop,            // token grace elapsed -> StopBleServices (stays Connected)
    BleTokenTimeout,         // 30 s after Connected without token -> StopBleServices
    BleStoreFailedServed,    // STORE_FAILED served; 500 ms stop grace scheduled
    BleStoreFailedStop,      // STORE_FAILED grace elapsed -> StopBleServices + DisconnectSta
    BleStoreFailedTimeout,   // 30 s after save failure without fetch -> StopBleServices + DisconnectSta
    BleIdleTimeout,          // 180 s idle on battery without a secure session
    BleHardCapTimeout,       // 600 s BLE hard cap on battery
    StaConnected,
    SaveFailed,              // NVS save failed -> Offline/NotConfigured + error; BLE kept for STORE_FAILED
    // connection failures / retries
    StaDropped,              // connected link dropped -> reconnect attempt 1
    RetryScheduled,          // attempt failed; retry pending
    AttemptsExhausted,       // attempts exhausted -> Offline
    ConnectTimeout,          // per-attempt assoc/DHCP timeout (check phase/attempt)
    // reconnect
    ReconnectDisconnectTimeout,  // disconnect ack wait elapsed; proceeding
    ReconnectRequested,
    ReconnectRejected,       // no stored credentials / BLE session active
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

    // Setup BLE broadcast name (INKSTICK-<MAC3>) for WifiInfo::ble_name. Set
    // once during init before boot()/initFailed().
    void setBleName(std::string ble_name);

    // ---- lifecycle / commands (main task only) -----------------------------
    // Starts the boot auto-connect episode when stored credentials exist.
    WifiResult boot(int64_t now_us, const WifiCredentials &stored);
    // Marks the service unusable after an ESP init failure (Offline/NotConfigured
    // + kWifiErrorSetup, no actions).
    WifiResult initFailed(const WifiCredentials &stored);

    // Starts a BLE pairing session from NotConfigured/Offline (Online
    // reconfiguration is rejected: Connecting -> kWifiErrorBusy, Connected ->
    // kWifiErrorForgetFirst). Idempotent while a BLE session is already active.
    // `pin` is the six-digit PIN generated by the adapter for this session.
    WifiResult startBleSetup(int64_t now_us, bool external_power, std::string pin);
    // Rollback after StartBleServices failed: stops any partial BLE service,
    // keeps stored credentials, returns to Offline/NotConfigured with
    // kWifiErrorSetup.
    WifiResult onBleStartFailed();
    // Stops an active BLE session and returns to Offline/NotConfigured (stored
    // state). No-op while Connected (CancelIgnoredConnected). StopBleServices
    // is emitted before DisconnectSta when a BLE connect may be in flight.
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
    // Result of the SaveCredentials action emitted after a BLE connection.
    // On failure the new credentials/token are not committed (old stored
    // credentials/token stay), phase becomes Offline/NotConfigured with
    // kWifiErrorSave, and the BLE session + STA link stay up for a bounded
    // STORE_FAILED grace: the device-token endpoint serves STORE_FAILED, BLE
    // stops ~500 ms after that response is served, or 30 s after the failure
    // if it is never fetched, then STA disconnects.
    WifiResult onSaveResult(bool saved, int64_t now_us);
    // Drains timers (connect timeout, retry delay, reconnect ack wait, BLE idle
    // / hard cap / token grace / token timeout).
    WifiResult poll(int64_t now_us);

    // Records a user-facing error without changing state (e.g. NVS erase failed
    // in forget()).
    void noteError(const std::string &error);

    // ---- observation ---------------------------------------------------------
    // Snapshot derived from core state; the adapter publishes a copy under its
    // own mutex so the UI can read it from other tasks.
    WifiInfo info() const;
    int attemptNumber() const { return attempt_; }
    int maxAttempts() const { return config_.max_attempts; }
    uint32_t connectGeneration() const { return connect_generation_; }
    bool hasStoredCredentials() const { return !stored_.ssid.empty(); }
    bool bleActive() const { return ble_active_; }

private:
    WifiResult attemptFailed(int64_t now_us, bool disconnect_needed, bool timed_out);
    void pushConnect(WifiResult &result);
    std::string displaySsid() const;
    void clearAttemptState();
    void clearBleState();
    // Stops the active BLE session because of a timeout/token grace. Returns
    // StopBleServices (+ DisconnectSta when a connect may be in flight) and
    // restores Connected or the stored resting state.
    void stopBleSession(WifiResult &result, WifiNotice notice, bool disconnect_if_connecting);
    // Ends the save-failed BLE grace: StopBleServices + DisconnectSta, clears
    // the BLE state and leaves Offline/NotConfigured + kWifiErrorSave.
    void finishSaveFailedGrace(WifiResult &result, WifiNotice notice);

    WifiCoreConfig config_;
    std::string ble_name_;

    // Credential sets are intentionally separate: stored = last committed NVS
    // credentials; pending = credentials received over BLE awaiting save;
    // active = the credentials of the current attempt.
    WifiCredentials stored_;
    WifiCredentials pending_;
    WifiCredentials active_;

    WifiPhase phase_ = WifiPhase::NotConfigured;
    bool ble_active_ = false;          // BLE session up (including token grace)
    bool external_power_ = false;      // sampled at BLE session start
    bool secure_session_ = false;      // SRP6a session established
    bool token_ready_ = false;         // save succeeded; token servable
    bool token_issued_ = false;        // endpoint served the token
    bool save_failed_ble_ = false;     // save failed; BLE kept for STORE_FAILED grace
    bool store_failed_served_ = false; // endpoint served STORE_FAILED
    bool in_flight_ = false;           // connect request outstanding (non-BLE)
    bool awaiting_disconnect_ = false; // reconnect wants disconnect ack first
    bool retry_pending_ = false;       // waiting retry_delay before next connect
    bool retry_apply_config_ = false;  // retry must re-send ApplyStaConfig first
    uint32_t connect_generation_ = 1;  // increments whenever a connect is emitted
    bool saving_ = false;              // BLE GOT_IP accepted; waiting for NVS
    bool shutdown_done_ = false;

    int attempt_ = 0;  // 1..max_attempts, 0 = idle
    int64_t attempt_started_us_ = 0;
    int64_t retry_at_us_ = 0;
    int64_t reconnect_deadline_us_ = 0;
    int64_t ble_started_us_ = 0;
    int64_t ble_last_activity_us_ = 0;
    int64_t ble_connected_us_ = 0;
    int64_t token_issued_us_ = 0;
    int64_t save_failed_us_ = 0;
    int64_t store_failed_served_us_ = 0;

    std::string pin_;
    std::string pending_ip_;     // held between BleConnected and save result
    std::string pending_token_;  // held between BleConnected and save result
    std::string ip_;             // exposed only while phase_ == Connected
    std::string error_;
};
