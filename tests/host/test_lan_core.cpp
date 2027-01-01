// Host tests for LanCore: HTTP route/auth/JSON dispatch, thread-safe snapshots,
// pending time-config handoff (200 only after main-task save), failure/timeout/
// shutdown paths and token rotation.

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <utility>

#include "lan_core.h"
#include "lan_protocol.h"
#include "lan_types.h"
#include "time_settings.h"

namespace {

int g_failures = 0;

#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) {                                                            \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                                         \
        }                                                                         \
    } while (0)

#define CHECK_EQ(actual, expected)                                                \
    do {                                                                          \
        const auto a_ = (actual);                                                 \
        const auto e_ = (expected);                                               \
        if (!(a_ == e_)) {                                                        \
            std::fprintf(stderr, "FAIL %s:%d: %s == %s\n", __FILE__, __LINE__,   \
                         #actual, #expected);                                     \
            ++g_failures;                                                         \
        }                                                                         \
    } while (0)

LanIdentity makeIdentity()
{
    LanIdentity identity;
    identity.device_id = "inkstick-aabbccddeeff";
    identity.model = "inkstick";
    identity.fw = "1.2.3";
    return identity;
}

std::string tokenChar(char c)
{
    return std::string(kLanTokenLength, c);
}

LanHttpRequest makeRequest(const std::string &method, const std::string &path,
                           const std::string &token, bool with_header = true,
                           const std::string &body = std::string())
{
    LanHttpRequest request;
    request.method = method;
    request.path = path;
    request.has_token_header = with_header;
    request.token = token;
    request.body = body;
    return request;
}

std::string validPutBody()
{
    return "{\"utc_offset_minutes\":330,\"ntp_server1\":\"time.example.com\","
           "\"ntp_server2\":\"\",\"refresh_minutes\":15}";
}

TimeConfig validPutConfig()
{
    TimeConfig config;
    config.utc_offset_minutes = 330;
    config.ntp_server1 = "time.example.com";
    config.ntp_server2.clear();
    config.refresh_minutes = 15;
    return config;
}

LanObservation connectedObservation()
{
    LanObservation observation;
    observation.uptime_s = 456;
    observation.wifi_connected = true;
    observation.ssid = "HomeNet";
    observation.ip = "192.168.1.42";
    observation.rssi_ok = true;
    observation.rssi = -55;
    observation.battery_ok = true;
    observation.battery_percent_ok = true;
    observation.battery_percent = 84;
    observation.charging = false;
    observation.external_power = false;
    return observation;
}

// Polls in a bounded loop until the waiting PUT has been handed to the main
// task (the handler thread sets it under the core mutex).
bool waitForPending(LanCore &core, const LanObservation &observation,
                    const TimeConfig &config, TimeConfig &pending)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
        bool has = false;
        core.poll(observation, config, has, pending);
        if (has) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

void testRoutingAuthAndSnapshots()
{
    const std::string token = tokenChar('a');
    const std::string other_token = tokenChar('b');
    LanCore core(makeIdentity());
    const LanObservation observation = connectedObservation();
    const TimeConfig config;

    // Route match happens before auth: unmatched path/method is always 404
    // JSON, including without a token.
    for (const auto &entry :
         std::initializer_list<std::pair<const char *, const char *>>{
             {"GET", "/api/v1/unknown"},
             {"GET", "/api/v1/status/"},
             {"GET", "/api/v1/config/time/extra"},
             {"POST", kLanPathStatus},
             {"PUT", kLanPathStatus},
             {"DELETE", kLanPathTimeConfig},
             {"GET", "/"},
         }) {
        const LanHttpResponse response =
            core.handle(makeRequest(entry.first, entry.second, "", false));
        CHECK_EQ(response.status, 404);
        CHECK_EQ(response.body, std::string("{\"ok\":false,\"error\":\"NOT_FOUND\"}"));
        CHECK_EQ(response.reason, std::string("not_found"));
    }

    // Matched routes require the token header (missing/empty/wrong -> 401).
    LanHttpResponse response =
        core.handle(makeRequest(kLanMethodGet, kLanPathStatus, "", false));
    CHECK_EQ(response.status, 401);
    CHECK_EQ(response.body, std::string("{\"ok\":false,\"error\":\"UNAUTHORIZED\"}"));
    response = core.handle(makeRequest(kLanMethodGet, kLanPathStatus, "", true));
    CHECK_EQ(response.status, 401);
    response = core.handle(makeRequest(kLanMethodGet, kLanPathTimeConfig, token, false));
    CHECK_EQ(response.status, 401);
    response = core.handle(makeRequest(kLanMethodGet, kLanPathStatus, token));  // no stored token yet
    CHECK_EQ(response.status, 401);
    response = core.handle(makeRequest(kLanMethodPut, kLanPathTimeConfig, token, true,
                                      validPutBody()));
    CHECK_EQ(response.status, 401);  // auth precedes body parsing

    // Main task publishes token + snapshot.
    core.refreshToken(token);
    response = core.handle(makeRequest(kLanMethodGet, kLanPathStatus, other_token));
    CHECK_EQ(response.status, 401);
    response = core.handle(makeRequest(kLanMethodGet, kLanPathStatus, std::string(63, 'a')));
    CHECK_EQ(response.status, 401);
    response = core.handle(makeRequest(kLanMethodGet, kLanPathTimeConfig, token));
    CHECK_EQ(response.status, 200);
    CHECK_EQ(response.body, lanTimeConfigJson(config));
    CHECK_EQ(response.reason, std::string("ok"));

    bool has_pending = false;
    TimeConfig pending;
    core.poll(observation, config, has_pending, pending);
    CHECK(!has_pending);
    response = core.handle(makeRequest(kLanMethodGet, kLanPathStatus, token));
    CHECK_EQ(response.status, 200);
    LanStatus expected;
    expected.identity = makeIdentity();
    expected.observed = observation;
    CHECK_EQ(response.body, lanStatusJson(expected));

    TimeConfig new_config = validPutConfig();
    core.poll(observation, new_config, has_pending, pending);
    response = core.handle(makeRequest(kLanMethodGet, kLanPathTimeConfig, token));
    CHECK_EQ(response.body, lanTimeConfigJson(new_config));

    // Re-pairing swaps the cached token: old -> 401, new -> 200, no restart.
    const std::string rotated = tokenChar('c');
    core.refreshToken(rotated);
    response = core.handle(makeRequest(kLanMethodGet, kLanPathStatus, token));
    CHECK_EQ(response.status, 401);
    response = core.handle(makeRequest(kLanMethodGet, kLanPathStatus, rotated));
    CHECK_EQ(response.status, 200);
    response = core.handle(makeRequest(kLanMethodGet, kLanPathTimeConfig, rotated));
    CHECK_EQ(response.status, 200);
    CHECK_EQ(response.body, lanTimeConfigJson(new_config));

    // Malformed stored token fails closed.
    core.refreshToken("not-a-token");
    response = core.handle(makeRequest(kLanMethodGet, kLanPathStatus, rotated));
    CHECK_EQ(response.status, 401);
    response = core.handle(makeRequest(kLanMethodGet, kLanPathStatus, "not-a-token"));
    CHECK_EQ(response.status, 401);
}

void testPutValidationImmediate()
{
    const std::string token = tokenChar('a');
    LanCore core(makeIdentity());
    core.refreshToken(token);
    const LanObservation observation;
    const TimeConfig initial;
    bool has_pending = false;
    TimeConfig pending;
    core.poll(observation, initial, has_pending, pending);

    struct Case {
        std::string body;
        const char *error;
    };
    const Case cases[] = {
        {"", kLanErrorInvalidRequest},
        {"{", kLanErrorInvalidRequest},
        {"{}", kLanErrorInvalidRequest},
        {"{\"utc_offset_minutes\":480,\"ntp_server1\":\"p\",\"refresh_minutes\":5}",
         kLanErrorInvalidRequest},
        {"{\"utc_offset_minutes\":7,\"ntp_server1\":\"p\",\"ntp_server2\":\"\","
         "\"refresh_minutes\":5}",
         kTimeErrorOffset},
        {"{\"utc_offset_minutes\":480,\"ntp_server1\":\"bad host\",\"ntp_server2\":\"\","
         "\"refresh_minutes\":5}",
         kTimeErrorNtp},
        {"{\"utc_offset_minutes\":480,\"ntp_server1\":\"p\",\"ntp_server2\":\"\","
         "\"refresh_minutes\":2}",
         kTimeErrorRefresh},
        {std::string(kLanMaxBodyBytes + 1, ' '), kLanErrorInvalidRequest},
    };
    for (const Case &test_case : cases) {
        const LanHttpResponse response = core.handle(
            makeRequest(kLanMethodPut, kLanPathTimeConfig, token, true, test_case.body));
        CHECK_EQ(response.status, 400);
        CHECK_EQ(response.body, lanErrorJson(test_case.error));
        CHECK_EQ(response.reason, std::string(test_case.error));
        // Rejected requests never enqueue a main-task save.
        core.poll(observation, initial, has_pending, pending);
        CHECK(!has_pending);
        const LanHttpResponse get = core.handle(
            makeRequest(kLanMethodGet, kLanPathTimeConfig, token));
        CHECK_EQ(get.status, 200);
        CHECK_EQ(get.body, lanTimeConfigJson(initial));
    }
}

void testPutSuccessWaitsForMainTask()
{
    const std::string token = tokenChar('a');
    LanCore core(makeIdentity());
    core.refreshToken(token);
    const LanObservation observation = connectedObservation();
    const TimeConfig initial;
    bool has_pending = false;
    TimeConfig pending;
    core.poll(observation, initial, has_pending, pending);

    const TimeConfig new_config = validPutConfig();
    LanHttpResponse response;
    std::atomic<bool> done{false};
    std::thread worker([&] {
        response = core.handle(
            makeRequest(kLanMethodPut, kLanPathTimeConfig, token, true, validPutBody()),
            3000);
        done.store(true);
    });

    CHECK(waitForPending(core, observation, initial, pending));
    CHECK(pending == new_config);
    // The handler is still blocked: no 200 before the main task applies it, and
    // the GET snapshot still shows the old config.
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(!done.load());
    LanHttpResponse get = core.handle(
        makeRequest(kLanMethodGet, kLanPathTimeConfig, token));
    CHECK_EQ(get.body, lanTimeConfigJson(initial));

    core.completeTimeConfig(true, "", pending);
    worker.join();
    CHECK(done.load());
    CHECK_EQ(response.status, 200);
    CHECK_EQ(response.body, lanTimeConfigJson(new_config));
    CHECK_EQ(response.reason, std::string("ok"));
    get = core.handle(makeRequest(kLanMethodGet, kLanPathTimeConfig, token));
    CHECK_EQ(get.status, 200);
    CHECK_EQ(get.body, lanTimeConfigJson(new_config));
}

void testPutMainTaskFailure()
{
    const std::string token = tokenChar('a');
    LanCore core(makeIdentity());
    core.refreshToken(token);
    const LanObservation observation;
    const TimeConfig initial;
    bool has_pending = false;
    TimeConfig pending;
    core.poll(observation, initial, has_pending, pending);

    // NVS/save failure -> 500 SETTINGS NOT SAVED, snapshot unchanged.
    {
        LanHttpResponse response;
        std::thread worker([&] {
            response = core.handle(
                makeRequest(kLanMethodPut, kLanPathTimeConfig, token, true, validPutBody()),
                3000);
        });
        TimeConfig pending_config;
        CHECK(waitForPending(core, observation, initial, pending_config));
        core.completeTimeConfig(false, kTimeErrorSave, TimeConfig{});
        worker.join();
        CHECK_EQ(response.status, 500);
        CHECK_EQ(response.body,
                 std::string("{\"ok\":false,\"error\":\"SETTINGS NOT SAVED\"}"));
        CHECK_EQ(response.reason, std::string("settings_not_saved"));
        const LanHttpResponse get =
            core.handle(makeRequest(kLanMethodGet, kLanPathTimeConfig, token));
        CHECK_EQ(get.body, lanTimeConfigJson(initial));
    }

    // Validation error returned by the main task (Clock::setConfig) is mapped
    // to the matching 400 field error.
    {
        LanHttpResponse response;
        std::thread worker([&] {
            response = core.handle(
                makeRequest(kLanMethodPut, kLanPathTimeConfig, token, true, validPutBody()),
                3000);
        });
        TimeConfig pending_config;
        CHECK(waitForPending(core, observation, initial, pending_config));
        core.completeTimeConfig(false, kTimeErrorNtp, TimeConfig{});
        worker.join();
        CHECK_EQ(response.status, 400);
        CHECK_EQ(response.body, lanErrorJson(kTimeErrorNtp));
    }
}

void testPutTimeoutBusyAndShutdown()
{
    const std::string token = tokenChar('a');
    const LanObservation observation;
    const TimeConfig initial;

    // No main-task poll -> the handler times out with 500 and clears the slot.
    {
        LanCore core(makeIdentity());
        core.refreshToken(token);
        const LanHttpResponse response = core.handle(
            makeRequest(kLanMethodPut, kLanPathTimeConfig, token, true, validPutBody()), 40);
        CHECK_EQ(response.status, 500);
        CHECK_EQ(response.body,
                 std::string("{\"ok\":false,\"error\":\"SETTINGS NOT SAVED\"}"));
        CHECK_EQ(response.reason, std::string("timeout"));
        bool has_pending = false;
        TimeConfig pending;
        core.poll(observation, initial, has_pending, pending);
        CHECK(!has_pending);
    }

    // A second PUT waits for the single slot and fails closed if it is held.
    {
        LanCore core(makeIdentity());
        core.refreshToken(token);
        LanHttpResponse first;
        std::thread first_worker([&] {
            first = core.handle(
                makeRequest(kLanMethodPut, kLanPathTimeConfig, token, true, validPutBody()),
                3000);
        });
        TimeConfig pending_config;
        CHECK(waitForPending(core, observation, initial, pending_config));
        LanHttpResponse second;
        std::thread second_worker([&] {
            second = core.handle(
                makeRequest(kLanMethodPut, kLanPathTimeConfig, token, true, validPutBody()),
                80);
        });
        second_worker.join();
        CHECK_EQ(second.status, 500);
        CHECK_EQ(second.reason, std::string("busy"));
        core.completeTimeConfig(true, "", pending_config);
        first_worker.join();
        CHECK_EQ(first.status, 200);
    }

    // Shutdown while a PUT is waiting wakes it with 500 (never a fake 200).
    {
        LanCore core(makeIdentity());
        core.refreshToken(token);
        LanHttpResponse response;
        std::thread worker([&] {
            response = core.handle(
                makeRequest(kLanMethodPut, kLanPathTimeConfig, token, true, validPutBody()),
                3000);
        });
        TimeConfig pending_config;
        CHECK(waitForPending(core, observation, initial, pending_config));
        core.shutdown();
        worker.join();
        CHECK_EQ(response.status, 500);
        CHECK_EQ(response.body,
                 std::string("{\"ok\":false,\"error\":\"SETTINGS NOT SAVED\"}"));
        CHECK_EQ(response.reason, std::string("shutdown"));
        CHECK(core.shuttingDown());
        bool has_pending = false;
        TimeConfig pending;
        core.poll(observation, initial, has_pending, pending);
        CHECK(!has_pending);
    }
}

}  // namespace

int main()
{
    testRoutingAuthAndSnapshots();
    testPutValidationImmediate();
    testPutSuccessWaitsForMainTask();
    testPutMainTaskFailure();
    testPutTimeoutBusyAndShutdown();

    if (g_failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("test_lan_core: all checks passed\n");
    return 0;
}
