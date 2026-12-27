#include "portal_http.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <new>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "captive_dns_server.h"
#include "esp_err.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "lwip/sockets.h"

#include "portal_form.h"
#include "portal_json.h"
#include "portal_page.h"
#include "time_portal_page.h"

namespace {

constexpr char kTag[] = "ink.portal";

constexpr size_t kMaxConnectBodyBytes = 1024;
constexpr int kMaxConnectReadAttempts = 4;
constexpr size_t kMaxScanNetworks = 20;

constexpr char kErrorRequestTooLarge[] = "REQUEST TOO LARGE";
constexpr char kErrorEmptyRequest[] = "EMPTY REQUEST";
constexpr char kErrorIncompleteRequest[] = "INCOMPLETE REQUEST";
constexpr char kErrorInvalidRequest[] = "INVALID REQUEST";
constexpr char kErrorPortalClosed[] = "PORTAL CLOSED";
constexpr char kErrorConnectQueueFull[] = "COULD NOT START CONNECTION";
constexpr char kErrorScanFailed[] = "SCAN FAILED";

// Portal activity timestamp shared by all HTTP handlers (including the 404
// redirect handler, which has no reliable per-request user context). Any HTTP
// request refreshes it; the WiFi core compares it against the 180 s inactivity
// timeout from the main task.
std::atomic<int64_t> g_last_activity_us{0};

void touchActivity()
{
    g_last_activity_us.store(esp_timer_get_time(), std::memory_order_relaxed);
}

std::string htmlEscape(std::string_view text)
{
    std::string out;
    out.reserve(text.size());
    for (const char ch : text) {
        switch (ch) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        case '\'': out += "&#39;"; break;
        default: out.push_back(ch); break;
        }
    }
    return out;
}

void replaceAll(std::string &text, const char *placeholder, const std::string &value)
{
    const std::string needle(placeholder);
    size_t pos = 0;
    while ((pos = text.find(needle, pos)) != std::string::npos) {
        text.replace(pos, needle.size(), value);
        pos += value.size();
    }
}

std::string renderPortalPage(const std::string &ap_ssid)
{
    std::string html(portalPageHtml());
    replaceAll(html, "{{AP_SSID}}", htmlEscape(ap_ssid));
    replaceAll(html, "{{AP_PASSWORD}}", htmlEscape(kWifiSetupPassword));
    replaceAll(html, "{{PORTAL_URL}}", htmlEscape(kWifiSetupUrl));
    return html;
}

std::string renderTimePortalPage(const TimeConfig &current, const std::string &ap_ssid)
{
    std::string offset_options;
    for (int offset = kMinUtcOffsetMinutes; offset <= kMaxUtcOffsetMinutes;
         offset += kUtcOffsetStepMinutes) {
        const bool selected = offset == current.utc_offset_minutes;
        offset_options += "<button type=\"button\" class=\"pick-item";
        if (selected) offset_options += " is-selected";
        offset_options += "\" role=\"option\" aria-selected=\"";
        offset_options += selected ? "true" : "false";
        offset_options += "\" data-value=\"";
        offset_options += std::to_string(offset);
        offset_options += "\">";
        offset_options += time_settings::formatOffset(offset);
        offset_options += "</button>";
    }

    std::string refresh_options;
    for (int i = 0; i < kTimeRefreshOptionCount; ++i) {
        const int minutes = kTimeRefreshOptions[i];
        const bool selected = minutes == current.refresh_minutes;
        refresh_options += "<button type=\"button\" class=\"pick-item";
        if (selected) refresh_options += " is-selected";
        refresh_options += "\" role=\"option\" aria-selected=\"";
        refresh_options += selected ? "true" : "false";
        refresh_options += "\" data-value=\"";
        refresh_options += std::to_string(minutes);
        refresh_options += "\">";
        refresh_options += std::to_string(minutes);
        refresh_options += " MIN</button>";
    }

    const std::string offset_value = std::to_string(current.utc_offset_minutes);
    const std::string offset_label = time_settings::formatOffset(current.utc_offset_minutes);
    const std::string refresh_value = std::to_string(current.refresh_minutes);
    const std::string refresh_label = std::to_string(current.refresh_minutes) + " MIN";

    std::string html(timePortalPageHtml());
    replaceAll(html, "{{AP_SSID}}", htmlEscape(ap_ssid));
    replaceAll(html, "{{AP_PASSWORD}}", htmlEscape(kWifiSetupPassword));
    replaceAll(html, "{{PORTAL_URL}}", htmlEscape(kWifiSetupUrl));
    replaceAll(html, "{{OFFSET_VALUE}}", offset_value);
    replaceAll(html, "{{OFFSET_LABEL}}", htmlEscape(offset_label));
    replaceAll(html, "{{OFFSET_OPTIONS}}", offset_options);
    replaceAll(html, "{{REFRESH_VALUE}}", refresh_value);
    replaceAll(html, "{{REFRESH_LABEL}}", htmlEscape(refresh_label));
    replaceAll(html, "{{REFRESH_OPTIONS}}", refresh_options);
    replaceAll(html, "{{NTP1}}", htmlEscape(current.ntp_server1));
    replaceAll(html, "{{NTP2}}", htmlEscape(current.ntp_server2));
    return html;
}

std::string failedJson(const char *error)
{
    std::string out = "{\"ok\":false,\"error\":\"";
    out += portal_json::escape(error);
    out += "\"}";
    return out;
}

// HTTP response status strings used by the handler (200 is the httpd default).
constexpr char kStatusBadRequest[] = "400 Bad Request";
constexpr char kStatusPayloadTooLarge[] = "413 Payload Too Large";
constexpr char kStatusFound[] = "302 Found";

esp_err_t sendJson(httpd_req_t *req, const char *status, const std::string &body)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (status != nullptr) httpd_resp_set_status(req, status);
    return httpd_resp_send(req, body.c_str(), static_cast<ssize_t>(body.size()));
}

}  // namespace

struct PortalHttp::Impl {
    Hooks hooks;
    httpd_handle_t httpd = nullptr;
    CaptiveDnsServer dns;
    std::string wifi_page_html;
    std::string time_page_html;
    mutable std::mutex time_mutex;
    TimeConfig time_request;
    bool time_has_request = false;
    bool time_save_pending = false;
    bool time_saved = false;
    bool time_active = false;
    std::string time_error;

    ~Impl()
    {
        stop();
    }

    bool start(const Hooks &new_hooks)
    {
        if (httpd != nullptr) return true;
        hooks = new_hooks;
        touchActivity();
        wifi_page_html = renderPortalPage(hooks.ap_ssid);
        time_page_html = renderTimePortalPage(hooks.time_current, hooks.ap_ssid);
        {
            std::lock_guard<std::mutex> lock(time_mutex);
            time_request = TimeConfig{};
            time_has_request = false;
            time_save_pending = false;
            time_saved = false;
            time_active = false;
            time_error.clear();
        }
        if (!startHttp()) return false;
        {
            std::lock_guard<std::mutex> lock(time_mutex);
            time_active = true;
        }
        if (!dns.start()) {
            ESP_LOGW(kTag, "Captive DNS unavailable; open %s manually", kWifiSetupUrl);
        }
        ESP_LOGI(kTag, "Portal started: AP SSID %s, portal %s, dns=%s",
                 hooks.ap_ssid.c_str(), kWifiSetupUrl, dns.running() ? "up" : "down");
        return true;
    }

    void stop()
    {
        stopHttp();
        dns.stop();
        std::lock_guard<std::mutex> lock(time_mutex);
        time_request = TimeConfig{};
        time_has_request = false;
        time_save_pending = false;
        time_saved = false;
        time_active = false;
        time_error.clear();
    }

    bool running() const { return httpd != nullptr; }

    void pollTime()
    {
        TimeConfig request;
        {
            std::lock_guard<std::mutex> lock(time_mutex);
            if (!time_has_request) return;
            request = time_request;
            time_has_request = false;
        }
        std::string error;
        bool ok = false;
        if (hooks.time_apply) {
            ok = hooks.time_apply(request, error);
        } else {
            error = kTimeErrorSave;
        }
        std::string failed_error;
        {
            std::lock_guard<std::mutex> lock(time_mutex);
            time_save_pending = false;
            if (ok) {
                time_saved = true;
                time_error.clear();
            } else {
                time_error = error.empty() ? kTimeErrorSave : error;
                failed_error = time_error;
            }
        }
        if (ok) {
            ESP_LOGI(kTag, "Time settings saved");
        } else {
            ESP_LOGW(kTag, "Time settings save failed: %s", failed_error.c_str());
        }
    }

    SetupPortalInfo timeInfo() const
    {
        SetupPortalInfo info;
        std::lock_guard<std::mutex> lock(time_mutex);
        info.active = time_active;
        info.save_pending = time_save_pending;
        info.saved = time_saved;
        info.error = time_error;
        return info;
    }

    // ---------------------------------------------------------------- HTTP

    bool startHttp()
    {
        httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
        cfg.stack_size = 8192;
        cfg.max_uri_handlers = 12;
        cfg.max_open_sockets = 4;
        cfg.lru_purge_enable = true;

        // Try to bind the portal to the setup AP interface only, so it is not
        // exposed on the STA interface while provisioning. The ifreq only needs
        // to stay alive for the httpd_start() call.
        struct ifreq ifr;
        std::memset(&ifr, 0, sizeof(ifr));
        bool bind_attempted = false;
        if (!hooks.ap_ifname.empty()) {
            std::strncpy(ifr.ifr_name, hooks.ap_ifname.c_str(), sizeof(ifr.ifr_name) - 1);
            if (ifr.ifr_name[0] != '\0') {
                cfg.if_name = &ifr;
                bind_attempted = true;
            }
        }

        esp_err_t err = httpd_start(&httpd, &cfg);
        if (err != ESP_OK && bind_attempted) {
            ESP_LOGW(kTag, "HTTP bind to AP interface '%s' failed (%s); using default binding",
                     ifr.ifr_name, esp_err_to_name(err));
            httpd = nullptr;
            cfg.if_name = nullptr;
            err = httpd_start(&httpd, &cfg);
        }
        if (err != ESP_OK) {
            ESP_LOGE(kTag, "HTTP server start failed: %s", esp_err_to_name(err));
            httpd = nullptr;
            return false;
        }

        if (!registerHandlers()) {
            stopHttp();
            return false;
        }
        return true;
    }

    bool registerUri(const char *uri, httpd_method_t method,
                     esp_err_t (*handler)(httpd_req_t *))
    {
        httpd_uri_t entry;
        std::memset(&entry, 0, sizeof(entry));
        entry.uri = uri;
        entry.method = method;
        entry.handler = handler;
        entry.user_ctx = this;
        const esp_err_t err = httpd_register_uri_handler(httpd, &entry);
        if (err != ESP_OK) {
            ESP_LOGE(kTag, "Registering %s failed: %s", uri, esp_err_to_name(err));
            return false;
        }
        return true;
    }

    bool registerHandlers()
    {
        if (!registerUri("/", HTTP_GET, &Impl::rootRequest)) return false;
        if (!registerUri("/wifi", HTTP_GET, &Impl::wifiPageRequest)) return false;
        if (!registerUri("/time", HTTP_GET, &Impl::timePageRequest)) return false;
        if (!registerUri("/scan", HTTP_GET, &Impl::scanRequest)) return false;
        if (!registerUri("/connect", HTTP_POST, &Impl::connectRequest)) return false;
        if (!registerUri("/status", HTTP_GET, &Impl::statusRequest)) return false;
        if (!registerUri("/time/save", HTTP_POST, &Impl::timeSaveRequest)) return false;
        if (!registerUri("/time/status", HTTP_GET, &Impl::timeStatusRequest)) return false;
        const esp_err_t err =
            httpd_register_err_handler(httpd, HTTPD_404_NOT_FOUND, &Impl::notFoundHandler);
        if (err != ESP_OK) {
            ESP_LOGW(kTag, "Registering 404 redirect failed: %s", esp_err_to_name(err));
        }
        return true;
    }

    void stopHttp()
    {
        if (httpd == nullptr) return;
        const esp_err_t err = httpd_stop(httpd);
        if (err != ESP_OK) {
            ESP_LOGW(kTag, "HTTP server stop failed: %s", esp_err_to_name(err));
        }
        httpd = nullptr;
    }

    // ------------------------------------------------------------- handlers

    static esp_err_t notFoundHandler(httpd_req_t *req, httpd_err_code_t error)
    {
        (void)error;
        touchActivity();
        // Captive portal probes (generate_204, hot-spot-detect, ...) land here:
        // redirect everything to the portal page.
        httpd_resp_set_status(req, kStatusFound);
        httpd_resp_set_hdr(req, "Location", kWifiSetupUrl);
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        return httpd_resp_send(req, "", 0);
    }

    static esp_err_t rootRequest(httpd_req_t *req)
    {
        auto *self = static_cast<Impl *>(req->user_ctx);
        touchActivity();
        const std::string &html =
            self->hooks.default_time_tab ? self->time_page_html : self->wifi_page_html;
        return self->sendPage(req, html);
    }

    static esp_err_t wifiPageRequest(httpd_req_t *req)
    {
        auto *self = static_cast<Impl *>(req->user_ctx);
        touchActivity();
        return self->sendPage(req, self->wifi_page_html);
    }

    static esp_err_t timePageRequest(httpd_req_t *req)
    {
        auto *self = static_cast<Impl *>(req->user_ctx);
        touchActivity();
        return self->sendPage(req, self->time_page_html);
    }

    static esp_err_t sendPage(httpd_req_t *req, const std::string &html)
    {
        httpd_resp_set_type(req, "text/html; charset=utf-8");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        return httpd_resp_send(req, html.c_str(), static_cast<ssize_t>(html.size()));
    }

    static esp_err_t statusRequest(httpd_req_t *req)
    {
        auto *self = static_cast<Impl *>(req->user_ctx);
        touchActivity();
        const WifiInfo info = self->hooks.info ? self->hooks.info() : WifiInfo{};
        return sendJson(req, nullptr, portal_json::status(info));
    }

    static esp_err_t timeStatusRequest(httpd_req_t *req)
    {
        auto *self = static_cast<Impl *>(req->user_ctx);
        touchActivity();
        const SetupPortalInfo info = self->timeInfo();
        std::string out = "{\"active\":";
        out += info.active ? "true" : "false";
        out += ",\"save_pending\":";
        out += info.save_pending ? "true" : "false";
        out += ",\"saved\":";
        out += info.saved ? "true" : "false";
        out += ",\"timed_out\":";
        out += info.timed_out ? "true" : "false";
        out += ",\"error\":\"";
        out += portal_json::escape(info.error);
        out += "\"}";
        return sendJson(req, nullptr, out);
    }

    static esp_err_t connectRequest(httpd_req_t *req)
    {
        auto *self = static_cast<Impl *>(req->user_ctx);
        touchActivity();

        // httpd has already parsed Content-Length into req->content_len. Cap it
        // before reading and read until the whole body arrived (recv may return
        // partial chunks); never touch the body beyond kMaxConnectBodyBytes.
        const size_t content_len = req->content_len;
        if (content_len > kMaxConnectBodyBytes) {
            return sendJson(req, kStatusPayloadTooLarge, failedJson(kErrorRequestTooLarge));
        }
        if (content_len == 0) {
            return sendJson(req, nullptr, failedJson(kErrorEmptyRequest));
        }

        std::string body(content_len, '\0');
        size_t total = 0;
        int timeouts = 0;
        while (total < content_len) {
            const int received =
                httpd_req_recv(req, &body[total], content_len - total);
            if (received == HTTPD_SOCK_ERR_TIMEOUT) {
                if (++timeouts >= kMaxConnectReadAttempts) break;
                continue;
            }
            if (received <= 0) break;
            total += static_cast<size_t>(received);
        }
        if (total != content_len) {
            return sendJson(req, kStatusBadRequest, failedJson(kErrorIncompleteRequest));
        }

        portal_form::Fields fields;
        if (!portal_form::parse(std::string_view(body.data(), body.size()), fields)) {
            return sendJson(req, kStatusBadRequest, failedJson(kErrorInvalidRequest));
        }
        std::string ssid;
        std::string password;
        if (!portal_form::find(fields, "ssid", ssid) || !portal_form::validSsid(ssid)) {
            return sendJson(req, nullptr, failedJson(kWifiErrorSsid));
        }
        if (!portal_form::find(fields, "pass", password)) {
            password.clear();  // omitted password = open network
        }
        if (!portal_form::validPassword(password)) {
            return sendJson(req, nullptr, failedJson(kWifiErrorPassword));
        }

        const WifiInfo info = self->hooks.info ? self->hooks.info() : WifiInfo{};
        const bool connect_pending =
            self->hooks.connectPending && self->hooks.connectPending();
        if (info.phase == WifiPhase::Connecting || connect_pending) {
            return sendJson(req, nullptr, failedJson(kWifiErrorBusy));
        }
        if (!info.ap_active ||
            (info.phase != WifiPhase::Setup && info.phase != WifiPhase::Failed)) {
            return sendJson(req, nullptr, failedJson(kErrorPortalClosed));
        }
        if (!self->hooks.submit || !self->hooks.submit(ssid, password)) {
            return sendJson(req, nullptr, failedJson(kErrorConnectQueueFull));
        }
        ESP_LOGD(kTag, "Portal: /connect accepted for SSID %s (password hidden)", ssid.c_str());
        return sendJson(req, nullptr, "{\"ok\":true}");
    }

    static esp_err_t timeSaveRequest(httpd_req_t *req)
    {
        auto *self = static_cast<Impl *>(req->user_ctx);
        touchActivity();

        const size_t content_len = req->content_len;
        if (content_len > kMaxConnectBodyBytes) {
            return sendJson(req, kStatusPayloadTooLarge,
                            failedJson(kTimeErrorPayloadTooLarge));
        }
        if (content_len == 0) {
            return sendJson(req, nullptr, failedJson(kTimeErrorEmptyRequest));
        }

        std::string body(content_len, '\0');
        size_t total = 0;
        int timeouts = 0;
        while (total < content_len) {
            const int received = httpd_req_recv(req, &body[total], content_len - total);
            if (received == HTTPD_SOCK_ERR_TIMEOUT) {
                if (++timeouts >= kMaxConnectReadAttempts) break;
                continue;
            }
            if (received <= 0) break;
            total += static_cast<size_t>(received);
        }
        if (total != content_len) {
            return sendJson(req, kStatusBadRequest,
                            failedJson(kTimeErrorIncompleteRequest));
        }

        portal_form::Fields fields;
        if (!portal_form::parse(std::string_view(body.data(), body.size()), fields)) {
            return sendJson(req, kStatusBadRequest, failedJson(kTimeErrorInvalidRequest));
        }
        TimeConfig parsed;
        std::string error;
        if (!time_settings::parseForm(fields, parsed, error)) {
            return sendJson(req, nullptr, failedJson(error.c_str()));
        }

        const char *queue_error = nullptr;
        {
            std::lock_guard<std::mutex> lock(self->time_mutex);
            if (!self->time_active || self->time_saved) {
                queue_error = kTimeErrorPortalClosed;
            } else if (self->time_save_pending || self->time_has_request) {
                queue_error = kTimeErrorBusy;
            } else {
                self->time_request = parsed;
                self->time_has_request = true;
                self->time_save_pending = true;
                self->time_error.clear();
            }
        }
        if (queue_error != nullptr) {
            return sendJson(req, nullptr, failedJson(queue_error));
        }
        return sendJson(req, nullptr, "{\"ok\":true}");
    }

    static esp_err_t scanRequest(httpd_req_t *req)
    {
        auto *self = static_cast<Impl *>(req->user_ctx);
        touchActivity();

        const WifiInfo info = self->hooks.info ? self->hooks.info() : WifiInfo{};
        std::vector<std::pair<std::string, int>> networks;
        std::string error;
        if (!info.ap_active) {
            esp_wifi_clear_ap_list();
            error = kErrorPortalClosed;
        } else if (info.phase == WifiPhase::Connecting ||
                   (self->hooks.connectPending && self->hooks.connectPending())) {
            // Scanning while the STA is associating aborts the attempt.
            // connectPending closes the small window after /connect enqueues
            // the request but before poll() publishes Connecting.
            esp_wifi_clear_ap_list();
            error = kWifiErrorBusy;
        } else {
            networks = self->scanNetworks(error);
        }

        std::string json = "{\"networks\":[";
        for (size_t i = 0; i < networks.size(); ++i) {
            if (i != 0) json += ",";
            json += "{\"ssid\":\"";
            json += portal_json::escape(networks[i].first);
            json += "\",\"rssi\":";
            json += std::to_string(networks[i].second);
            json += "}";
        }
        json += "]";
        if (!error.empty()) {
            json += ",\"error\":\"";
            json += portal_json::escape(error);
            json += "\"";
        }
        json += "}";
        return sendJson(req, nullptr, json);
    }

    std::vector<std::pair<std::string, int>> scanNetworks(std::string &error)
    {
        std::vector<std::pair<std::string, int>> found;
        wifi_scan_config_t cfg;
        std::memset(&cfg, 0, sizeof(cfg));
        cfg.show_hidden = false;
        // Bound the driver-side record list to what the portal can display.
        cfg.max_scan_ap_num = static_cast<uint8_t>(kMaxScanNetworks);

        esp_err_t err = esp_wifi_scan_start(&cfg, true);
        if (err != ESP_OK) {
            esp_wifi_clear_ap_list();
            ESP_LOGW(kTag, "Scan start failed: %s", esp_err_to_name(err));
            error = kErrorScanFailed;
            return found;
        }

        uint16_t total = 0;
        err = esp_wifi_scan_get_ap_num(&total);
        if (err != ESP_OK) {
            esp_wifi_clear_ap_list();
            ESP_LOGW(kTag, "Scan count failed: %s", esp_err_to_name(err));
            error = kErrorScanFailed;
            return found;
        }
        if (total == 0) {
            esp_wifi_clear_ap_list();
            return found;
        }

        uint16_t count = total;
        if (count > kMaxScanNetworks) count = static_cast<uint16_t>(kMaxScanNetworks);
        std::vector<wifi_ap_record_t> records(count);
        err = esp_wifi_scan_get_ap_records(&count, records.data());
        if (err != ESP_OK) {
            // The driver list is only freed by a successful get/clear; always
            // free it on failure to avoid leaking scan results.
            esp_wifi_clear_ap_list();
            ESP_LOGW(kTag, "Scan records failed: %s", esp_err_to_name(err));
            error = kErrorScanFailed;
            return found;
        }

        found.reserve(count);
        for (uint16_t i = 0; i < count; ++i) {
            const uint8_t *raw = records[i].ssid;
            size_t len = 0;
            while (len < 32 && raw[len] != 0) ++len;
            if (len == 0) continue;
            found.emplace_back(std::string(reinterpret_cast<const char *>(raw), len),
                               static_cast<int>(records[i].rssi));
        }
        // Strongest first, then de-duplicate SSIDs keeping the strongest entry.
        std::stable_sort(found.begin(), found.end(),
                         [](const auto &a, const auto &b) { return a.second > b.second; });
        std::vector<std::pair<std::string, int>> unique;
        unique.reserve(found.size());
        for (auto &item : found) {
            const bool seen = std::any_of(unique.begin(), unique.end(),
                                          [&item](const auto &entry) {
                                              return entry.first == item.first;
                                          });
            if (!seen) unique.push_back(std::move(item));
        }
        if (unique.size() > kMaxScanNetworks) unique.resize(kMaxScanNetworks);
        return unique;
    }
};

PortalHttp::PortalHttp() : impl_(new Impl()) {}

PortalHttp::~PortalHttp() = default;

bool PortalHttp::start(const Hooks &hooks)
{
    return impl_->start(hooks);
}

void PortalHttp::stop()
{
    impl_->stop();
}

void PortalHttp::pollTime()
{
    impl_->pollTime();
}

bool PortalHttp::running() const
{
    return impl_->running();
}

SetupPortalInfo PortalHttp::timeInfo() const
{
    return impl_->timeInfo();
}

int64_t PortalHttp::lastActivityUs() const
{
    return g_last_activity_us.load(std::memory_order_relaxed);
}
