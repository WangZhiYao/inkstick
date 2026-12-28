#include "wifi_esp.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "lwip/sockets.h"
#include "nvs.h"

#include "portal_form.h"
#include "portal_http.h"
#include "wifi_core.h"

namespace {

constexpr char kTag[] = "ink.wifi";

constexpr char kNvsNamespace[] = "inkstick";
constexpr char kNvsKeySsid[] = "wifi_ssid";
constexpr char kNvsKeyPass[] = "wifi_pass";
constexpr char kFallbackApSsid[] = "INKSTICK-SETUP";
constexpr char kErrorUnavailable[] = "WIFI UNAVAILABLE";

constexpr size_t kMaxQueuedEvents = 64;
constexpr size_t kMaxStoredStringBytes = 128;

// ---- NVS credential helpers -------------------------------------------------
// NVS is initialized by app_main() before createWifiService(); WiFi code never
// calls nvs_flash_init/erase. Credentials live in namespace "inkstick" under
// "wifi_ssid"/"wifi_pass" exactly as before.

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

bool saveCredentials(const WifiCredentials &creds)
{
    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open(kNvsNamespace, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "NVS open failed: %s", esp_err_to_name(err));
        return false;
    }
    err = nvs_set_str(handle, kNvsKeySsid, creds.ssid.c_str());
    if (err == ESP_OK) err = nvs_set_str(handle, kNvsKeyPass, creds.password.c_str());
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "NVS save failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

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

}  // namespace

struct WifiEsp::Impl {
    WifiCore core;
    PortalHttp portal;

    std::string ap_ssid = kFallbackApSsid;
    SetupPortalRequest setup_request;
    bool setup_timed_out = false;

    esp_netif_t *sta_netif = nullptr;
    esp_netif_t *ap_netif = nullptr;
    bool wifi_inited = false;
    bool wifi_started = false;
    bool event_handlers_registered = false;
    esp_event_handler_instance_t wifi_event_instance = nullptr;
    esp_event_handler_instance_t ip_event_instance = nullptr;

    std::atomic<bool> initialized{false};
    std::atomic<bool> shutdown_done{false};
    // Number of accepted portal /connect requests not yet reflected in the
    // published snapshot; /scan checks this to avoid interrupting a queued
    // association before poll() publishes Connecting.
    std::atomic<int> pending_connects{0};
    // Mirrors WifiCore::connect_generation(); driver events are stamped when
    // enqueued so stale GOT_IP / disconnect events can be rejected later.
    std::atomic<uint32_t> event_generation{1};

    // Driver/portal events are only enqueued by foreign tasks; the main task
    // drains them in poll(). All state transitions happen there.
    std::mutex event_mutex;
    std::deque<WifiEvent> events;

    // Thread-safe snapshot published after every poll/action for the UI and
    // the portal /status handler.
    mutable std::mutex snapshot_mutex;
    WifiInfo snapshot;

    struct ActionReport {
        bool setup_services_ok = true;
        bool save_requested = false;
        bool save_ok = true;
        bool config_failed = false;
        bool connect_failed = false;
    };

    // ---------------------------------------------------------------- events

    static void wifiEventHandler(void *arg, esp_event_base_t base, int32_t id, void *data)
    {
        auto *self = static_cast<Impl *>(arg);
        if (self == nullptr || base != WIFI_EVENT || id != WIFI_EVENT_STA_DISCONNECTED) {
            return;
        }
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
        pending_connects.store(0);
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
        event_handlers_registered = true;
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
        event_handlers_registered = false;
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

    std::string resolveApIfName() const
    {
        if (ap_netif == nullptr) return std::string();
        struct ifreq ifr;
        std::memset(&ifr, 0, sizeof(ifr));
        if (esp_netif_get_netif_impl_name(ap_netif, ifr.ifr_name) != ESP_OK) {
            ESP_LOGD(kTag, "AP interface name unavailable; default HTTP binding");
            return std::string();
        }
        return std::string(ifr.ifr_name);
    }

    bool submitPortalConnect(const std::string &ssid, const std::string &password)
    {
        if (shutdown_done || !initialized) return false;
        // Count first so /scan sees the pending request immediately; undo on
        // a full queue (the HTTP handler reports an error instead of ok:true).
        pending_connects.fetch_add(1);
        if (!pushEvent(WifiEvent::portalConnect(ssid, password))) {
            pending_connects.fetch_sub(1);
            return false;
        }
        return true;
    }

    // ---------------------------------------------------------- portal lifecycle

    esp_err_t applyApConfig()
    {
        wifi_config_t ap;
        std::memset(&ap, 0, sizeof(ap));
        const size_t ap_len = std::min<size_t>(ap_ssid.size(), sizeof(ap.ap.ssid));
        std::memcpy(ap.ap.ssid, ap_ssid.data(), ap_len);
        ap.ap.ssid_len = static_cast<uint8_t>(ap_len);
        const size_t pass_len =
            std::min<size_t>(sizeof(kWifiSetupPassword) - 1, sizeof(ap.ap.password));
        std::memcpy(ap.ap.password, kWifiSetupPassword, pass_len);
        ap.ap.channel = 6;
        ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
        ap.ap.max_connection = 2;
        ap.ap.pmf_cfg.required = false;
        return esp_wifi_set_config(WIFI_IF_AP, &ap);
    }

    bool startSetupServices()
    {
        if (!wifi_inited) return false;

        // Switch from STA-only to APSTA: stop, program SoftAP, start. The STA
        // config from the last attempt is preserved in driver RAM but not
        // connected until the portal submits credentials.
        if (wifi_started) {
            const esp_err_t stop_err = esp_wifi_stop();
            wifi_started = false;
            if (stop_err != ESP_OK && stop_err != ESP_ERR_WIFI_NOT_STARTED) {
                ESP_LOGW(kTag, "Stopping STA before setup failed: %s",
                         esp_err_to_name(stop_err));
            }
        }

        esp_err_t err = esp_wifi_set_mode(WIFI_MODE_APSTA);
        if (err == ESP_OK) err = applyApConfig();
        if (err == ESP_OK) err = esp_wifi_start();
        if (err != ESP_OK) {
            ESP_LOGE(kTag, "Setup AP start failed: %s", esp_err_to_name(err));
            return false;
        }
        wifi_started = true;

        PortalHttp::Hooks hooks;
        hooks.info = [this]() { return info(); };
        hooks.submit = [this](const std::string &ssid, const std::string &password) {
            return submitPortalConnect(ssid, password);
        };
        hooks.connectPending = [this]() { return pending_connects.load() > 0; };
        hooks.ap_ssid = ap_ssid;
        hooks.ap_ifname = resolveApIfName();
        hooks.default_time_tab = setup_request.default_time_tab;
        hooks.time_current = setup_request.time_current;
        hooks.time_apply = setup_request.time_apply;
        if (!portal.start(hooks)) {
            ESP_LOGE(kTag, "Portal HTTP start failed");
            portal.stop();
            return false;
        }
        ESP_LOGI(kTag, "Setup AP started: SSID %s, portal %s, http=up", ap_ssid.c_str(),
                 kWifiSetupUrl);
        return true;
    }

    void stopSetupServices()
    {
        // HTTP first (joins the httpd task), then DNS, then drop the AP by
        // returning to STA-only mode.
        portal.stop();
        if (wifi_inited) {
            const esp_err_t err = esp_wifi_set_mode(WIFI_MODE_STA);
            if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_STARTED) {
                ESP_LOGW(kTag, "Restoring STA mode failed: %s", esp_err_to_name(err));
            }
        }
    }

    void restoreStaMode()
    {
        if (!wifi_inited) return;
        const esp_err_t mode_err = esp_wifi_set_mode(WIFI_MODE_STA);
        if (mode_err != ESP_OK && mode_err != ESP_ERR_WIFI_NOT_STARTED) {
            ESP_LOGW(kTag, "Restoring STA mode failed: %s", esp_err_to_name(mode_err));
        }
        if (!wifi_started) {
            const esp_err_t start_err = esp_wifi_start();
            if (start_err == ESP_OK) {
                wifi_started = true;
            } else {
                ESP_LOGE(kTag, "Restarting STA after setup failure failed: %s",
                         esp_err_to_name(start_err));
            }
        }
    }

    void stopWifiDriver()
    {
        portal.stop();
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
        case WifiNotice::PortalAttemptFailed:
            ESP_LOGW(kTag, "STA connect request failed during setup; portal stays up");
            break;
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
            case WifiActionType::StartSetupServices:
                report.setup_services_ok = startSetupServices();
                break;
            case WifiActionType::StopSetupServices:
                stopSetupServices();
                break;
            case WifiActionType::RestoreStaMode:
                restoreStaMode();
                break;
            case WifiActionType::SaveCredentials:
                report.save_requested = true;
                report.save_ok = saveCredentials(action.creds);
                break;
            case WifiActionType::StopWifiDriver:
                stopWifiDriver();
                break;
            }
        }

        if (report.save_requested) {
            const WifiResult save_result = core.onSaveResult(report.save_ok);
            if (report.save_ok) {
                ESP_LOGI(kTag, "Provisioning succeeded; stopping setup AP");
            } else {
                ESP_LOGE(kTag, "Credentials save failed; credentials not saved; portal stays up");
            }
            executeActions(save_result.actions, now_us);
            if (report.save_ok) {
                const WifiInfo post = core.info();
                ESP_LOGI(kTag, "STA connected: SSID %s, IP %s", post.ssid.c_str(),
                         post.ip.c_str());
            }
        }

        if (report.config_failed || report.connect_failed) {
            const WifiResult failed =
                core.onConnectActionFailed(now_us, report.config_failed);
            logActionFailure(failed);
            executeActions(failed.actions, now_us);
        }
        return report;
    }

    // ---------------------------------------------------------- event handling

    void processEvent(const WifiEvent &event)
    {
        const int64_t now = esp_timer_get_time();
        switch (event.type) {
        case WifiEventType::PortalConnect: {
            const WifiResult res = core.handleEvent(event, now);
            if (res.notice != WifiNotice::PortalConnectAccepted) {
                ESP_LOGD(kTag, "Portal connect ignored (phase %s)",
                         wifi_phase_name(core.info().phase));
                break;
            }
            ESP_LOGI(kTag, "Portal: connecting to SSID %s (password hidden)",
                     event.creds.ssid.c_str());
            executeActions(res.actions, now);
            break;
        }
        case WifiEventType::GotIp: {
            const WifiInfo before = core.info();
            const WifiResult res = core.handleEvent(event, now);
            const ActionReport report = executeActions(res.actions, now);
            if (!report.save_requested) {
                const WifiInfo after = core.info();
                if (after.phase == WifiPhase::Connected && before.phase != WifiPhase::Connected) {
                    ESP_LOGI(kTag, "STA connected: SSID %s, IP %s", after.ssid.c_str(),
                             after.ip.c_str());
                } else if (res.actions.empty() && after.phase != WifiPhase::Connected) {
                    ESP_LOGD(kTag, "Ignoring stale GOT_IP %s in phase %s", event.ip.c_str(),
                             wifi_phase_name(after.phase));
                }
            }
            break;
        }
        case WifiEventType::StaDisconnected: {
            const WifiInfo before = core.info();
            const WifiResult res = core.handleEvent(event, now);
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
            case WifiNotice::PortalAttemptFailed:
                ESP_LOGW(kTag, "STA connect failed during setup; portal stays up");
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
            break;
        }
        }
        publish();
    }

    int drainEvents()
    {
        // Bound per-poll work so a burst cannot starve the rest of the loop.
        int processed_connects = 0;
        for (int i = 0; i < static_cast<int>(kMaxQueuedEvents); ++i) {
            WifiEvent event;
            if (!popEvent(event)) break;
            if (event.type == WifiEventType::PortalConnect) {
                ++processed_connects;
            }
            processEvent(event);
        }
        return processed_connects;
    }

    // ---------------------------------------------------------------- polling

    void logPollResult(const WifiResult &res)
    {
        const WifiInfo after = core.info();
        switch (res.notice) {
        case WifiNotice::SetupIdleTimeout:
            setup_timed_out = true;
            ESP_LOGW(kTag, "Setup timed out after %lld s idle; stopping AP/portal",
                     static_cast<long long>(kWifiSetupInactivityTimeoutUs / 1000000));
            break;
        case WifiNotice::SetupHardCapTimeout:
            setup_timed_out = true;
            ESP_LOGW(kTag, "Setup hard cap (%lld s) reached; stopping AP/portal",
                     static_cast<long long>(kWifiSetupHardCapUs / 1000000));
            break;
        case WifiNotice::ConnectTimeout:
            if (after.phase == WifiPhase::Failed) {
                ESP_LOGW(kTag, "Connect attempt timed out during setup; portal stays up");
            } else if (after.phase == WifiPhase::Offline) {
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
                ESP_LOGI(kTag, "Reconnecting to SSID %s (attempt %d/%d)", after.ssid.c_str(),
                         core.attemptNumber(), core.maxAttempts());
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
        portal.pollTime();
        const int processed_connects = drainEvents();
        const int64_t now = esp_timer_get_time();
        const int64_t activity = portal.lastActivityUs();
        const WifiResult res = core.poll(now, activity);
        executeActions(res.actions, now);
        logPollResult(res);
        publish();
        // Release /scan only after the snapshot reflects the processed connect
        // (e.g. Connecting). New requests accepted during this poll stay
        // counted because they were not part of processed_connects.
        if (processed_connects > 0) {
            pending_connects.fetch_sub(processed_connects);
        }
    }

    // ---------------------------------------------------------------- lifecycle

    void initApSsid()
    {
        uint8_t mac[6] = {};
        if (esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK) {
            char buf[24] = {};
            std::snprintf(buf, sizeof(buf), "%s%02X%02X%02X", kWifiSetupSsidPrefix, mac[3],
                          mac[4], mac[5]);
            ap_ssid = buf;
        } else {
            ap_ssid = kFallbackApSsid;
            ESP_LOGW(kTag, "Could not read STA MAC; using fallback setup AP SSID");
        }
        ESP_LOGI(kTag, "Setup AP SSID: %s", ap_ssid.c_str());
    }

    bool failInit(const WifiCredentials &stored, const char *step, esp_err_t err)
    {
        ESP_LOGE(kTag, "Init failed (%s): %s", step, esp_err_to_name(err));
        stopWifiDriver();
        core.setApSsid(ap_ssid);
        core.initFailed(stored);
        publish();
        return false;
    }

    bool init()
    {
        if (initialized) return true;
        if (shutdown_done) return false;

        initApSsid();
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
        ap_netif = esp_netif_create_default_wifi_ap();
        if (sta_netif == nullptr || ap_netif == nullptr) {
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

        core.setApSsid(ap_ssid);
        const int64_t now = esp_timer_get_time();
        const WifiResult boot = core.boot(now, stored);
        executeActions(boot.actions, now);
        publish();
        initialized = true;
        ESP_LOGI(kTag, "Init: %s", has_stored ? "stored credentials; connecting"
                                              : "not configured");
        return true;
    }

    bool startSetup(const SetupPortalRequest &request)
    {
        if (!initialized || shutdown_done) {
            core.noteError(kWifiErrorSetup);
            publish();
            return false;
        }
        setup_request = request;
        setup_timed_out = false;
        if (core.info().ap_active) {
            publish();
            return true;  // already provisioning: idempotent
        }
        const int64_t now = esp_timer_get_time();
        const WifiResult res = core.startSetup(now);
        const ActionReport report = executeActions(res.actions, now);
        if (!report.setup_services_ok) {
            const WifiResult rollback = core.onSetupStartFailed();
            executeActions(rollback.actions, now);
            publish();
            ESP_LOGE(kTag, "Setup start failed; restored STA mode (%s)",
                     core.info().error.c_str());
            return false;
        }
        publish();
        return true;
    }

    void cancelSetup()
    {
        if (!initialized || shutdown_done) return;
        setup_timed_out = false;
        const WifiInfo before = core.info();
        const int64_t now = esp_timer_get_time();
        const WifiResult res = core.cancelSetup();
        executeActions(res.actions, now);
        publish();
        if (before.phase == WifiPhase::Connected) {
            ESP_LOGI(kTag, "Setup cancel ignored: already connected");
        } else if (before.ap_active || before.phase == WifiPhase::Setup ||
                   before.phase == WifiPhase::Failed || before.phase == WifiPhase::Connecting) {
            ESP_LOGI(kTag, "Setup cancelled");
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
        if (!eraseCredentials()) {
            core.noteError(kWifiErrorForgetFailed);
            publish();
            ESP_LOGW(kTag, "Forget failed; NVS erase failed, state kept");
            return false;
        }
        const int64_t now = esp_timer_get_time();
        const WifiResult res = core.forget();
        executeActions(res.actions, now);
        publish();
        ESP_LOGI(kTag, "Credentials forgotten");
        return true;
    }

    SetupPortalInfo setupPortalInfo() const
    {
        SetupPortalInfo info = portal.timeInfo();
        info.timed_out = setup_timed_out;
        return info;
    }

    void shutdown()
    {
        if (shutdown_done) return;
        const int64_t now = esp_timer_get_time();
        const WifiResult res = core.shutdown();
        executeActions(res.actions, now);
        portal.stop();  // idempotent safety net for partial states
        dropPendingEvents();
        initialized = false;
        shutdown_done = true;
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

bool WifiEsp::startSetup(const SetupPortalRequest &request)
{
    return impl_->startSetup(request);
}

SetupPortalInfo WifiEsp::setupPortalInfo() const
{
    return impl_->setupPortalInfo();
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
