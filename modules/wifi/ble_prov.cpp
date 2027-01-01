#include "ble_prov.h"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <utility>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_srp.h"
#include "esp_wifi_types.h"
#include "network_provisioning/manager.h"
#include "network_provisioning/scheme_ble.h"
#include "protocomm_security.h"

#include "portal_form.h"
#include "wifi_types.h"

namespace {

constexpr char kTag[] = "ink.wifi";

constexpr char kProvLabel[] = "inkstick";
constexpr char kProvVersion[] = "1";
constexpr char kTokenEndpoint[] = "device-token";

constexpr char kNotReadyJson[] = "{\"ok\":false,\"error\":\"NOT_READY\"}";
constexpr char kStoreFailedJson[] = "{\"ok\":false,\"error\":\"STORE_FAILED\"}";

void wipeString(std::string &value)
{
    for (char &c : value) c = '\0';
    value.clear();
}

}  // namespace

struct BleProv::Impl {
    EventSink sink;
    std::string device_id;

    bool manager_inited = false;
    bool started = false;

    // Salt/verifier for the current session. They must stay valid until the
    // manager is deinitialized (Security2 keeps pointers into them across
    // sessions in SESSION_ONLY mode).
    char *salt = nullptr;
    char *verifier = nullptr;
    int verifier_len = 0;
    protocomm_security2_params_t sec_params = {};

    esp_event_handler_instance_t prov_event_instance = nullptr;
    esp_event_handler_instance_t sec_event_instance = nullptr;

    std::atomic<bool> cred_success{false};
    std::atomic<bool> token_issued{false};
    std::atomic<bool> store_failed_issued{false};

    mutable std::mutex token_mutex;
    TokenState token_state = TokenState::NotReady;
    std::string token;

    void deliver(const WifiEvent &event)
    {
        if (sink) sink(event);
    }

    void unregisterEventHandlers()
    {
        if (sec_event_instance != nullptr) {
            esp_event_handler_instance_unregister(PROTOCOMM_SECURITY_SESSION_EVENT,
                                                  PROTOCOMM_SECURITY_SESSION_SETUP_OK,
                                                  sec_event_instance);
            sec_event_instance = nullptr;
        }
        if (prov_event_instance != nullptr) {
            esp_event_handler_instance_unregister(NETWORK_PROV_EVENT, ESP_EVENT_ANY_ID,
                                                  prov_event_instance);
            prov_event_instance = nullptr;
        }
    }

    void freeSaltVerifier()
    {
        if (salt != nullptr) {
            // Do NOT wipe a fixed kBlePinSaltLen bytes here: the upstream
            // esp_srp_gen_salt_verifier() returns a minimal-length big-endian
            // salt allocated via mbedtls_mpi_size(), which can be shorter than
            // salt_len when the top byte is zero (~1/256). Freeing is safe; a
            // fixed-size memset would write past that allocation.
            std::free(salt);
            salt = nullptr;
        }
        if (verifier != nullptr) {
            if (verifier_len > 0) std::memset(verifier, 0, static_cast<size_t>(verifier_len));
            std::free(verifier);
            verifier = nullptr;
        }
        verifier_len = 0;
        std::memset(&sec_params, 0, sizeof(sec_params));
    }

    void clearTokenMemory()
    {
        std::lock_guard<std::mutex> lock(token_mutex);
        wipeString(token);
        token_state = TokenState::NotReady;
        store_failed_issued.store(false);
    }

    void rollbackStart()
    {
        if (manager_inited) {
            network_prov_mgr_deinit();
            manager_inited = false;
        }
        unregisterEventHandlers();
        freeSaltVerifier();
        started = false;
        cred_success.store(false);
        token_issued.store(false);
        clearTokenMemory();
    }

    // ---- manager/security event callbacks (never block, never log secrets) --
    static void provEventHandler(void *arg, esp_event_base_t base, int32_t id, void *data)
    {
        auto *self = static_cast<Impl *>(arg);
        if (self == nullptr || base != NETWORK_PROV_EVENT) return;

        switch (id) {
        case NETWORK_PROV_START:
            ESP_LOGD(kTag, "BLE provisioning service started");
            break;
        case NETWORK_PROV_END:
            // SESSION_ONLY: provisioning stops but the transport + protocomm
            // session stay alive for the device-token endpoint. Never deinit here.
            ESP_LOGI(kTag, "BLE provisioning ended; transport kept alive");
            break;
        case NETWORK_PROV_DEINIT:
            ESP_LOGD(kTag, "BLE provisioning manager deinitialized");
            break;
#ifdef CONFIG_NETWORK_PROV_NETWORK_TYPE_WIFI
        case NETWORK_PROV_WIFI_CRED_RECV: {
            if (data == nullptr) break;
            const auto *sta = static_cast<const wifi_sta_config_t *>(data);
            size_t ssid_len = 0;
            while (ssid_len < sizeof(sta->ssid) && sta->ssid[ssid_len] != '\0') ++ssid_len;
            size_t pass_len = 0;
            while (pass_len < sizeof(sta->password) && sta->password[pass_len] != '\0') ++pass_len;
            std::string ssid(reinterpret_cast<const char *>(sta->ssid), ssid_len);
            std::string pass(reinterpret_cast<const char *>(sta->password), pass_len);
            if (!portal_form::validSsid(ssid) || !portal_form::validPassword(pass)) {
                // No content in the warning: never log the password.
                ESP_LOGW(kTag, "BLE credentials ignored (invalid SSID or password)");
                break;
            }
            self->deliver(WifiEvent::bleCredReceived(std::move(ssid), std::move(pass)));
            break;
        }
        case NETWORK_PROV_WIFI_CRED_FAIL: {
            WifiEvent event = WifiEvent::bleCredFailed();
            if (data != nullptr) {
                event.reason =
                    static_cast<int>(*static_cast<const network_prov_wifi_sta_fail_reason_t *>(data));
            }
            self->deliver(event);
            break;
        }
        case NETWORK_PROV_WIFI_CRED_SUCCESS:
            // Only raise the flag. The main task reads the netif IP, generates
            // the token and runs the NVS save.
            self->cred_success.store(true);
            break;
#endif  // CONFIG_NETWORK_PROV_NETWORK_TYPE_WIFI
        default:
            break;
        }
    }

    static void secEventHandler(void *arg, esp_event_base_t base, int32_t id, void *data)
    {
        (void)data;
        auto *self = static_cast<Impl *>(arg);
        if (self == nullptr || base != PROTOCOMM_SECURITY_SESSION_EVENT) return;
        if (id == PROTOCOMM_SECURITY_SESSION_SETUP_OK) {
            self->deliver(WifiEvent::bleSecureSession());
        }
    }

    // device-token endpoint handler: memory/lock reads only, no NVS, no logs.
    // inbuf/inlen are ignored; clients must send a NON-EMPTY request body (contract: "{}").
    // An empty Sec2 plaintext encrypts to a bare 16-byte tag and protocomm's sec2_decrypt()
    // then fails on malloc(0) (NULL on ESP-IDF) with ESP_ERR_NO_MEM, which protocomm surfaces
    // as BLE_ATT_ERR_INVALID_PDU (0x04); the Android provisioning library disconnects on that.
    static esp_err_t tokenEndpointHandler(uint32_t session_id, const uint8_t *inbuf,
                                          ssize_t inlen, uint8_t **outbuf, ssize_t *outlen,
                                          void *priv_data)
    {
        (void)session_id;
        (void)inbuf;
        (void)inlen;
        auto *self = static_cast<Impl *>(priv_data);
        if (self == nullptr || outbuf == nullptr || outlen == nullptr) {
            return ESP_ERR_INVALID_ARG;
        }

        std::string response;
        bool issued = false;
        bool store_failed = false;
        {
            std::lock_guard<std::mutex> lock(self->token_mutex);
            if (self->token_state == TokenState::Ready && !self->token.empty()) {
                response = "{\"ver\":1,\"device_id\":\"";
                response += self->device_id;
                response += "\",\"token\":\"";
                response += self->token;
                response += "\"}";
                issued = true;
            } else if (self->token_state == TokenState::StoreFailed) {
                response = kStoreFailedJson;
                store_failed = true;
            } else {
                response = kNotReadyJson;
            }
        }
        uint8_t *buffer = static_cast<uint8_t *>(std::malloc(response.size() + 1));
        if (buffer == nullptr) return ESP_ERR_NO_MEM;
        std::memcpy(buffer, response.data(), response.size());
        buffer[response.size()] = '\0';
        *outbuf = buffer;
        *outlen = static_cast<ssize_t>(response.size());
        // Only mark the response as served once the response buffer was handed
        // out successfully (a failed allocation must not stop BLE early).
        if (issued) self->token_issued.store(true);
        if (store_failed) self->store_failed_issued.store(true);
        return ESP_OK;
    }
};

BleProv::BleProv() : impl_(new Impl()) {}

BleProv::~BleProv()
{
    stop();
}

void BleProv::setEventSink(EventSink sink)
{
    impl_->sink = std::move(sink);
}

void BleProv::setDeviceId(std::string device_id)
{
    std::lock_guard<std::mutex> lock(impl_->token_mutex);
    impl_->device_id = std::move(device_id);
}

bool BleProv::managerInited() const
{
    return impl_->manager_inited;
}

bool BleProv::start(const std::string &ble_name, const std::string &pin)
{
    Impl &d = *impl_;
    if (d.manager_inited || d.started) {
        ESP_LOGW(kTag, "BLE provisioning manager already initialized");
        return false;
    }

    // Fresh random 16-byte salt + SRP6a verifier for this session's PIN.
    char *salt = nullptr;
    char *verifier = nullptr;
    int verifier_len = 0;
    esp_err_t err = esp_srp_gen_salt_verifier(
        kProvUsername, static_cast<int>(std::strlen(kProvUsername)), pin.c_str(),
        static_cast<int>(pin.size()), &salt, kBlePinSaltLen, &verifier, &verifier_len);
    if (err != ESP_OK || salt == nullptr || verifier == nullptr || verifier_len <= 0) {
        ESP_LOGE(kTag, "BLE pairing start failed: SRP salt/verifier generation (%s)",
                 esp_err_to_name(err));
        if (salt != nullptr) std::free(salt);
        if (verifier != nullptr) std::free(verifier);
        return false;
    }
    d.salt = salt;
    d.verifier = verifier;
    d.verifier_len = verifier_len;
    d.sec_params.salt = salt;
    d.sec_params.salt_len = static_cast<uint16_t>(kBlePinSaltLen);
    d.sec_params.verifier = verifier;
    d.sec_params.verifier_len = static_cast<uint16_t>(verifier_len);

    // Register manager + security-session event handlers before starting so no
    // event (including NETWORK_PROV_INIT) is missed.
    err = esp_event_handler_instance_register(NETWORK_PROV_EVENT, ESP_EVENT_ANY_ID,
                                              &Impl::provEventHandler, &d,
                                              &d.prov_event_instance);
    if (err == ESP_OK) {
        err = esp_event_handler_instance_register(PROTOCOMM_SECURITY_SESSION_EVENT,
                                                  PROTOCOMM_SECURITY_SESSION_SETUP_OK,
                                                  &Impl::secEventHandler, &d,
                                                  &d.sec_event_instance);
    }
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "BLE pairing start failed: event handler registration (%s)",
                 esp_err_to_name(err));
        d.rollbackStart();
        return false;
    }

    network_prov_mgr_config_t config = {};
    config.scheme = network_prov_scheme_ble;
    // NONE scheme handler: FREE_BLE/FREE_BTDM call esp_bt_mem_release(), which
    // is one-shot and would make a later pairing session impossible to start.
    config.scheme_event_handler.event_cb = nullptr;
    config.scheme_event_handler.user_data = nullptr;
    config.app_event_handler.event_cb = nullptr;
    config.app_event_handler.user_data = nullptr;
    config.mode = NETWORK_PROV_MODE_SESSION_ONLY;
#ifdef CONFIG_NETWORK_PROV_NETWORK_TYPE_WIFI
    config.network_prov_wifi_conn_cfg.wifi_conn_attempts = 3;
#endif

    err = network_prov_mgr_init(config);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "BLE pairing start failed: manager init (%s)", esp_err_to_name(err));
        d.rollbackStart();
        return false;
    }
    d.manager_inited = true;

    static const char *kCapabilities[] = {"device-token"};
    err = network_prov_mgr_set_app_info(kProvLabel, kProvVersion, kCapabilities, 1);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "BLE pairing start failed: app info (%s)", esp_err_to_name(err));
        d.rollbackStart();
        return false;
    }

    // The custom endpoint must exist before the transport starts; in
    // SESSION_ONLY it stays registered after provisioning auto-stops.
    err = network_prov_mgr_endpoint_create(kTokenEndpoint);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "BLE pairing start failed: endpoint create (%s)", esp_err_to_name(err));
        d.rollbackStart();
        return false;
    }

    err = network_prov_mgr_enable_provisioning();
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "BLE pairing start failed: enable provisioning (%s)",
                 esp_err_to_name(err));
        d.rollbackStart();
        return false;
    }

    err = network_prov_mgr_start_provisioning(NETWORK_PROV_SECURITY_2, &d.sec_params,
                                              ble_name.c_str(), nullptr);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "BLE pairing start failed: start provisioning (%s)",
                 esp_err_to_name(err));
        d.rollbackStart();
        return false;
    }

    // Handlers can only be registered once provisioning has started.
    err = network_prov_mgr_endpoint_register(kTokenEndpoint, &Impl::tokenEndpointHandler, &d);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "BLE pairing start failed: endpoint register (%s)",
                 esp_err_to_name(err));
        d.rollbackStart();
        return false;
    }

    d.started = true;
    d.cred_success.store(false);
    d.token_issued.store(false);
    d.clearTokenMemory();
    return true;
}

void BleProv::stop()
{
    Impl &d = *impl_;
    const bool had_manager = d.manager_inited;
    d.started = false;

    if (d.manager_inited) {
        // The only place that tears the BLE transport down. In SESSION_ONLY
        // mode the manager keeps the transport alive after NETWORK_PROV_END.
        const esp_err_t err = network_prov_mgr_deinit();
        if (err != ESP_OK) {
            ESP_LOGW(kTag, "BLE provisioning manager deinit failed: %s", esp_err_to_name(err));
        }
        d.manager_inited = false;
    }
    d.unregisterEventHandlers();
    d.freeSaltVerifier();
    d.cred_success.store(false);
    d.token_issued.store(false);
    d.clearTokenMemory();
    if (had_manager) ESP_LOGD(kTag, "BLE provisioning manager stopped");
}

bool BleProv::credSuccessPending() const
{
    return impl_->cred_success.load();
}

void BleProv::clearCredSuccess()
{
    impl_->cred_success.store(false);
}

bool BleProv::takeTokenIssued()
{
    return impl_->token_issued.exchange(false);
}

bool BleProv::takeStoreFailedIssued()
{
    return impl_->store_failed_issued.exchange(false);
}

void BleProv::setTokenReady(const std::string &token)
{
    std::lock_guard<std::mutex> lock(impl_->token_mutex);
    impl_->token = token;
    impl_->token_state = TokenState::Ready;
}

void BleProv::setTokenStoreFailed()
{
    std::lock_guard<std::mutex> lock(impl_->token_mutex);
    wipeString(impl_->token);
    impl_->token_state = TokenState::StoreFailed;
}

void BleProv::clearToken()
{
    impl_->clearTokenMemory();
}

void BleProv::resetProvisioningState()
{
    Impl &d = *impl_;
    if (!d.manager_inited) {
        ESP_LOGW(kTag, "BLE provisioning state reset requested without manager");
        return;
    }
    const esp_err_t err = network_prov_mgr_reset_wifi_sm_state_on_failure();
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "BLE provisioning state reset failed: %s", esp_err_to_name(err));
    }
}
