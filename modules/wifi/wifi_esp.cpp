#include "wifi_esp.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs.h"

#include "ble_prov.h"
#include "portal_form.h"
#include "wifi_core.h"
#include "wifi_types.h"

namespace {

constexpr char kTag[] = "ink.wifi";

constexpr char kNvsNamespace[] = "inkstick";
constexpr char kNvsKeySsid[] = "wifi_ssid";
constexpr char kNvsKeyPass[] = "wifi_pass";
constexpr char kNvsKeyToken[] = "device_token";

constexpr char kFallbackBleName[] = "INKSTICK-000000";
constexpr char kFallbackDeviceId[] = "inkstick-000000000000";
constexpr char kErrorUnavailable[] = "WIFI UNAVAILABLE";

constexpr size_t kMaxQueuedEvents = 64;
constexpr size_t kMaxStoredStringBytes = 128;
constexpr size_t kTokenBytes = 32;

// ---- NVS credential helpers -------------------------------------------------
// NVS is initialized by app_main() before createWifiService(); WiFi code never
// calls nvs_flash_init/erase. Credentials live in namespace "inkstick" under
// "wifi_ssid"/"wifi_pass", plus "device_token" written in the same commit as a
// successful BLE pairing.

esp_err_t readNvsString(nvs_handle_t handle, const char *key, std::string &out)
{
    out.clear();
    size_t len = 0;
    esp_err_t err = nvs_get_str(handle, key, nullptr, &len);
    if (err != ESP_OK) return err;
    if (len == 0 || len > kMaxStoredStringBytes) return ESP_ERR_INVALID_SIZE;
    std::string buffer(len, '\0');
    size_t actual = len;
    err = nvs_get_str(handle, key, &buffer[0], &actual);
    if (err != ESP_OK) return err;
    if (actual == 0 || actual > buffer.size()) return ESP_ERR_INVALID_SIZE;
    out.assign(buffer.data(), actual - 1);  // strip the NUL terminator
    return ESP_OK;
}

bool loadCredentials(WifiCredentials &out)
{
    out = WifiCredentials{};
    nvs_handle_t handle = 0;
    if (nvs_open(kNvsNamespace, NVS_READONLY, &handle) != ESP_OK) {
        return false;  // no namespace yet: not configured
    }
    std::string ssid;
    std::string pass;
    const esp_err_t ssid_err = readNvsString(handle, kNvsKeySsid, ssid);
    const esp_err_t pass_err = readNvsString(handle, kNvsKeyPass, pass);
    nvs_close(handle);
    if (ssid_err != ESP_OK) return false;
    // Older/partial records may omit the password key: treat as open network.
    if (pass_err != ESP_OK && pass_err != ESP_ERR_NVS_NOT_FOUND) return false;
    if (!portal_form::validSsid(ssid) || !portal_form::validPassword(pass)) {
        ESP_LOGW(kTag, "Stored credentials are invalid; ignoring");
        return false;
    }
    out.ssid = std::move(ssid);
    out.password = std::move(pass);
    return true;
}

// Atomically persists wifi_ssid + wifi_pass + device_token in one nvs_commit.
// On any failure nothing is committed, so old credentials/token stay intact.
bool saveCredentialsAndToken(const WifiCredentials &creds, const std::string &token)
{
    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open(kNvsNamespace, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "NVS open failed: %s", esp_err_to_name(err));
        return false;
    }
    err = nvs_set_str(handle, kNvsKeySsid, creds.ssid.c_str());
    if (err == ESP_OK) err = nvs_set_str(handle, kNvsKeyPass, creds.password.c_str());
    if (err == ESP_OK) err = nvs_set_str(handle, kNvsKeyToken, token.c_str());
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "NVS save failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

// FORGET WIFI clears only the WiFi credentials; the device token is kept.
bool eraseCredentials()
{
    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open(kNvsNamespace, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "NVS open for erase failed: %s", esp_err_to_name(err));
        return false;
    }
    auto erase_key = [&](const char *key) {
        const esp_err_t key_err = nvs_erase_key(handle, key);
        if (key_err != ESP_OK && key_err != ESP_ERR_NVS_NOT_FOUND && err == ESP_OK) {
            err = key_err;
        }
    };
    erase_key(kNvsKeySsid);
    erase_key(kNvsKeyPass);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "NVS erase failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

std::string generateTokenHex()
{
    static constexpr char kHex[] = "0123456789abcdef";
    uint8_t bytes[kTokenBytes] = {};
    esp_fill_random(bytes, sizeof(bytes));
    std::string out;
    out.resize(kTokenBytes * 2);
    for (size_t i = 0; i < kTokenBytes; ++i) {
        out[2 * i] = kHex[(bytes[i] >> 4) & 0x0F];
        out[2 * i + 1] = kHex[bytes[i] & 0x0F];
    }
    return out;
}

}  // namespace

struct WifiEsp::Impl {
    WifiCore core;
    BleProv ble;

    std::string ble_name;
    std::string device_id;

    esp_netif_t *sta_netif = nullptr;
    bool wifi_inited = false;
    bool wifi_started = false;
    esp_event_handler_instance_t wifi_event_instance = nullptr;
    esp_event_handler_instance_t ip_event_instance = nullptr;

    std::atomic<bool> initialized{false};
    std::atomic<bool> shutdown_done{false};
    // While the BLE session owns the STA (network_provisioning manager), our
    // own driver event handlers ignore events and the queue is drained/filtered
    // so the plain STA state machine never sees them.
    std::atomic<bool> ble_gate{false};
    // Mirrors WifiCore::connectGeneration(); driver events are stamped when
    // enqueued so stale GOT_IP / disconnect events can be rejected later.
    std::atomic<uint32_t> event_generation{1};

    // BLE/driver events are only enqueued by foreign tasks; the main task
    // drains them in poll(). All state transitions happen there.
    std::mutex event_mutex;
    std::deque<WifiEvent> events;

    // Thread-safe snapshot published after every poll/action for the UI.
    mutable std::mutex snapshot_mutex;
    WifiInfo snapshot;

    struct ActionReport {
        bool save_requested = false;
        bool save_ok = true;
        bool config_failed = false;
        bool connect_failed = false;
        bool ble_start_ok = true;
    };

    Impl()
    {
        ble.setEventSink([this](const WifiEvent &event) { pushEvent(event); });
    }

    // ---------------------------------------------------------------- events

    static void wifiEventHandler(void *arg, esp_event_base_t base, int32_t id, void *data)
    {
        auto *self = static_cast<Impl *>(arg);
        if (self == nullptr || base != WIFI_EVENT || id != WIFI_EVENT_STA_DISCONNECTED) {
            return;
        }
        if (self->ble_gate.load()) return;  // manager owns the STA during BLE
        int reason = 0;
        if (data != nullptr) {
            reason = static_cast<int>(
                static_cast<wifi_event_sta_disconnected_t *>(data)->reason);
        }
        WifiEvent event = WifiEvent::disconnected(reason);
        event.generation = self->event_generation.load();
        self->pushEvent(event);
    }

    static void ipEventHandler(void *arg, esp_event_base_t base, int32_t id, void *data)
    {
        auto *self = static_cast<Impl *>(arg);
        if (self == nullptr || base != IP_EVENT || id != IP_EVENT_STA_GOT_IP ||
            data == nullptr) {
            return;
        }
        if (self->ble_gate.load()) return;  // manager owns the STA during BLE
        const auto *event = static_cast<ip_event_got_ip_t *>(data);
        char ip[16] = {};
        std::snprintf(ip, sizeof(ip), IPSTR, IP2STR(&event->ip_info.ip));
        WifiEvent wifi_event = WifiEvent::gotIp(std::string(ip));
        wifi_event.generation = self->event_generation.load();
        self->pushEvent(wifi_event);
    }

    bool pushEvent(WifiEvent event)
    {
        std::lock_guard<std::mutex> lock(event_mutex);
        if (events.size() >= kMaxQueuedEvents) {
            ESP_LOGW(kTag, "Event queue full; dropping event type %d",
                     static_cast<int>(event.type));
            return false;
        }
        events.push_back(std::move(event));
        return true;
    }

    bool popEvent(WifiEvent &out)
    {
        std::lock_guard<std::mutex> lock(event_mutex);
        if (events.empty()) return false;
        out = std::move(events.front());
        events.pop_front();
        return true;
    }

    void dropPendingEvents()
    {
        std::lock_guard<std::mutex> lock(event_mutex);
        events.clear();
    }

    // Drops only plain driver events (used while the BLE gate is open, so BLE
    // events queued by the manager callbacks survive).
    void dropDriverEvents()
    {
        std::lock_guard<std::mutex> lock(event_mutex);
        for (auto it = events.begin(); it != events.end();) {
            if (it->type == WifiEventType::StaDisconnected ||
                it->type == WifiEventType::GotIp) {
                it = events.erase(it);
            } else {
                ++it;
            }
        }
    }

    // --------------------------------------------------------------- snapshot

    void publish()
    {
        WifiInfo next = core.info();
        std::lock_guard<std::mutex> lock(snapshot_mutex);
        snapshot = std::move(next);
    }

    WifiInfo info() const
    {
        std::lock_guard<std::mutex> lock(snapshot_mutex);
        return snapshot;
    }

    // Main-task only: reads the live AP record. During a BLE session the
    // provisioning manager owns the STA, so report "unavailable" rather than
    // querying the driver while it is gated off.
    bool rssi(int &dbm) const
    {
        dbm = 0;
        if (!initialized || shutdown_done) return false;
        if (info().phase != WifiPhase::Connected) return false;
        if (ble_gate.load()) return false;
        wifi_ap_record_t ap = {};
        if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK) return false;
        dbm = static_cast<int>(ap.rssi);
        return true;
    }

    void syncGeneration()
    {
        event_generation.store(core.connectGeneration());
    }

    // ------------------------------------------------------------ ESP helpers

    esp_err_t registerEventHandlers()
    {
        esp_err_t err = esp_event_handler_instance_register(
            WIFI_EVENT, ESP_EVENT_ANY_ID, &Impl::wifiEventHandler, this,
            &wifi_event_instance);
        if (err != ESP_OK) return err;
        err = esp_event_handler_instance_register(
            IP_EVENT, IP_EVENT_STA_GOT_IP, &Impl::ipEventHandler, this, &ip_event_instance);
        if (err != ESP_OK) {
            esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                  wifi_event_instance);
            wifi_event_instance = nullptr;
            return err;
        }
        return ESP_OK;
    }

    void unregisterEventHandlers()
    {
        if (wifi_event_instance != nullptr) {
            esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                  wifi_event_instance);
            wifi_event_instance = nullptr;
        }
        if (ip_event_instance != nullptr) {
            esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                  ip_event_instance);
            ip_event_instance = nullptr;
        }
    }

    esp_err_t applyStaConfig(const WifiCredentials &creds)
    {
        wifi_config_t sta;
        std::memset(&sta, 0, sizeof(sta));
        // Copy the full 32-byte SSID and 64-byte PSK: no strncpy size-1
        // truncation. The driver accepts full-length arrays without NUL.
        const size_t ssid_len = std::min<size_t>(creds.ssid.size(), sizeof(sta.sta.ssid));
        std::memcpy(sta.sta.ssid, creds.ssid.data(), ssid_len);
        const size_t pass_len =
            std::min<size_t>(creds.password.size(), sizeof(sta.sta.password));
        std::memcpy(sta.sta.password, creds.password.data(), pass_len);
        sta.sta.threshold.authmode = WIFI_AUTH_OPEN;
        sta.sta.pmf_cfg.capable = true;
        sta.sta.pmf_cfg.required = false;
        sta.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
        sta.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
        return esp_wifi_set_config(WIFI_IF_STA, &sta);
    }

    // Restores the plain STA owner's mode/start state after a BLE session (or
    // a failed BLE start) hands the STA back.
    void ensureStaMode()
    {
        if (!wifi_inited) return;
        esp_err_t err = esp_wifi_set_mode(WIFI_MODE_STA);
        if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_STARTED && err != ESP_ERR_WIFI_NOT_INIT) {
            ESP_LOGW(kTag, "Restoring STA mode failed: %s", esp_err_to_name(err));
        }
        if (!wifi_started) {
            err = esp_wifi_start();
            if (err == ESP_OK) {
                wifi_started = true;
            } else {
                ESP_LOGE(kTag, "Restarting STA after BLE failed: %s", esp_err_to_name(err));
            }
        }
    }

    bool readStaIp(std::string &out)
    {
        out.clear();
        if (!wifi_inited || sta_netif == nullptr) return false;
        esp_netif_ip_info_t ip_info = {};
        if (esp_netif_get_ip_info(sta_netif, &ip_info) != ESP_OK) return false;
        if (ip_info.ip.addr == 0) return false;
        char buf[16] = {};
        std::snprintf(buf, sizeof(buf), IPSTR, IP2STR(&ip_info.ip));
        out = buf;
        return true;
    }

    // ------------------------------------------------------ BLE session setup

    bool startBleServices()
    {
        if (!wifi_inited) return false;
        // Open the gate first and clear any queued driver events: the
        // provisioning manager becomes the sole STA owner.
        ble_gate.store(true);
        dropPendingEvents();
        const WifiInfo current = core.info();
        if (ble_name.empty() || current.pin.empty()) {
            ESP_LOGE(kTag, "BLE pairing start failed: missing name or PIN");
            ensureStaMode();
            const esp_err_t err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
            if (err != ESP_OK) {
                ESP_LOGW(kTag, "Restoring Wi-Fi storage failed: %s", esp_err_to_name(err));
            }
            dropPendingEvents();
            ble_gate.store(false);
            return false;
        }
        if (!ble.start(ble_name, current.pin)) {
            // BleProv::start already rolled back the manager, salt/verifier and
            // token state; restore the plain STA owner here.
            ensureStaMode();
            const esp_err_t err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
            if (err != ESP_OK) {
                ESP_LOGW(kTag, "Restoring Wi-Fi storage failed: %s", esp_err_to_name(err));
            }
            dropPendingEvents();
            ble_gate.store(false);
            return false;
        }
        return true;
    }

    // StopBleProvisioning: the only path that deinitializes the manager (and
    // thus the BLE transport), restores RAM storage + STA mode, then verifies
    // the real link against the core's Connected state.
    void stopBleServices()
    {
        ble_gate.store(true);
        const bool had_manager = ble.managerInited();
        ble.stop();

        if (wifi_inited) {
            const esp_err_t err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
            if (err != ESP_OK) {
                ESP_LOGW(kTag, "Restoring Wi-Fi storage failed: %s", esp_err_to_name(err));
            }
            ensureStaMode();
        }

        // Discard anything the driver/manager queued while BLE owned the STA.
        dropPendingEvents();

        // Link check: if the core still thinks it is Connected (token grace)
        // but the real STA link is down, synthesize a disconnect with the
        // current generation so the regular reconnect flow takes over.
        if (core.info().phase == WifiPhase::Connected) {
            bool link_up = false;
            if (wifi_inited && sta_netif != nullptr) {
                esp_netif_ip_info_t ip_info = {};
                wifi_ap_record_t ap_info = {};
                if (esp_netif_get_ip_info(sta_netif, &ip_info) == ESP_OK &&
                    ip_info.ip.addr != 0 &&
                    esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
                    link_up = true;
                }
            }
            if (!link_up) {
                WifiEvent synthetic = WifiEvent::disconnected(0);
                synthetic.generation = core.connectGeneration();
                pushEvent(synthetic);
            }
        }

        ble_gate.store(false);
        if (had_manager) ESP_LOGI(kTag, "BLE session stopped");
    }

    void stopWifiDriver()
    {
        // Defensive: BLE must be down before the WiFi driver is torn down.
        if (ble.managerInited()) stopBleServices();
        unregisterEventHandlers();
        if (wifi_started) {
            const esp_err_t err = esp_wifi_stop();
            wifi_started = false;
            if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_STARTED) {
                ESP_LOGW(kTag, "Stopping WiFi failed: %s", esp_err_to_name(err));
            }
        }
        if (wifi_inited) {
            const esp_err_t err = esp_wifi_deinit();
            wifi_inited = false;
            if (err != ESP_OK) {
                ESP_LOGW(kTag, "Deinitializing WiFi failed: %s", esp_err_to_name(err));
            }
        }
    }

    // ----------------------------------------------------------- action runner

    void logActionFailure(const WifiResult &failed)
    {
        switch (failed.notice) {
        case WifiNotice::RetryScheduled:
            ESP_LOGW(kTag, "STA connect request failed; retrying (attempt %d/%d)",
                     core.attemptNumber(), core.maxAttempts());
            break;
        case WifiNotice::AttemptsExhausted:
            ESP_LOGW(kTag, "STA connect request failed; attempts exhausted; now offline");
            break;
        default:
            break;
        }
    }

    ActionReport executeActions(const std::vector<WifiAction> &actions, int64_t now_us)
    {
        ActionReport report;
        bool can_connect = true;
        for (const WifiAction &action : actions) {
            switch (action.type) {
            case WifiActionType::ApplyStaConfig: {
                const esp_err_t err = applyStaConfig(action.creds);
                if (err != ESP_OK) {
                    ESP_LOGE(kTag, "STA config failed: %s", esp_err_to_name(err));
                    can_connect = false;
                    report.config_failed = true;
                }
                break;
            }
            case WifiActionType::ConnectSta: {
                // Keep event_generation in lockstep with WifiCore::pushConnect()
                // even when config application failed and connect is skipped.
                event_generation.fetch_add(1);
                if (!can_connect) break;  // never connect with an unapplied config
                const esp_err_t err = esp_wifi_connect();
                if (err != ESP_OK) {
                    ESP_LOGW(kTag, "STA connect request failed: %s", esp_err_to_name(err));
                    report.connect_failed = true;
                }
                break;
            }
            case WifiActionType::DisconnectSta: {
                const esp_err_t err = esp_wifi_disconnect();
                if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_STARTED &&
                    err != ESP_ERR_WIFI_NOT_INIT) {
                    ESP_LOGD(kTag, "STA disconnect failed: %s", esp_err_to_name(err));
                }
                break;
            }
            case WifiActionType::ClearStaConfig: {
                wifi_config_t empty;
                std::memset(&empty, 0, sizeof(empty));
                const esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &empty);
                if (err != ESP_OK) {
                    ESP_LOGW(kTag, "Clearing STA config failed: %s", esp_err_to_name(err));
                }
                break;
            }
            case WifiActionType::StartBleServices:
                report.ble_start_ok = startBleServices();
                break;
            case WifiActionType::StopBleServices:
                stopBleServices();
                break;
            case WifiActionType::ResetBleProvisioningState:
                ble.resetProvisioningState();
                break;
            case WifiActionType::SaveCredentials: {
                report.save_requested = true;
                report.save_ok = saveCredentialsAndToken(action.creds, action.token);
                if (report.save_ok) {
                    ble.setTokenReady(action.token);
                } else {
                    ble.setTokenStoreFailed();
                }
                break;
            }
            case WifiActionType::StopWifiDriver:
                stopWifiDriver();
                break;
            }
        }

        if (report.save_requested) {
            const WifiResult save_result = core.onSaveResult(report.save_ok, now_us);
            if (report.save_ok) {
                const WifiInfo post = core.info();
                ESP_LOGI(kTag, "BLE provisioning succeeded: SSID %s, IP %s",
                         post.ssid.c_str(), post.ip.c_str());
            } else {
                ESP_LOGE(kTag, "Credentials save failed; credentials not saved; keeping BLE for STORE_FAILED");
            }
            executeActions(save_result.actions, now_us);
        }

        if (report.config_failed || report.connect_failed) {
            const WifiResult failed =
                core.onConnectActionFailed(now_us, report.config_failed);
            logActionFailure(failed);
            executeActions(failed.actions, now_us);
        }

        if (!report.ble_start_ok) {
            // Roll the core back after StartBleServices failed. The returned
            // StopBleServices action is idempotent.
            const WifiResult rollback = core.onBleStartFailed();
            executeActions(rollback.actions, now_us);
        }

        syncGeneration();
        return report;
    }

    // ---------------------------------------------------------- event handling

    void processEvent(const WifiEvent &event, int64_t now)
    {
        const WifiInfo before = core.info();
        WifiResult res;

        switch (event.type) {
        case WifiEventType::GotIp: {
            res = core.handleEvent(event, now);
            executeActions(res.actions, now);
            const WifiInfo after = core.info();
            if (res.notice == WifiNotice::StaConnected &&
                after.phase == WifiPhase::Connected) {
                ESP_LOGI(kTag, "STA connected: SSID %s, IP %s", after.ssid.c_str(),
                         after.ip.c_str());
            } else if (res.notice == WifiNotice::None) {
                ESP_LOGD(kTag, "Ignoring stale GOT_IP %s in phase %s", event.ip.c_str(),
                         wifi_phase_name(after.phase));
            }
            return;
        }
        case WifiEventType::StaDisconnected: {
            res = core.handleEvent(event, now);
            executeActions(res.actions, now);
            const WifiInfo after = core.info();
            switch (res.notice) {
            case WifiNotice::StaDropped:
                ESP_LOGW(kTag, "STA disconnected (reason %d); reconnecting (attempt %d/%d)",
                         event.reason, res.attempt, core.maxAttempts());
                break;
            case WifiNotice::RetryScheduled:
                ESP_LOGW(kTag, "STA connect failed (reason %d); retrying (attempt %d/%d)",
                         event.reason, res.attempt, core.maxAttempts());
                break;
            case WifiNotice::AttemptsExhausted:
                if (before.phase == WifiPhase::Connected) {
                    ESP_LOGW(kTag,
                             "STA disconnected (reason %d); reconnect attempts exhausted; now offline",
                             event.reason);
                } else {
                    ESP_LOGW(kTag,
                             "STA connect failed (reason %d); attempts exhausted; now offline",
                             event.reason);
                }
                break;
            case WifiNotice::None:
                if (before.phase == WifiPhase::Connecting &&
                    after.phase == WifiPhase::Connecting && !res.actions.empty()) {
                    ESP_LOGD(kTag, "Disconnect ack (reason %d); starting reconnect attempt",
                             event.reason);
                } else {
                    ESP_LOGD(kTag, "Ignoring stale STA disconnect (reason %d) in phase %s",
                             event.reason, wifi_phase_name(after.phase));
                }
                break;
            default:
                break;
            }
            return;
        }
        case WifiEventType::BleCredReceived: {
            res = core.handleEvent(event, now);
            executeActions(res.actions, now);
            if (res.notice == WifiNotice::BleCredsAccepted) {
                ESP_LOGI(kTag, "BLE credentials received: SSID %s (password hidden)",
                         event.creds.ssid.c_str());
            } else {
                ESP_LOGD(kTag, "BLE credentials ignored in phase %s",
                         wifi_phase_name(before.phase));
            }
            return;
        }
        case WifiEventType::BleCredFailed: {
            res = core.handleEvent(event, now);
            executeActions(res.actions, now);
            if (res.notice == WifiNotice::BleCredFailed) {
                const char *reason = event.reason == 0 ? "auth error" : "AP not found";
                ESP_LOGW(kTag, "BLE connect failed (%s); resetting provisioning state",
                         reason);
            } else {
                ESP_LOGD(kTag, "BLE credential failure ignored in phase %s",
                         wifi_phase_name(before.phase));
            }
            return;
        }
        case WifiEventType::BleConnected: {
            res = core.handleEvent(event, now);
            executeActions(res.actions, now);
            if (res.actions.empty()) {
                ESP_LOGD(kTag, "BLE connected event ignored in phase %s",
                         wifi_phase_name(before.phase));
            }
            return;
        }
        case WifiEventType::BleSecureSession: {
            res = core.handleEvent(event, now);
            executeActions(res.actions, now);
            ESP_LOGD(kTag, "BLE secure session established");
            return;
        }
        case WifiEventType::BleTokenIssued: {
            res = core.handleEvent(event, now);
            executeActions(res.actions, now);
            if (res.notice == WifiNotice::BleTokenIssued) {
                ESP_LOGI(kTag, "Device token issued; stopping BLE in 500 ms");
            }
            return;
        }
        case WifiEventType::BleStoreFailedIssued: {
            res = core.handleEvent(event, now);
            executeActions(res.actions, now);
            if (res.notice == WifiNotice::BleStoreFailedServed) {
                ESP_LOGI(kTag, "STORE_FAILED served; stopping BLE in 500 ms");
            }
            return;
        }
        }
    }

    // CRED_SUCCESS was signalled by the manager callback while the BLE session
    // owns the STA. Only here (main task) do we read the netif IP, generate the
    // 32-byte random token and feed bleConnected into WifiCore.
    void handleCredSuccess(int64_t now_us)
    {
        if (!ble.credSuccessPending()) return;
        const WifiInfo current = core.info();
        if (!core.bleActive() || current.phase != WifiPhase::BleConnecting) {
            ble.clearCredSuccess();
            ESP_LOGD(kTag, "Dropping stale BLE connected signal in phase %s",
                     wifi_phase_name(current.phase));
            return;
        }
        std::string ip;
        if (!readStaIp(ip)) {
            // Netif not ready yet: keep the flag and retry on the next poll.
            ESP_LOGD(kTag, "BLE success signalled but STA IP not ready yet");
            return;
        }
        ble.clearCredSuccess();
        const std::string token = generateTokenHex();
        const WifiResult res = core.handleEvent(WifiEvent::bleConnected(ip, token), now_us);
        executeActions(res.actions, now_us);
        syncGeneration();
    }

    void drainEvents()
    {
        // Bound per-poll work so a burst cannot starve the rest of the loop.
        for (int i = 0; i < static_cast<int>(kMaxQueuedEvents); ++i) {
            WifiEvent event;
            if (!popEvent(event)) break;
            // Defensive: never let a driver event reach the plain STA state
            // machine while the BLE manager owns the STA.
            if (ble_gate.load() && (event.type == WifiEventType::StaDisconnected ||
                                    event.type == WifiEventType::GotIp)) {
                continue;
            }
            processEvent(event, esp_timer_get_time());
        }
    }

    // ---------------------------------------------------------------- polling

    void logPollResult(const WifiResult &res)
    {
        const WifiInfo after = core.info();
        switch (res.notice) {
        case WifiNotice::BleIdleTimeout:
            ESP_LOGW(kTag, "BLE pairing timed out after %lld s idle; stopping BLE",
                     static_cast<long long>(kBleIdleTimeoutUs / 1000000));
            break;
        case WifiNotice::BleHardCapTimeout:
            ESP_LOGW(kTag, "BLE hard cap (%lld s) reached; stopping BLE",
                     static_cast<long long>(kBleHardCapUs / 1000000));
            break;
        case WifiNotice::BleTokenTimeout:
            ESP_LOGW(kTag, "Pairing incomplete: token not fetched within %lld s; stopping BLE",
                     static_cast<long long>(kBleTokenTimeoutUs / 1000000));
            break;
        case WifiNotice::BleStoreFailedServed:
            break;
        case WifiNotice::BleStoreFailedStop:
            ESP_LOGI(kTag, "BLE stopped after STORE_FAILED grace; credentials not saved");
            break;
        case WifiNotice::BleStoreFailedTimeout:
            ESP_LOGW(kTag, "STORE_FAILED not fetched within %lld s; stopping BLE",
                     static_cast<long long>(kBleTokenTimeoutUs / 1000000));
            break;
        case WifiNotice::BleTokenStop:
            ESP_LOGD(kTag, "Device token grace elapsed; stopping BLE");
            break;
        case WifiNotice::BleCredFailed:
            ESP_LOGW(kTag, "BLE connect failed; resetting provisioning state");
            break;
        case WifiNotice::SaveFailed:
            ESP_LOGE(kTag, "Credentials save failed; credentials not saved; keeping BLE for STORE_FAILED");
            break;
        case WifiNotice::ConnectTimeout:
            if (after.phase == WifiPhase::Offline) {
                ESP_LOGW(kTag, "Connect attempt timed out; now offline");
            } else {
                ESP_LOGW(kTag, "Connect attempt timed out; retrying (attempt %d/%d)",
                         core.attemptNumber(), core.maxAttempts());
            }
            break;
        case WifiNotice::ReconnectDisconnectTimeout:
            ESP_LOGD(kTag, "Disconnect ack timed out; starting reconnect attempt");
            break;
        case WifiNotice::None: {
            const bool retry_started =
                std::any_of(res.actions.begin(), res.actions.end(), [](const WifiAction &a) {
                    return a.type == WifiActionType::ConnectSta;
                });
            if (retry_started) {
                ESP_LOGI(kTag, "Reconnecting to SSID %s (attempt %d/%d)",
                         after.ssid.c_str(), core.attemptNumber(), core.maxAttempts());
            }
            break;
        }
        default:
            break;
        }
    }

    void poll()
    {
        if (!initialized || shutdown_done) return;

        if (ble_gate.load()) dropDriverEvents();
        drainEvents();

        int64_t now = esp_timer_get_time();
        handleCredSuccess(now);

        // The endpoint handler only sets the atomic token_issued flag; report
        // it to the core once from the main task.
        now = esp_timer_get_time();
        if (ble.takeTokenIssued()) {
            const WifiResult token_result = core.handleEvent(WifiEvent::bleTokenIssued(), now);
            executeActions(token_result.actions, now);
            if (token_result.notice == WifiNotice::BleTokenIssued) {
                ESP_LOGI(kTag, "Device token issued; stopping BLE in 500 ms");
            }
            syncGeneration();
        }

        now = esp_timer_get_time();
        if (ble.takeStoreFailedIssued()) {
            const WifiResult store_failed =
                core.handleEvent(WifiEvent::bleStoreFailedIssued(), now);
            executeActions(store_failed.actions, now);
            if (store_failed.notice == WifiNotice::BleStoreFailedServed) {
                ESP_LOGI(kTag, "STORE_FAILED served; stopping BLE in 500 ms");
            }
            syncGeneration();
        }

        now = esp_timer_get_time();
        const WifiResult res = core.poll(now);
        // Log the reason first so "BLE session stopped" from the teardown
        // action follows the specific timeout notice.
        logPollResult(res);
        executeActions(res.actions, now);
        syncGeneration();
        publish();
    }

    // ---------------------------------------------------------------- lifecycle

    void initIdentity()
    {
        uint8_t mac[6] = {};
        if (esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK) {
            char name[24] = {};
            std::snprintf(name, sizeof(name), "%s%02X%02X%02X", kDeviceNamePrefix, mac[3],
                          mac[4], mac[5]);
            ble_name = name;
            char id[32] = {};
            std::snprintf(id, sizeof(id), "%s%02x%02x%02x%02x%02x%02x", kDeviceIdPrefix,
                          mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
            device_id = id;
        } else {
            ble_name = kFallbackBleName;
            device_id = kFallbackDeviceId;
            ESP_LOGW(kTag, "Could not read STA MAC; using fallback BLE identity");
        }
        core.setBleName(ble_name);
        ble.setDeviceId(device_id);
        ESP_LOGI(kTag, "BLE name: %s", ble_name.c_str());
    }

    bool failInit(const WifiCredentials &stored, const char *step, esp_err_t err)
    {
        ESP_LOGE(kTag, "Init failed (%s): %s", step, esp_err_to_name(err));
        stopWifiDriver();
        core.initFailed(stored);
        publish();
        return false;
    }

    bool init()
    {
        if (initialized) return true;
        if (shutdown_done) return false;

        initIdentity();
        WifiCredentials stored;
        const bool has_stored = loadCredentials(stored);

        esp_err_t err = esp_netif_init();
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            return failInit(stored, "netif", err);
        }
        err = esp_event_loop_create_default();
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            return failInit(stored, "event loop", err);
        }
        sta_netif = esp_netif_create_default_wifi_sta();
        if (sta_netif == nullptr) {
            return failInit(stored, "netif create", ESP_FAIL);
        }

        wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
        err = esp_wifi_init(&cfg);
        if (err != ESP_OK) return failInit(stored, "wifi init", err);
        wifi_inited = true;

        err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
        if (err == ESP_OK) err = registerEventHandlers();
        if (err == ESP_OK) err = esp_wifi_set_mode(WIFI_MODE_STA);
        if (err == ESP_OK) err = esp_wifi_start();
        if (err != ESP_OK) return failInit(stored, "wifi start", err);
        wifi_started = true;

        const int64_t now = esp_timer_get_time();
        const WifiResult boot = core.boot(now, stored);
        executeActions(boot.actions, now);
        syncGeneration();
        publish();
        initialized.store(true);
        ESP_LOGI(kTag, "Init: %s", has_stored ? "stored credentials; connecting"
                                              : "not configured");
        return true;
    }

    bool startBleSetup(const BleSetupRequest &request)
    {
        if (!initialized || shutdown_done) {
            core.noteError(kWifiErrorSetup);
            publish();
            ESP_LOGW(kTag, "BLE setup rejected: %s", kWifiErrorSetup);
            return false;
        }

        const WifiInfo before = core.info();
        if (core.bleActive() && before.phase != WifiPhase::Connected) {
            // Already pairing (BleSetup / BleConnecting / BleFailed): keep the
            // current session, PIN and SRP verifier.
            return true;
        }

        // Random six-digit PIN, leading zeros allowed. Never logged.
        uint32_t random_value = 0;
        esp_fill_random(&random_value, sizeof(random_value));
        random_value %= 1000000U;
        char pin[8] = {};
        std::snprintf(pin, sizeof(pin), "%06u", static_cast<unsigned>(random_value));

        const int64_t now = esp_timer_get_time();
        const WifiResult res = core.startBleSetup(now, request.external_power, std::string(pin));
        if (!res.ok) {
            const WifiInfo info = core.info();
            publish();
            ESP_LOGW(kTag, "BLE setup rejected: %s",
                     info.error.empty() ? "not allowed" : info.error.c_str());
            return false;
        }

        const ActionReport report = executeActions(res.actions, now);
        syncGeneration();
        if (!report.ble_start_ok) {
            publish();
            ESP_LOGE(kTag, "BLE pairing start failed: %s", core.info().error.c_str());
            return false;
        }
        publish();
        ESP_LOGI(kTag, "BLE pairing started (name %s, %s)", ble_name.c_str(),
                 request.external_power ? "external" : "battery");
        return true;
    }

    void cancelSetup()
    {
        if (!initialized || shutdown_done) return;
        const int64_t now = esp_timer_get_time();
        const WifiResult res = core.cancelSetup();
        if (res.notice == WifiNotice::BleCancelled) {
            ESP_LOGI(kTag, "BLE pairing cancelled");
        }
        executeActions(res.actions, now);
        syncGeneration();
        publish();
        if (res.notice == WifiNotice::CancelIgnoredConnected) {
            ESP_LOGI(kTag, "BLE setup cancel ignored: already connected");
        }
    }

    bool reconnect()
    {
        if (!initialized || shutdown_done) {
            core.noteError(kErrorUnavailable);
            publish();
            return false;
        }
        const int64_t now = esp_timer_get_time();
        const WifiResult res = core.reconnect(now);
        if (!res.ok) {
            publish();
            ESP_LOGW(kTag, "Reconnect rejected: %s", core.info().error.c_str());
            return false;
        }
        executeActions(res.actions, now);
        syncGeneration();
        publish();
        ESP_LOGI(kTag, "Reconnect requested");
        return true;
    }

    bool forget()
    {
        if (!initialized || shutdown_done) {
            core.noteError(kWifiErrorForgetFailed);
            publish();
            return false;
        }
        // Erase NVS first: if the erase fails, keep both credentials and state.
        // Only wifi_ssid/wifi_pass are erased; device_token stays.
        if (!eraseCredentials()) {
            core.noteError(kWifiErrorForgetFailed);
            publish();
            ESP_LOGW(kTag, "Forget failed; NVS erase failed, state kept");
            return false;
        }
        const int64_t now = esp_timer_get_time();
        const WifiResult res = core.forget();
        executeActions(res.actions, now);
        syncGeneration();
        publish();
        ESP_LOGI(kTag, "Credentials forgotten");
        return true;
    }

    void shutdown()
    {
        if (shutdown_done) return;
        const int64_t now = esp_timer_get_time();
        const WifiResult res = core.shutdown();
        executeActions(res.actions, now);
        syncGeneration();
        dropPendingEvents();
        initialized.store(false);
        shutdown_done.store(true);
        publish();
        ESP_LOGI(kTag, "WiFi shutdown");
    }
};

WifiEsp::WifiEsp() : impl_(new Impl()) {}

WifiEsp::~WifiEsp()
{
    if (impl_) impl_->shutdown();
}

bool WifiEsp::init()
{
    return impl_->init();
}

void WifiEsp::poll()
{
    impl_->poll();
}

WifiInfo WifiEsp::info() const
{
    return impl_->info();
}

bool WifiEsp::rssi(int &dbm) const
{
    return impl_->rssi(dbm);
}

bool WifiEsp::startBleSetup(const BleSetupRequest &request)
{
    return impl_->startBleSetup(request);
}

void WifiEsp::cancelSetup()
{
    impl_->cancelSetup();
}

bool WifiEsp::reconnect()
{
    return impl_->reconnect();
}

bool WifiEsp::forget()
{
    return impl_->forget();
}

void WifiEsp::shutdown()
{
    impl_->shutdown();
}

std::unique_ptr<WifiService> createWifiService()
{
    return std::unique_ptr<WifiService>(new WifiEsp());
}
