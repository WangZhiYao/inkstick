#include "esp_clock.h"

#include <atomic>
#include <ctime>
#include <string>
#include <sys/time.h>

#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "nvs.h"
#include "sticky_rtc.h"

namespace {

constexpr char kTag[] = "ink.time";
constexpr char kNvsNamespace[] = "inkstick";
constexpr char kNvsKeyTimeTrusted[] = "time_trusted";
constexpr char kNvsKeyUtcOffset[] = "time_offset_min";
// NVS keys are limited to NVS_KEY_NAME_MAX_SIZE - 1 = 15 characters.
// Keep every key at or below that; "time_refresh_min" was 16 and made every
// save fail with ESP_ERR_NVS_KEY_TOO_LONG.
constexpr char kNvsKeyTimeRefresh[] = "time_refresh";
constexpr char kNvsKeyNtp1[] = "ntp_server1";
constexpr char kNvsKeyNtp2[] = "ntp_server2";
constexpr size_t kMaxStoredStringBytes = 96;

static_assert(sizeof(kNvsKeyTimeTrusted) - 1 <= NVS_KEY_NAME_MAX_SIZE - 1,
              "NVS key too long");
static_assert(sizeof(kNvsKeyUtcOffset) - 1 <= NVS_KEY_NAME_MAX_SIZE - 1,
              "NVS key too long");
static_assert(sizeof(kNvsKeyTimeRefresh) - 1 <= NVS_KEY_NAME_MAX_SIZE - 1,
              "NVS key too long");
static_assert(sizeof(kNvsKeyNtp1) - 1 <= NVS_KEY_NAME_MAX_SIZE - 1, "NVS key too long");
static_assert(sizeof(kNvsKeyNtp2) - 1 <= NVS_KEY_NAME_MAX_SIZE - 1, "NVS key too long");

// SNTP callback runs in the lwIP/tcpip task and needs a C function pointer, so
// it reaches the single active adapter through this atomic pointer.
std::atomic<EspClock *> s_active_clock{nullptr};

RtcDateTime toRtcDateTime(const RtcTime &utc)
{
    RtcDateTime rtc;
    rtc.year = utc.year;
    rtc.month = utc.month;
    rtc.day = utc.day;
    rtc.hour = utc.hour;
    rtc.minute = utc.minute;
    rtc.second = utc.second;
    return rtc;
}

RtcTime toRtcTime(const RtcDateTime &rtc)
{
    RtcTime utc;
    utc.year = rtc.year;
    utc.month = rtc.month;
    utc.day = rtc.day;
    utc.hour = rtc.hour;
    utc.minute = rtc.minute;
    utc.second = rtc.second;
    return utc;
}

// Reads the persisted trust flag. Returns true when the flag was read (or is
// legitimately absent: no namespace/key means "untrusted"). Returns false on
// an unexpected NVS error so callers can attempt a best-effort clear.
bool readTrustedFlag(bool &trusted)
{
    trusted = false;
    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open(kNvsNamespace, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return true;
    }
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "time_trusted flag not readable (NVS open failed: %s)",
                 esp_err_to_name(err));
        return false;
    }
    uint8_t value = 0;
    err = nvs_get_u8(handle, kNvsKeyTimeTrusted, &value);
    nvs_close(handle);
    if (err == ESP_OK) {
        trusted = value != 0;
        return true;
    }
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return true;
    }
    ESP_LOGW(kTag, "time_trusted flag not readable (NVS get failed: %s)",
             esp_err_to_name(err));
    return false;
}

// Persists the trust flag, skipping redundant writes to limit flash wear.
// NVS is thread-safe; callers log on failure with their own context.
esp_err_t persistTrustedFlag(bool trusted)
{
    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open(kNvsNamespace, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    const uint8_t wanted = trusted ? 1U : 0U;
    uint8_t current = 0;
    const esp_err_t read_err = nvs_get_u8(handle, kNvsKeyTimeTrusted, &current);
    if (read_err == ESP_OK && current == wanted) {
        nvs_close(handle);
        return ESP_OK;
    }
    if (read_err == ESP_ERR_NVS_NOT_FOUND && wanted == 0U) {
        nvs_close(handle);
        return ESP_OK;  // Nothing stored already means untrusted.
    }
    err = nvs_set_u8(handle, kNvsKeyTimeTrusted, wanted);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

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
    out.assign(buffer.data(), actual - 1);  // strip trailing NUL
    return ESP_OK;
}

void loadTimeConfig(TimeConfig &config)
{
    config = TimeConfig{};
    nvs_handle_t handle = 0;
    if (nvs_open(kNvsNamespace, NVS_READONLY, &handle) != ESP_OK) {
        return;  // no namespace yet: defaults
    }

    int32_t offset = 0;
    if (nvs_get_i32(handle, kNvsKeyUtcOffset, &offset) == ESP_OK) {
        if (time_settings::validOffset(offset)) {
            config.utc_offset_minutes = offset;
        } else {
            ESP_LOGW(kTag, "Stored time offset %ld invalid; using default UTC+08:00",
                     static_cast<long>(offset));
        }
    }

    uint16_t refresh = 0;
    if (nvs_get_u16(handle, kNvsKeyTimeRefresh, &refresh) == ESP_OK) {
        if (time_settings::validRefresh(refresh)) {
            config.refresh_minutes = refresh;
        } else {
            ESP_LOGW(kTag, "Stored time refresh %u invalid; using default %d min",
                     static_cast<unsigned>(refresh), kDefaultTimeRefreshMinutes);
        }
    }

    std::string server;
    if (readNvsString(handle, kNvsKeyNtp1, server) == ESP_OK) {
        if (time_settings::validServer(server, false)) {
            config.ntp_server1 = server;
        } else {
            ESP_LOGW(kTag, "Stored NTP server 1 invalid; using default %s",
                     config.ntp_server1.c_str());
        }
    }
    server.clear();
    if (readNvsString(handle, kNvsKeyNtp2, server) == ESP_OK) {
        if (time_settings::validServer(server, true)) {
            config.ntp_server2 = server;
        } else {
            ESP_LOGW(kTag, "Stored NTP server 2 invalid; using default %s",
                     config.ntp_server2.c_str());
        }
    }
    nvs_close(handle);
    ESP_LOGI(kTag, "Time settings loaded: offset %s, refresh %d min, ntp %s%s%s",
             time_settings::formatOffset(config.utc_offset_minutes).c_str(),
             config.refresh_minutes, config.ntp_server1.c_str(),
             config.ntp_server2.empty() ? "" : " / ", config.ntp_server2.c_str());
}

bool saveTimeConfig(const TimeConfig &config)
{
    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open(kNvsNamespace, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "NVS open failed: %s", esp_err_to_name(err));
        return false;
    }
    err = nvs_set_i32(handle, kNvsKeyUtcOffset, config.utc_offset_minutes);
    if (err == ESP_OK) {
        err = nvs_set_u16(handle, kNvsKeyTimeRefresh,
                          static_cast<uint16_t>(config.refresh_minutes));
    }
    if (err == ESP_OK) {
        err = nvs_set_str(handle, kNvsKeyNtp1, config.ntp_server1.c_str());
    }
    if (err == ESP_OK) {
        // Store an empty string rather than erasing the key: absent means
        // "never configured" -> default ntp.aliyun.com, while an explicit
        // empty secondary server must stay empty across boots.
        err = nvs_set_str(handle, kNvsKeyNtp2, config.ntp_server2.c_str());
    }
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "Saving time settings failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

}  // namespace

EspClock::EspClock()
{
    s_active_clock.store(this);
}

EspClock::~EspClock()
{
    shutdown();
    if (s_active_clock.load() == this) {
        s_active_clock.store(nullptr);
    }
}

bool EspClock::init()
{
    loadTimeConfig(config_);

    bool stored_trusted = false;
    const bool trust_read_ok = readTrustedFlag(stored_trusted);
    time_trusted_.store(false);

    // Every RTC-init path that ends up invalid also clears any persisted trust
    // flag, so a stale flag cannot validate a dead or freshly seeded RTC.
    const auto clear_trust_flag = [&](const char *reason) {
        time_trusted_.store(false);
        if (trust_read_ok && !stored_trusted) {
            return;
        }
        const esp_err_t clear_err = persistTrustedFlag(false);
        if (clear_err == ESP_OK) {
            ESP_LOGI(kTag, "Cleared time_trusted flag (%s)", reason);
        } else {
            ESP_LOGW(kTag, "Failed to clear time_trusted flag (%s): %s", reason,
                     esp_err_to_name(clear_err));
        }
    };

    RtcDateTime rtc{};
    const esp_err_t read_err = sticky_rtc_read(rtc);
    if (read_err != ESP_OK) {
        // Absent RTC, VL flag, malformed BCD or an I2C error: seed the far-past
        // sentinel when the RTC is writable, then stay invalid.
        ESP_LOGW(kTag,
                 "RTC read failed: %s; attempting 2000-01-01 sentinel seed "
                 "(time invalid)",
                 esp_err_to_name(read_err));
        const esp_err_t seed_err =
            sticky_rtc_set_time(toRtcDateTime(wall_clock::kDemoEpoch));
        if (seed_err != ESP_OK) {
            ESP_LOGW(kTag, "RTC sentinel seed write failed: %s (time stays invalid)",
                     esp_err_to_name(seed_err));
        } else {
            ESP_LOGI(kTag, "RTC seeded with 2000-01-01 sentinel (time invalid)");
        }
        clear_trust_flag("invalid RTC");
        return true;
    }

    const RtcTime utc = toRtcTime(rtc);
    if (wall_clock::isSentinelTime(utc)) {
        // Already the 2000-01-01 sentinel (or another implausible far-past
        // date): no rewrite needed, and any old trust flag is stale.
        ESP_LOGW(kTag,
                 "RTC holds invalid sentinel time %04d-%02d-%02d %02d:%02d:%02d; "
                 "time invalid",
                 utc.year, utc.month, utc.day, utc.hour, utc.minute, utc.second);
        clear_trust_flag("sentinel RTC");
        return true;
    }

    if (wall_clock::isLegacyDemoWindow(utc) && !stored_trusted) {
        // Old firmware seeded 2026-01-01 and ran for days without SNTP. Without
        // the trust flag that date range is a demo artifact, not real time.
        ESP_LOGW(kTag,
                 "RTC holds legacy demo time %04d-%02d-%02d %02d:%02d:%02d "
                 "(untrusted); rewriting to 2000-01-01 sentinel (time invalid)",
                 utc.year, utc.month, utc.day, utc.hour, utc.minute, utc.second);
        const esp_err_t seed_err =
            sticky_rtc_set_time(toRtcDateTime(wall_clock::kDemoEpoch));
        if (seed_err != ESP_OK) {
            ESP_LOGW(kTag, "RTC rewrite to sentinel failed: %s (time stays invalid)",
                     esp_err_to_name(seed_err));
        } else {
            ESP_LOGI(kTag,
                     "RTC rewritten to 2000-01-01 sentinel (legacy demo time invalid)");
        }
        clear_trust_flag("legacy demo time");
        return true;
    }

    time_trusted_.store(stored_trusted);
    if (wall_clock::isLegacyDemoWindow(utc)) {
        // Only reachable with the trust flag set: a genuine SNTP sync landed on
        // 2026-01-01..07, which the old date-only heuristic wrongly rejected.
        ESP_LOGI(kTag,
                 "RTC time %04d-%02d-%02d %02d:%02d:%02d in legacy demo window "
                 "accepted (time_trusted)",
                 utc.year, utc.month, utc.day, utc.hour, utc.minute, utc.second);
    } else {
        ESP_LOGI(kTag, "RTC time %04d-%02d-%02d %02d:%02d:%02d accepted (%s)",
                 utc.year, utc.month, utc.day, utc.hour, utc.minute, utc.second,
                 stored_trusted ? "trusted" : "plausible untrusted");
    }
    return true;
}

ClockSnapshot EspClock::snapshot()
{
    RtcDateTime rtc{};
    const esp_err_t read_err = sticky_rtc_read(rtc);
    const bool read_ok = read_err == ESP_OK;
    RtcTime utc{};
    if (read_ok) {
        utc = toRtcTime(rtc);
    }
    return wall_clock::makeSnapshot(utc, read_ok, time_trusted_.load(),
                                    esp_timer_get_time(), sntp_synced_.load(),
                                    config_.utc_offset_minutes);
}

TimeConfig EspClock::config() const
{
    return config_;
}

bool EspClock::setConfig(const TimeConfig &config, std::string &error)
{
    if (!time_settings::validate(config, error)) {
        return false;
    }
    if (!saveTimeConfig(config)) {
        error = kTimeErrorSave;
        return false;
    }
    config_ = config;
    ESP_LOGI(kTag, "Time settings applied: offset %s, refresh %d min, ntp %s%s%s",
             time_settings::formatOffset(config_.utc_offset_minutes).c_str(),
             config_.refresh_minutes, config_.ntp_server1.c_str(),
             config_.ntp_server2.empty() ? "" : " / ", config_.ntp_server2.c_str());
    error.clear();
    return true;
}

void EspClock::service(bool wifi_connected)
{
    if (!wifi_connected) {
        return;
    }
    if (sntp_started_) {
        if (active_ntp_[0] == config_.ntp_server1 &&
            active_ntp_[1] == config_.ntp_server2) {
            return;
        }
        // Server names changed: stop the running instance before releasing the
        // strings lwIP holds pointers to, then restart below.
        esp_netif_sntp_deinit();
        sntp_started_ = false;
        if (s_active_clock.load() == this) {
            s_active_clock.store(nullptr);
        }
        active_ntp_[0].clear();
        active_ntp_[1].clear();
        ESP_LOGI(kTag, "SNTP restarting with new servers");
    }

    active_ntp_[0] = config_.ntp_server1;
    active_ntp_[1] = config_.ntp_server2;
    const size_t server_count = active_ntp_[1].empty() ? 1 : 2;
    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(
        1, ESP_SNTP_SERVER_LIST("pool.ntp.org"));
    config.num_of_servers = server_count;
    config.servers[0] = active_ntp_[0].c_str();
    if (server_count > 1) {
        config.servers[1] = active_ntp_[1].c_str();
    }
    config.sync_cb = &EspClock::sntpSyncCallback;
    config.wait_for_sync = false;
    config.start = true;

    s_active_clock.store(this);
    const esp_err_t err = esp_netif_sntp_init(&config);
    if (err != ESP_OK) {
        // Leave sntp_started_ false so a later service() call can retry.
        ESP_LOGW(kTag, "SNTP init failed: %s", esp_err_to_name(err));
        return;
    }
    sntp_started_ = true;
    ESP_LOGI(kTag, "SNTP started (%s%s%s)", active_ntp_[0].c_str(),
             active_ntp_[1].empty() ? "" : ", ", active_ntp_[1].c_str());
}

void EspClock::shutdown()
{
    if (!sntp_started_) {
        return;
    }
    esp_netif_sntp_deinit();
    sntp_started_ = false;
    if (s_active_clock.load() == this) {
        s_active_clock.store(nullptr);
    }
    active_ntp_[0].clear();
    active_ntp_[1].clear();
    ESP_LOGI(kTag, "SNTP stopped");
}

void EspClock::sntpSyncCallback(struct timeval *tv)
{
    EspClock *clock = s_active_clock.load();
    if (clock != nullptr) {
        clock->handleSntpSync(tv);
    }
}

void EspClock::handleSntpSync(struct timeval *tv)
{
    if (tv == nullptr) {
        ESP_LOGW(kTag, "SNTP sync callback without time value; ignoring");
        return;
    }

    // SNTP reports UTC; the PCF8563 also stores UTC and display applies UTC+8.
    const time_t now = tv->tv_sec;
    struct tm utc = {};
    if (gmtime_r(&now, &utc) == nullptr) {
        ESP_LOGW(kTag, "SNTP sync time out of range; ignoring");
        return;
    }

    const int year = utc.tm_year + 1900;
    const int month = utc.tm_mon + 1;
    const int day = utc.tm_mday;
    const int hour = utc.tm_hour;
    const int minute = utc.tm_min;
    const int second = utc.tm_sec;
    // The driver writes year % 100 with the 2000 century, so accept only the
    // range the PCF8563 can actually hold and read back.
    if (year < 2000 || year > 2099) {
        ESP_LOGW(kTag,
                 "SNTP sync time %04d-%02d-%02d %02d:%02d:%02d UTC is outside "
                 "the RTC range 2000-2099; ignoring",
                 year, month, day, hour, minute, second);
        return;
    }

    RtcDateTime rtc;
    rtc.year = year;
    rtc.month = month;
    rtc.day = day;
    rtc.hour = hour;
    rtc.minute = minute;
    rtc.second = second;

    const esp_err_t rtc_err = sticky_rtc_set_time(rtc);
    if (rtc_err != ESP_OK) {
        ESP_LOGW(kTag, "SNTP synced but RTC write failed: %s",
                 esp_err_to_name(rtc_err));
        return;
    }

    // Time is now genuinely synchronized and stored in the RTC. Trust it in RAM
    // immediately, then persist the flag for the next boot.
    time_trusted_.store(true);
    sntp_synced_.store(true);
    ESP_LOGI(kTag, "SNTP synced: %04d-%02d-%02d %02d:%02d:%02d UTC -> RTC",
             year, month, day, hour, minute, second);

    // NVS is thread-safe and this callback runs only on rare sync events (boot
    // plus ~1 h), so persisting directly here is acceptable and ensures the
    // flag is durable before the device can sleep/power off.
    const esp_err_t flag_err = persistTrustedFlag(true);
    if (flag_err != ESP_OK) {
        ESP_LOGW(kTag, "time_trusted flag not persisted: %s",
                 esp_err_to_name(flag_err));
    }
}

std::unique_ptr<Clock> createClockService()
{
    return std::make_unique<EspClock>();
}
