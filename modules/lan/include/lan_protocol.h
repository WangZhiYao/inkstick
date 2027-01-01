#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "lan_types.h"
#include "time_settings.h"

// Pure LAN protocol layer: wire constants, JSON generation/parsing, token
// authorization, constant-time comparison and mDNS TXT construction. No
// ESP-IDF / NVS / socket dependencies, so it is host-testable.

// mDNS / HTTP contract.
constexpr char kLanMdnsService[] = "_inkstick";
constexpr char kLanMdnsProto[] = "_tcp";
constexpr char kLanServiceType[] = "_inkstick._tcp";
constexpr uint16_t kLanHttpPort = 80;
constexpr char kLanHostname[] = "inkstick";
constexpr char kLanModel[] = "inkstick";
constexpr char kLanProto[] = "1";
constexpr char kLanAuthHeader[] = "X-InkPost-Token";
constexpr size_t kLanMaxBodyBytes = 2048;

constexpr char kLanPathStatus[] = "/api/v1/status";
constexpr char kLanPathTimeConfig[] = "/api/v1/config/time";

constexpr char kLanErrorUnauthorized[] = "UNAUTHORIZED";
constexpr char kLanErrorNotFound[] = "NOT_FOUND";
constexpr char kLanErrorInvalidRequest[] = "INVALID REQUEST";
constexpr char kLanErrorSettingsNotSaved[] = "SETTINGS NOT SAVED";

constexpr size_t kLanTokenLength = 64;

// HTTP method strings used by the pure core and the ESP adapter.
constexpr char kLanMethodGet[] = "GET";
constexpr char kLanMethodPut[] = "PUT";

// Formats `inkstick-<12 lowercase hex>` from the 6-byte Wi-Fi STA MAC, using
// the same rule as the BLE device-token response.
std::string formatLanDeviceId(const uint8_t mac[6]);

// `{"ok":false,"error":"<error>"}` with JSON escaping.
std::string lanErrorJson(std::string_view error);

// 200 response for GET /api/v1/status.
std::string lanStatusJson(const LanStatus &status);

// 200 response for GET/PUT /api/v1/config/time.
std::string lanTimeConfigJson(const TimeConfig &config);

// Parses a complete PUT /api/v1/config/time body. Strict JSON object with the
// four required keys (`utc_offset_minutes` integer, `ntp_server1` string,
// `ntp_server2` string, `refresh_minutes` integer; unknown keys are skipped).
// On failure `error` is `INVALID REQUEST` (bad/oversized JSON, missing field,
// wrong type) or the time_settings validation error (`INVALID TIMEZONE`,
// `INVALID NTP SERVER`, `INVALID REFRESH`). The caller must not save unless
// this returns true.
bool parseLanTimeConfigJson(std::string_view body, TimeConfig &out, std::string &error);

// True when the token is exactly 64 lowercase hex characters.
bool isValidLanToken(std::string_view token);

// Constant-time comparison of two byte strings.
bool constantTimeEquals(std::string_view a, std::string_view b);

// Authorizes a request token against the stored device token. Missing/empty
// or malformed stored tokens never authorize; malformed presented tokens never
// authorize. Both sides are compared in constant time.
bool authorizeLanRequest(std::string_view presented, std::string_view stored);

// Thread-safe token cache: the main task refreshes it from NVS; HTTP handler
// tasks only call authorize(). Re-pairing updates NVS and the next main-task
// poll swaps the cached token without a restart. The cached token is never
// logged or exposed; clear() wipes its bytes.
class LanTokenCache {
public:
    LanTokenCache() = default;
    ~LanTokenCache();
    LanTokenCache(const LanTokenCache &) = delete;
    LanTokenCache &operator=(const LanTokenCache &) = delete;

    // Replaces the cached token. An empty or malformed token clears the cache
    // (no token => every request is unauthorized).
    void refresh(const std::string &token);
    void clear();
    bool hasToken() const;
    bool authorize(std::string_view presented) const;

private:
    mutable std::mutex mutex_;
    std::string token_;
};

// mDNS TXT items: device_id, model, fw, proto (in that deterministic order).
struct LanTxtItem {
    std::string key;
    std::string value;
};
std::vector<LanTxtItem> buildLanTxt(const LanIdentity &identity);
