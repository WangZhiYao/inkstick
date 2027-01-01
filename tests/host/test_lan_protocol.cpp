// Host tests for the pure LAN protocol layer: status/time JSON, strict config
// parsing + validation, constant-time token authorization/cache rotation, and
// mDNS TXT construction.

#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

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

bool parse(const std::string &body, TimeConfig &config, std::string &error)
{
    return parseLanTimeConfigJson(body, config, error);
}

void testConstantsAndIdentity()
{
    CHECK_EQ(std::string(kLanServiceType), "_inkstick._tcp");
    CHECK_EQ(std::string(kLanMdnsService), "_inkstick");
    CHECK_EQ(std::string(kLanMdnsProto), "_tcp");
    CHECK_EQ(kLanHttpPort, 80);
    CHECK_EQ(std::string(kLanHostname), "inkstick");
    CHECK_EQ(std::string(kLanModel), "inkstick");
    CHECK_EQ(std::string(kLanProto), "1");
    CHECK_EQ(std::string(kLanAuthHeader), "X-InkPost-Token");
    CHECK_EQ(kLanMaxBodyBytes, 2048U);
    CHECK_EQ(std::string(kLanPathStatus), "/api/v1/status");
    CHECK_EQ(std::string(kLanPathTimeConfig), "/api/v1/config/time");
    CHECK_EQ(std::string(kLanErrorUnauthorized), "UNAUTHORIZED");
    CHECK_EQ(std::string(kLanErrorNotFound), "NOT_FOUND");
    CHECK_EQ(kLanTokenLength, 64U);

    const uint8_t mac[6] = {0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
    CHECK_EQ(formatLanDeviceId(mac), std::string("inkstick-aabbccddeeff"));
    const uint8_t mac2[6] = {0x00, 0x01, 0x02, 0x0a, 0x0b, 0x0c};
    CHECK_EQ(formatLanDeviceId(mac2), std::string("inkstick-0001020a0b0c"));
}

void testErrorAndStatusJson()
{
    CHECK_EQ(lanErrorJson("UNAUTHORIZED"), std::string("{\"ok\":false,\"error\":\"UNAUTHORIZED\"}"));
    CHECK_EQ(lanErrorJson("NOT_FOUND"), std::string("{\"ok\":false,\"error\":\"NOT_FOUND\"}"));
    CHECK_EQ(lanErrorJson("INVALID TIMEZONE"),
             std::string("{\"ok\":false,\"error\":\"INVALID TIMEZONE\"}"));
    CHECK_EQ(lanErrorJson("a\"b\\c\n"),
             std::string("{\"ok\":false,\"error\":\"a\\\"b\\\\c\\n\"}"));

    LanStatus status;
    status.identity = makeIdentity();
    status.observed.uptime_s = 123;
    status.observed.wifi_connected = true;
    status.observed.ssid = "HomeNet";
    status.observed.ip = "192.168.1.42";
    status.observed.rssi_ok = true;
    status.observed.rssi = -55;
    status.observed.battery_ok = true;
    status.observed.battery_percent_ok = true;
    status.observed.battery_percent = 84;
    status.observed.charging = false;
    status.observed.external_power = false;
    CHECK_EQ(lanStatusJson(status),
             std::string("{\"device_id\":\"inkstick-aabbccddeeff\",\"model\":\"inkstick\","
                         "\"fw\":\"1.2.3\",\"uptime_s\":123,\"wifi\":{\"connected\":true,"
                         "\"ssid\":\"HomeNet\",\"ip\":\"192.168.1.42\",\"rssi\":-55},"
                         "\"battery\":{\"ok\":true,\"percent\":84,\"charging\":false,"
                         "\"external_power\":false}}"));

    // Missing / unreadable data is never faked: booleans are false, numbers
    // and unknown strings are null.
    LanStatus empty;
    empty.identity = makeIdentity();
    empty.observed.rssi_ok = true;  // ignored without a connected link
    empty.observed.rssi = -40;
    empty.observed.ip = "10.0.0.9";  // ignored without connected=true
    empty.observed.battery_percent = 50;  // ignored without battery_ok
    empty.observed.battery_percent_ok = true;
    CHECK_EQ(lanStatusJson(empty),
             std::string("{\"device_id\":\"inkstick-aabbccddeeff\",\"model\":\"inkstick\","
                         "\"fw\":\"1.2.3\",\"uptime_s\":0,\"wifi\":{\"connected\":false,"
                         "\"ssid\":null,\"ip\":null,\"rssi\":null},"
                         "\"battery\":{\"ok\":false,\"percent\":null,\"charging\":false,"
                         "\"external_power\":false}}"));

    // Battery ok but percent unavailable -> percent null.
    LanStatus no_percent;
    no_percent.identity = makeIdentity();
    no_percent.observed.battery_ok = true;
    no_percent.observed.battery_percent_ok = false;
    no_percent.observed.charging = true;
    no_percent.observed.external_power = true;
    const std::string json = lanStatusJson(no_percent);
    CHECK(json.find("\"ok\":true,\"percent\":null,\"charging\":true,\"external_power\":true") !=
          std::string::npos);

    // Offline stored SSID is real data (connected=false, ip/rssi null); ssid
    // and fw strings are JSON-escaped.
    LanStatus escaped;
    escaped.identity = makeIdentity();
    escaped.identity.fw = "v\"1\\2";
    escaped.observed.ssid = "Home\"Net\\\n";
    const std::string escaped_json = lanStatusJson(escaped);
    CHECK(escaped_json.find("\"fw\":\"v\\\"1\\\\2\"") != std::string::npos);
    CHECK(escaped_json.find("\"ssid\":\"Home\\\"Net\\\\\\n\"") != std::string::npos);
    CHECK(escaped_json.find("\"connected\":false") != std::string::npos);
    CHECK(escaped_json.find("\"ip\":null") != std::string::npos);

    // Empty model falls back to the wire model constant.
    LanStatus fallback;
    fallback.identity.device_id = "inkstick-000000000000";
    CHECK(lanStatusJson(fallback).find("\"model\":\"inkstick\"") != std::string::npos);
}

void testTimeConfigJson()
{
    TimeConfig config;
    CHECK_EQ(lanTimeConfigJson(config),
             std::string("{\"utc_offset_minutes\":480,\"ntp_server1\":\"pool.ntp.org\","
                         "\"ntp_server2\":\"ntp.aliyun.com\",\"refresh_minutes\":5}"));
    config.utc_offset_minutes = -300;
    config.ntp_server1 = "time.example.com";
    config.ntp_server2.clear();
    config.refresh_minutes = 15;
    CHECK_EQ(lanTimeConfigJson(config),
             std::string("{\"utc_offset_minutes\":-300,\"ntp_server1\":"
                         "\"time.example.com\",\"ntp_server2\":\"\",\"refresh_minutes\":15}"));
}

void testParseTimeConfigValid()
{
    TimeConfig config;
    std::string error;
    const std::string body =
        "{\"utc_offset_minutes\":330,\"ntp_server1\":\"pool.ntp.org\","
        "\"ntp_server2\":\"ntp.aliyun.com\",\"refresh_minutes\":15}";
    CHECK(parse(body, config, error));
    CHECK_EQ(config.utc_offset_minutes, 330);
    CHECK_EQ(config.ntp_server1, std::string("pool.ntp.org"));
    CHECK_EQ(config.ntp_server2, std::string("ntp.aliyun.com"));
    CHECK_EQ(config.refresh_minutes, 15);
    CHECK(error.empty());

    // Empty secondary server is legal; whitespace/field order are free.
    CHECK(parse(" { \"refresh_minutes\" : 60, \"ntp_server2\" : \"\",\n"
                "\"ntp_server1\":\"a-b_c.example\", \"utc_offset_minutes\":-720 } ",
                config, error));
    CHECK_EQ(config.utc_offset_minutes, -720);
    CHECK_EQ(config.ntp_server1, std::string("a-b_c.example"));
    CHECK_EQ(config.ntp_server2, std::string());
    CHECK_EQ(config.refresh_minutes, 60);

    CHECK(parse("{\"utc_offset_minutes\":840,\"ntp_server1\":\"x\","
                "\"ntp_server2\":\"y\",\"refresh_minutes\":1}",
                config, error));
    CHECK_EQ(config.utc_offset_minutes, 840);
    CHECK_EQ(config.refresh_minutes, 1);

    // Unknown fields (including nested JSON) are validated and skipped.
    CHECK(parse("{\"version\":2,\"meta\":{\"nested\":[true,null,-1.5e2,\"x\"]},"
                "\"utc_offset_minutes\":480,\"ntp_server1\":\"pool.ntp.org\","
                "\"ntp_server2\":\"\",\"refresh_minutes\":5}",
                config, error));
    CHECK_EQ(config.ntp_server1, std::string("pool.ntp.org"));

    // JSON string escapes are decoded before validation.
    CHECK(parse("{\"utc_offset_minutes\":480,\"ntp_server1\":\"pool\\u002entp.org\","
                "\"ntp_server2\":\"\",\"refresh_minutes\":5}",
                config, error));
    CHECK_EQ(config.ntp_server1, std::string("pool.ntp.org"));

    // Exactly the body limit is accepted (padded with JSON whitespace).
    std::string padded = "{\"utc_offset_minutes\":480,\"ntp_server1\":\"p\","
                         "\"ntp_server2\":\"\",\"refresh_minutes\":5}";
    padded.append(kLanMaxBodyBytes - padded.size(), ' ');
    CHECK_EQ(padded.size(), kLanMaxBodyBytes);
    CHECK(parse(padded, config, error));
    padded.push_back(' ');
    CHECK(!parse(padded, config, error));
    CHECK_EQ(error, std::string(kLanErrorInvalidRequest));
}

void testParseTimeConfigInvalidRequest()
{
    TimeConfig config;
    std::string error;
    const char *bad_json[] = {
        "",
        "{",
        "[]",
        "null",
        "{\"utc_offset_minutes\":480}",
        "{\"utc_offset_minutes\":480,\"ntp_server1\":\"p\",\"refresh_minutes\":5}",
        "{\"utc_offset_minutes\":480,\"ntp_server1\":\"p\",\"ntp_server2\":\"\","
        "\"refresh_minutes\":5,\"utc_offset_minutes\":480}",
        "{\"utc_offset_minutes\":\"480\",\"ntp_server1\":\"p\",\"ntp_server2\":\"\","
        "\"refresh_minutes\":5}",
        "{\"utc_offset_minutes\":480.0,\"ntp_server1\":\"p\",\"ntp_server2\":\"\","
        "\"refresh_minutes\":5}",
        "{\"utc_offset_minutes\":480,\"ntp_server1\":5,\"ntp_server2\":\"\","
        "\"refresh_minutes\":5}",
        "{\"utc_offset_minutes\":480,\"ntp_server1\":\"p\",\"ntp_server2\":null,"
        "\"refresh_minutes\":5}",
        "{\"utc_offset_minutes\":480,\"ntp_server1\":\"p\",\"ntp_server2\":\"\","
        "\"refresh_minutes\":true}",
        "{\"utc_offset_minutes\":0480,\"ntp_server1\":\"p\",\"ntp_server2\":\"\","
        "\"refresh_minutes\":5}",
        "{\"utc_offset_minutes\":+480,\"ntp_server1\":\"p\",\"ntp_server2\":\"\","
        "\"refresh_minutes\":5}",
        "{\"utc_offset_minutes\":999999999999999999999999,\"ntp_server1\":\"p\","
        "\"ntp_server2\":\"\",\"refresh_minutes\":5}",
        "{\"utc_offset_minutes\":480,\"ntp_server1\":\"p\",\"ntp_server2\":\"\","
        "\"refresh_minutes\":5} trailing",
        "{\"utc_offset_minutes\":480,\"ntp_server1\":\"p\",\"ntp_server2\":\"\","
        "\"refresh_minutes\":5,}",
        "{\"utc_offset_minutes\":480,\"ntp_server1\":\"raw\ncontrol\","
        "\"ntp_server2\":\"\",\"refresh_minutes\":5}",
        "{\"utc_offset_minutes\":480,\"ntp_server1\":\"bad\\uD800\","
        "\"ntp_server2\":\"\",\"refresh_minutes\":5}",
        "{\"utc_offset_minutes\":480,\"ntp_server1\":\"p\",\"ntp_server2\":\"\","
        "\"refresh_minutes\":5,\"extra\":[1,2}",
    };
    for (const char *body : bad_json) {
        error.clear();
        const bool ok = parse(body, config, error);
        if (ok || error != kLanErrorInvalidRequest) {
            std::fprintf(stderr, "expected INVALID REQUEST for: %s (got %s / %s)\n", body,
                         ok ? "true" : "false", error.c_str());
            ++g_failures;
        }
    }
}

void testParseTimeConfigValidationErrors()
{
    TimeConfig config;
    std::string error;

    // Offset: 15-minute grid inside [-720, 840]; out-of-int maps to timezone.
    const char *bad_offsets[] = {
        "{\"utc_offset_minutes\":7,\"ntp_server1\":\"p\",\"ntp_server2\":\"\",\"refresh_minutes\":5}",
        "{\"utc_offset_minutes\":-735,\"ntp_server1\":\"p\",\"ntp_server2\":\"\",\"refresh_minutes\":5}",
        "{\"utc_offset_minutes\":855,\"ntp_server1\":\"p\",\"ntp_server2\":\"\",\"refresh_minutes\":5}",
        "{\"utc_offset_minutes\":2147483648,\"ntp_server1\":\"p\",\"ntp_server2\":\"\",\"refresh_minutes\":5}",
        "{\"utc_offset_minutes\":-999999999999,\"ntp_server1\":\"p\",\"ntp_server2\":\"\",\"refresh_minutes\":5}",
    };
    for (const char *body : bad_offsets) {
        CHECK(!parse(body, config, error));
        CHECK_EQ(error, std::string(kTimeErrorOffset));
    }

    // NTP: server1 required 1..63 valid host bytes; server2 optional.
    const char *bad_ntp[] = {
        "{\"utc_offset_minutes\":480,\"ntp_server1\":\"\",\"ntp_server2\":\"\",\"refresh_minutes\":5}",
        "{\"utc_offset_minutes\":480,\"ntp_server1\":\"-bad\",\"ntp_server2\":\"\",\"refresh_minutes\":5}",
        "{\"utc_offset_minutes\":480,\"ntp_server1\":\"bad host\",\"ntp_server2\":\"\",\"refresh_minutes\":5}",
        "{\"utc_offset_minutes\":480,\"ntp_server1\":\"p\",\"ntp_server2\":\"bad/server\",\"refresh_minutes\":5}",
    };
    for (size_t i = 0; i < 4; ++i) {
        CHECK(!parse(bad_ntp[i], config, error));
        CHECK_EQ(error, std::string(kTimeErrorNtp));
    }
    std::string too_long = "{\"utc_offset_minutes\":480,\"ntp_server1\":\"";
    too_long.append(64, 'a');
    too_long += "\",\"ntp_server2\":\"\",\"refresh_minutes\":5}";
    CHECK(!parse(too_long, config, error));
    CHECK_EQ(error, std::string(kTimeErrorNtp));

    // Refresh: only 1/5/15/30/60; out-of-int maps to refresh.
    const char *bad_refresh[] = {
        "{\"utc_offset_minutes\":480,\"ntp_server1\":\"p\",\"ntp_server2\":\"\",\"refresh_minutes\":2}",
        "{\"utc_offset_minutes\":480,\"ntp_server1\":\"p\",\"ntp_server2\":\"\",\"refresh_minutes\":0}",
        "{\"utc_offset_minutes\":480,\"ntp_server1\":\"p\",\"ntp_server2\":\"\",\"refresh_minutes\":-1}",
        "{\"utc_offset_minutes\":480,\"ntp_server1\":\"p\",\"ntp_server2\":\"\",\"refresh_minutes\":2147483648}",
    };
    for (const char *body : bad_refresh) {
        CHECK(!parse(body, config, error));
        CHECK_EQ(error, std::string(kTimeErrorRefresh));
    }

    // First invalid field in validate() order wins.
    CHECK(!parse("{\"utc_offset_minutes\":7,\"ntp_server1\":\"\","
                 "\"ntp_server2\":\"\",\"refresh_minutes\":2}",
                 config, error));
    CHECK_EQ(error, std::string(kTimeErrorOffset));
    CHECK(!parse("{\"utc_offset_minutes\":480,\"ntp_server1\":\"\","
                 "\"ntp_server2\":\"\",\"refresh_minutes\":2}",
                 config, error));
    CHECK_EQ(error, std::string(kTimeErrorNtp));
}

void testTokenFormatAndConstantTimeCompare()
{
    const std::string good(64, 'a');
    CHECK(isValidLanToken(good));
    CHECK(isValidLanToken(std::string(64, '0')));
    CHECK(isValidLanToken(std::string(64, 'f')));
    CHECK(!isValidLanToken(std::string(63, 'a')));
    CHECK(!isValidLanToken(std::string(65, 'a')));
    CHECK(!isValidLanToken(std::string(64, 'A')));
    CHECK(!isValidLanToken(std::string(64, 'g')));
    CHECK(!isValidLanToken(""));
    std::string mixed = good;
    mixed[10] = '9';
    mixed[63] = '0';
    CHECK(isValidLanToken(mixed));

    CHECK(constantTimeEquals("", ""));
    CHECK(constantTimeEquals(good, good));
    CHECK(!constantTimeEquals(good, mixed));
    CHECK(!constantTimeEquals(good, std::string(63, 'a')));
    CHECK(!constantTimeEquals(std::string(63, 'a'), good));
    CHECK(!constantTimeEquals("abc", "abd"));
    CHECK(constantTimeEquals(std::string_view("a\0b", 3), std::string_view("a\0b", 3)));
    CHECK(!constantTimeEquals(std::string_view("a\0b", 3), std::string_view("a\0c", 3)));

    CHECK(authorizeLanRequest(good, good));
    CHECK(authorizeLanRequest(mixed, mixed));
    CHECK(!authorizeLanRequest(good, mixed));
    CHECK(!authorizeLanRequest("", good));
    CHECK(!authorizeLanRequest(good, ""));
    CHECK(!authorizeLanRequest(std::string(64, 'A'), std::string(64, 'A')));
    CHECK(!authorizeLanRequest(std::string(63, 'a'), good));
    CHECK(!authorizeLanRequest(good, "not-a-token"));
}

void testTokenCacheAndRotation()
{
    LanTokenCache cache;
    CHECK(!cache.hasToken());
    const std::string old_token = std::string(64, '1');
    const std::string new_token = std::string(64, '2');
    CHECK(!cache.authorize(old_token));

    cache.refresh(old_token);
    CHECK(cache.hasToken());
    CHECK(cache.authorize(old_token));
    CHECK(!cache.authorize(new_token));
    CHECK(!cache.authorize(""));

    // Re-pairing writes a new NVS token; the main-task refresh swaps it without
    // a restart: old token immediately fails, new token succeeds.
    cache.refresh(new_token);
    CHECK(cache.hasToken());
    CHECK(!cache.authorize(old_token));
    CHECK(cache.authorize(new_token));

    // Missing/malformed token fails closed.
    cache.refresh("");
    CHECK(!cache.hasToken());
    CHECK(!cache.authorize(new_token));
    CHECK(!cache.authorize(""));
    cache.refresh(old_token);
    cache.refresh(std::string(64, 'Z'));
    CHECK(!cache.hasToken());
    CHECK(!cache.authorize(old_token));
    cache.refresh(new_token);
    cache.clear();
    CHECK(!cache.hasToken());
    CHECK(!cache.authorize(new_token));
}

void testMdnsTxt()
{
    LanIdentity identity = makeIdentity();
    const std::vector<LanTxtItem> items = buildLanTxt(identity);
    CHECK_EQ(items.size(), 4U);
    CHECK_EQ(items[0].key, std::string("device_id"));
    CHECK_EQ(items[0].value, std::string("inkstick-aabbccddeeff"));
    CHECK_EQ(items[1].key, std::string("model"));
    CHECK_EQ(items[1].value, std::string("inkstick"));
    CHECK_EQ(items[2].key, std::string("fw"));
    CHECK_EQ(items[2].value, std::string("1.2.3"));
    CHECK_EQ(items[3].key, std::string("proto"));
    CHECK_EQ(items[3].value, std::string("1"));

    LanIdentity empty_model;
    empty_model.device_id = "inkstick-000102030405";
    empty_model.fw = "0.1.0";
    const std::vector<LanTxtItem> fallback = buildLanTxt(empty_model);
    CHECK_EQ(fallback.size(), 4U);
    CHECK_EQ(fallback[1].value, std::string("inkstick"));
    CHECK_EQ(fallback[2].value, std::string("0.1.0"));
}

}  // namespace

int main()
{
    testConstantsAndIdentity();
    testErrorAndStatusJson();
    testTimeConfigJson();
    testParseTimeConfigValid();
    testParseTimeConfigInvalidRequest();
    testParseTimeConfigValidationErrors();
    testTokenFormatAndConstantTimeCompare();
    testTokenCacheAndRotation();
    testMdnsTxt();

    if (g_failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("test_lan_protocol: all checks passed\n");
    return 0;
}
