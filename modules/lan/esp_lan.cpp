#include "lan_service.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "esp_app_desc.h"
#include "esp_err.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "mdns.h"
#include "nvs.h"

#include "lan_core.h"
#include "lan_protocol.h"
#include "lan_types.h"
#include "wifi_types.h"

namespace {

constexpr char kTag[] = "ink.lan";

constexpr char kNvsNamespace[] = "inkstick";
constexpr char kNvsKeyToken[] = "device_token";
constexpr size_t kMaxTokenStorageBytes = 128;
constexpr char kFallbackDeviceId[] = "inkstick-000000000000";
constexpr size_t kHttpStackSize = 8192;
constexpr int kMaxBodyReadTimeouts = 3;

void wipeString(std::string &value)
{
    for (char &c : value) c = '\0';
    value.clear();
}

const char *methodName(int method)
{
    switch (method) {
    case HTTP_GET: return kLanMethodGet;
    case HTTP_PUT: return kLanMethodPut;
    case HTTP_POST: return "POST";
    case HTTP_DELETE: return "DELETE";
    case HTTP_HEAD: return "HEAD";
    case HTTP_OPTIONS: return "OPTIONS";
    case HTTP_PATCH: return "PATCH";
    default: return "OTHER";
    }
}

const char *statusLine(int status)
{
    switch (status) {
    case 200: return "200 OK";
    case 400: return "400 Bad Request";
    case 401: return "401 Unauthorized";
    case 404: return "404 Not Found";
    default: return "500 Internal Server Error";
    }
}

// Reads the device token from NVS. Main task only. Never logs the value; any
// read failure is reported as "no token" so LAN auth fails closed.
bool readDeviceToken(std::string &out)
{
    out.clear();
    nvs_handle_t handle = 0;
    if (nvs_open(kNvsNamespace, NVS_READONLY, &handle) != ESP_OK) {
        return false;
    }
    size_t length = 0;
    esp_err_t err = nvs_get_str(handle, kNvsKeyToken, nullptr, &length);
    if (err == ESP_OK && length > 0 && length <= kMaxTokenStorageBytes) {
        std::string buffer(length, '\0');
        size_t actual = length;
        err = nvs_get_str(handle, kNvsKeyToken, &buffer[0], &actual);
        if (err == ESP_OK && actual > 0 && actual <= buffer.size()) {
            out.assign(buffer.data(), actual - 1);
        } else {
            out.clear();
        }
        wipeString(buffer);
    }
    nvs_close(handle);
    return isValidLanToken(out);
}

class EspLan : public LanService {
public:
    EspLan() = default;
    ~EspLan() override { shutdown(); }

    bool init(const TimeConfig &initial_config) override
    {
        if (initialized_) return true;
        if (shutdown_done_) return false;

        identity_ = buildIdentity();
        core_ = std::make_unique<LanCore>(identity_);
        {
            LanObservation none;
            bool has_pending = false;
            TimeConfig pending;
            core_->poll(none, initial_config, has_pending, pending);
        }

        std::string token;
        if (readDeviceToken(token)) {
            core_->refreshToken(token);
        } else {
            core_->clearToken();
        }
        wipeString(token);

        httpd_config_t config = HTTPD_DEFAULT_CONFIG();
        config.server_port = kLanHttpPort;
        config.max_uri_handlers = 4;
        config.stack_size = kHttpStackSize;
        config.lru_purge_enable = true;
        config.uri_match_fn = httpd_uri_match_wildcard;
        esp_err_t err = httpd_start(&server_, &config);
        if (err != ESP_OK) {
            ESP_LOGE(kTag, "HTTP server start failed: %s", esp_err_to_name(err));
            server_ = nullptr;
            core_.reset();
            return false;
        }

        httpd_uri_t uri = {};
        uri.uri = "/*";
        uri.method = static_cast<httpd_method_t>(HTTP_ANY);
        uri.handler = &EspLan::httpHandler;
        uri.user_ctx = this;
        err = httpd_register_uri_handler(server_, &uri);
        if (err != ESP_OK) {
            ESP_LOGE(kTag, "HTTP handler register failed: %s", esp_err_to_name(err));
            httpd_stop(server_);
            server_ = nullptr;
            core_.reset();
            return false;
        }

        const bool mdns_ok = startMdns();
        initialized_ = true;
        if (mdns_ok) {
            ESP_LOGI(kTag, "LAN API started: HTTP port %u, mDNS %s on %s.local",
                     static_cast<unsigned>(kLanHttpPort), kLanServiceType, kLanHostname);
        } else {
            ESP_LOGW(kTag,
                     "LAN API started without mDNS: HTTP port %u (manual IP fallback only)",
                     static_cast<unsigned>(kLanHttpPort));
        }
        return true;
    }

    bool poll(const LanObservation &observation, const TimeConfig &config,
              TimeConfig &pending_config) override
    {
        if (!core_ || shutdown_done_) return false;
        std::string token;
        if (readDeviceToken(token)) {
            core_->refreshToken(token);
        } else {
            core_->clearToken();
        }
        wipeString(token);
        bool has_pending = false;
        core_->poll(observation, config, has_pending, pending_config);
        return has_pending;
    }

    void completeTimeConfig(bool ok, const std::string &error,
                            const TimeConfig &applied) override
    {
        if (core_) core_->completeTimeConfig(ok, error, applied);
    }

    void shutdown() override
    {
        if (shutdown_done_) return;
        shutdown_done_ = true;
        initialized_ = false;
        if (core_) {
            core_->shutdown();  // wake a waiting PUT so httpd_stop can finish
        }
        if (server_ != nullptr) {
            const esp_err_t err = httpd_stop(server_);
            if (err != ESP_OK) {
                ESP_LOGW(kTag, "HTTP server stop failed: %s", esp_err_to_name(err));
            }
            server_ = nullptr;
        }
        if (mdns_started_) {
            mdns_free();
            mdns_started_ = false;
        }
        for (LanTxtItem &item : txt_items_) {
            wipeString(item.value);
            wipeString(item.key);
        }
        txt_items_.clear();
        core_.reset();
        ESP_LOGI(kTag, "LAN API stopped");
    }

private:
    LanIdentity buildIdentity() const
    {
        LanIdentity identity;
        identity.model = kLanModel;
        uint8_t mac[6] = {};
        if (esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK) {
            identity.device_id = formatLanDeviceId(mac);
        } else {
            identity.device_id = kFallbackDeviceId;
            ESP_LOGW(kTag, "Could not read STA MAC; using fallback LAN identity");
        }
        const esp_app_desc_t *description = esp_app_get_description();
        if (description != nullptr && description->version[0] != '\0') {
            identity.fw = description->version;
        }
        return identity;
    }

    bool startMdns()
    {
        esp_err_t err = mdns_init();
        if (err != ESP_OK) {
            ESP_LOGW(kTag, "mDNS init failed: %s", esp_err_to_name(err));
            return false;
        }
        err = mdns_hostname_set(kLanHostname);
        if (err != ESP_OK) {
            ESP_LOGW(kTag, "mDNS hostname set failed: %s", esp_err_to_name(err));
            mdns_free();
            return false;
        }
        const std::string instance =
            identity_.device_id.empty() ? std::string(kLanModel) : identity_.device_id;
        err = mdns_instance_name_set(instance.c_str());
        if (err != ESP_OK) {
            ESP_LOGW(kTag, "mDNS instance name set failed: %s", esp_err_to_name(err));
            mdns_free();
            return false;
        }
        txt_items_ = buildLanTxt(identity_);
        std::vector<mdns_txt_item_t> txt;
        txt.reserve(txt_items_.size());
        for (const LanTxtItem &item : txt_items_) {
            mdns_txt_item_t entry = {};
            entry.key = item.key.c_str();
            entry.value = item.value.c_str();
            txt.push_back(entry);
        }
        err = mdns_service_add(instance.c_str(), kLanMdnsService, kLanMdnsProto,
                               kLanHttpPort, txt.empty() ? nullptr : txt.data(), txt.size());
        if (err != ESP_OK) {
            ESP_LOGW(kTag, "mDNS service add failed: %s", esp_err_to_name(err));
            mdns_free();
            return false;
        }
        mdns_started_ = true;
        return true;
    }

    static esp_err_t httpHandler(httpd_req_t *req)
    {
        EspLan *self = req != nullptr ? static_cast<EspLan *>(req->user_ctx) : nullptr;
        if (self == nullptr || !self->core_) {
            return ESP_FAIL;
        }

        LanHttpRequest request;
        request.method = methodName(req->method);
        std::string raw_uri(req->uri);
        const size_t query = raw_uri.find('?');
        if (query != std::string::npos) raw_uri.resize(query);
        request.path = std::move(raw_uri);

        const char *token_value = nullptr;
        size_t token_length = 0;
        if (httpd_req_get_hdr_value_str_ptr(req, kLanAuthHeader, &token_value,
                                            &token_length) == ESP_OK &&
            token_value != nullptr) {
            request.has_token_header = true;
            request.token.assign(token_value, token_length);
        }

        if (req->method == HTTP_PUT) {
            std::string body;
            if (req->content_len > kLanMaxBodyBytes) {
                // Oversized body: still drain a bounded prefix (so the client
                // can receive the response), then hand a >limit body to the
                // parser so it returns INVALID REQUEST.
                readBodyBounded(req, body, kLanMaxBodyBytes + 1);
                request.body.assign(kLanMaxBodyBytes + 1, ' ');
            } else if (!readBodyBounded(req, body, kLanMaxBodyBytes)) {
                request.body.clear();  // malformed/incomplete body -> INVALID REQUEST
            } else {
                request.body = std::move(body);
            }
        }

        LanHttpResponse response = self->core_->handle(request);
        const esp_err_t send_err = self->sendResponse(req, response);
        ESP_LOGI(kTag, "%s %s -> %d (%s)", request.method.c_str(), request.path.c_str(),
                 response.status, response.reason.c_str());
        return send_err == ESP_OK ? ESP_OK : ESP_FAIL;
    }

    static bool readBodyBounded(httpd_req_t *req, std::string &body, size_t max_bytes)
    {
        body.clear();
        const size_t to_read =
            req->content_len < max_bytes ? static_cast<size_t>(req->content_len) : max_bytes;
        if (to_read == 0) return true;
        body.reserve(to_read);
        size_t remaining = to_read;
        int timeouts = 0;
        char buffer[256];
        while (remaining > 0) {
            const size_t chunk = remaining < sizeof(buffer) ? remaining : sizeof(buffer);
            const int received = httpd_req_recv(req, buffer, chunk);
            if (received == HTTPD_SOCK_ERR_TIMEOUT) {
                if (++timeouts > kMaxBodyReadTimeouts) return false;
                continue;
            }
            if (received <= 0) return false;
            body.append(buffer, static_cast<size_t>(received));
            remaining -= static_cast<size_t>(received);
        }
        return true;
    }

    esp_err_t sendResponse(httpd_req_t *req, const LanHttpResponse &response)
    {
        esp_err_t err = httpd_resp_set_type(req, "application/json");
        if (err == ESP_OK) err = httpd_resp_set_status(req, statusLine(response.status));
        if (err == ESP_OK) {
            err = httpd_resp_send(req, response.body.data(),
                                  static_cast<ssize_t>(response.body.size()));
        }
        return err;
    }

    std::unique_ptr<LanCore> core_;
    LanIdentity identity_;
    httpd_handle_t server_ = nullptr;
    bool mdns_started_ = false;
    bool initialized_ = false;
    bool shutdown_done_ = false;
    std::vector<LanTxtItem> txt_items_;
};

}  // namespace

std::unique_ptr<LanService> createLanService()
{
    return std::unique_ptr<LanService>(new EspLan());
}
