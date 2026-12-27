// Host tests for the pure TimeConfig validation/formatting/form parser.

#include <cstdio>
#include <string>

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

#define CHECK_STR(actual, expected)                                                 \
    do {                                                                            \
        const std::string a_ = (actual);                                            \
        const std::string e_ = (expected);                                          \
        if (a_ != e_) {                                                             \
            std::fprintf(stderr, "FAIL %s:%d: %s == %s (got '%s', want '%s')\n",    \
                         __FILE__, __LINE__, #actual, #expected, a_.c_str(),        \
                         e_.c_str());                                               \
            ++g_failures;                                                           \
        }                                                                           \
    } while (0)

void testValidation()
{
    TimeConfig defaults;
    std::string error = "x";
    CHECK(time_settings::validate(defaults, error));
    CHECK(error.empty());
    CHECK(defaults.utc_offset_minutes == 480);
    CHECK(defaults.refresh_minutes == 5);
    CHECK_STR(defaults.ntp_server1, "pool.ntp.org");
    CHECK_STR(defaults.ntp_server2, "ntp.aliyun.com");

    CHECK(time_settings::validOffset(-720));
    CHECK(time_settings::validOffset(-705));
    CHECK(time_settings::validOffset(-300));
    CHECK(time_settings::validOffset(0));
    CHECK(time_settings::validOffset(330));
    CHECK(time_settings::validOffset(480));
    CHECK(time_settings::validOffset(840));
    CHECK(!time_settings::validOffset(-735));
    CHECK(!time_settings::validOffset(481));
    CHECK(!time_settings::validOffset(855));

    CHECK(time_settings::validRefresh(1));
    CHECK(time_settings::validRefresh(5));
    CHECK(time_settings::validRefresh(15));
    CHECK(time_settings::validRefresh(30));
    CHECK(time_settings::validRefresh(60));
    CHECK(!time_settings::validRefresh(0));
    CHECK(!time_settings::validRefresh(2));
    CHECK(!time_settings::validRefresh(10));
    CHECK(!time_settings::validRefresh(-5));
    CHECK(!time_settings::validRefresh(61));

    CHECK(time_settings::validServer("pool.ntp.org", false));
    CHECK(time_settings::validServer("192.168.1.1", false));
    CHECK(time_settings::validServer("ntp-1.example_com", false));
    CHECK(time_settings::validServer("", true));
    CHECK(!time_settings::validServer("", false));
    CHECK(!time_settings::validServer("http://pool.ntp.org", false));
    CHECK(!time_settings::validServer("pool ntp org", false));
    CHECK(!time_settings::validServer(".leading.dot", false));
    CHECK(!time_settings::validServer("host:123", false));
    CHECK(!time_settings::validServer(std::string(64, 'a'), false));
    CHECK(time_settings::validServer(std::string(63, 'a'), false));

    TimeConfig bad;
    bad.utc_offset_minutes = 7;
    CHECK(!time_settings::validate(bad, error));
    CHECK_STR(error, kTimeErrorOffset);
    bad = TimeConfig{};
    bad.ntp_server1.clear();
    CHECK(!time_settings::validate(bad, error));
    CHECK_STR(error, kTimeErrorNtp);
    bad = TimeConfig{};
    bad.ntp_server2 = "bad server";
    CHECK(!time_settings::validate(bad, error));
    CHECK_STR(error, kTimeErrorNtp);
    bad = TimeConfig{};
    bad.refresh_minutes = 7;
    CHECK(!time_settings::validate(bad, error));
    CHECK_STR(error, kTimeErrorRefresh);
    bad = TimeConfig{};
    bad.ntp_server2.clear();
    CHECK(time_settings::validate(bad, error));  // optional secondary empty
}

void testFormatting()
{
    CHECK_STR(time_settings::formatOffset(480), "UTC+08:00");
    CHECK_STR(time_settings::formatOffset(330), "UTC+05:30");
    CHECK_STR(time_settings::formatOffset(-300), "UTC-05:00");
    CHECK_STR(time_settings::formatOffset(0), "UTC+00:00");
    CHECK_STR(time_settings::formatOffset(840), "UTC+14:00");
    CHECK_STR(time_settings::formatOffset(-720), "UTC-12:00");
    CHECK_STR(time_settings::formatRefresh(5), "5 MIN");
    CHECK_STR(time_settings::trim("  abc \t"), "abc");
    CHECK_STR(time_settings::trim(""), "");
}

portal_form::Fields makeFields(const std::string &offset, const std::string &ntp1,
                               const std::string &ntp2, const std::string &refresh)
{
    portal_form::Fields fields;
    fields.emplace_back("offset", offset);
    fields.emplace_back("ntp1", ntp1);
    fields.emplace_back("ntp2", ntp2);
    fields.emplace_back("refresh", refresh);
    return fields;
}

void testParseForm()
{
    TimeConfig out;
    std::string error;
    CHECK(time_settings::parseForm(
        makeFields(" 330 ", " time.example.com ", " backup.example.com ", " 15 "), out, error));
    CHECK(out.utc_offset_minutes == 330);
    CHECK_STR(out.ntp_server1, "time.example.com");
    CHECK_STR(out.ntp_server2, "backup.example.com");
    CHECK(out.refresh_minutes == 15);

    CHECK(time_settings::parseForm(makeFields("+480", "pool.ntp.org", "", "5"), out, error));
    CHECK(out.utc_offset_minutes == 480);
    CHECK_STR(out.ntp_server2, "");
    CHECK(time_settings::parseForm(makeFields("-300", "pool.ntp.org", "", "60"), out, error));
    CHECK(out.utc_offset_minutes == -300);

    // Missing optional ntp2 becomes empty.
    portal_form::Fields no_ntp2;
    no_ntp2.emplace_back("offset", "0");
    no_ntp2.emplace_back("ntp1", "pool.ntp.org");
    no_ntp2.emplace_back("refresh", "1");
    CHECK(time_settings::parseForm(no_ntp2, out, error));
    CHECK_STR(out.ntp_server2, "");

    CHECK(!time_settings::parseForm(makeFields("481", "pool.ntp.org", "", "5"), out, error));
    CHECK_STR(error, kTimeErrorOffset);
    CHECK(!time_settings::parseForm(makeFields("abc", "pool.ntp.org", "", "5"), out, error));
    CHECK_STR(error, kTimeErrorOffset);
    CHECK(!time_settings::parseForm(makeFields("", "pool.ntp.org", "", "5"), out, error));
    CHECK_STR(error, kTimeErrorOffset);
    CHECK(!time_settings::parseForm(makeFields("480", "", "", "5"), out, error));
    CHECK_STR(error, kTimeErrorNtp);
    CHECK(!time_settings::parseForm(makeFields("480", "bad server", "", "5"), out, error));
    CHECK_STR(error, kTimeErrorNtp);
    CHECK(!time_settings::parseForm(makeFields("480", "pool.ntp.org", "bad:2", "5"), out,
                                    error));
    CHECK_STR(error, kTimeErrorNtp);
    CHECK(!time_settings::parseForm(makeFields("480", "pool.ntp.org", "", "2"), out, error));
    CHECK_STR(error, kTimeErrorRefresh);
    CHECK(!time_settings::parseForm(makeFields("480", "pool.ntp.org", "", ""), out, error));
    CHECK_STR(error, kTimeErrorRefresh);

    portal_form::Fields missing;
    missing.emplace_back("offset", "480");
    missing.emplace_back("refresh", "5");
    CHECK(!time_settings::parseForm(missing, out, error));
    CHECK_STR(error, kTimeErrorNtp);

    // Overflowing integer is rejected, not truncated.
    CHECK(!time_settings::parseForm(makeFields("99999999999999999999", "pool.ntp.org", "",
                                               "5"),
                                    out, error));
    CHECK_STR(error, kTimeErrorOffset);
}

}  // namespace

int main()
{
    testValidation();
    testFormatting();
    testParseForm();
    if (g_failures != 0) {
        std::fprintf(stderr, "test_time_settings: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("test_time_settings: all checks passed\n");
    return 0;
}
