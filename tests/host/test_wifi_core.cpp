// Host tests for the pure WiFi provisioning state machine (wifi_core.cpp).
//
// The fake adapter below executes the core's actions and feeds back the few
// asynchronous results (NVS save, connect-request failure, setup-service start
// failure) exactly like wifi_esp.cpp does. Clock and activity timestamps are
// fully controlled so timeouts/retries are deterministic.
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <ostream>
#include <sstream>
#include <string>
#include <vector>

#include "wifi_core.h"

std::ostream &operator<<(std::ostream &os, WifiPhase phase)
{
    return os << wifi_phase_name(phase);
}

std::ostream &operator<<(std::ostream &os, WifiNotice notice)
{
    return os << static_cast<int>(notice);
}

std::ostream &operator<<(std::ostream &os, WifiActionType type)
{
    return os << static_cast<int>(type);
}

namespace {

using AT = WifiActionType;
using WN = WifiNotice;

int g_checks = 0;
int g_failures = 0;

constexpr int64_t kSec = 1000000LL;
constexpr char kApSsid[] = "INKSTICK-ABC123";

std::string show(const std::string &value)
{
    return "\"" + value + "\"";
}

template <typename T> std::string show(const T &value)
{
    std::ostringstream os;
    os << value;
    return os.str();
}

void check(bool ok, const char *expr, const char *file, int line)
{
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAIL %s:%d: %s\n", file, line, expr);
    }
}

template <typename A, typename B>
void checkEq(const A &a, const B &b, const char *expr_a, const char *expr_b,
             const char *file, int line)
{
    ++g_checks;
    if (!(a == b)) {
        ++g_failures;
        std::printf("FAIL %s:%d: %s == %s\n  got:  %s\n  want: %s\n", file, line, expr_a,
                    expr_b, show(a).c_str(), show(b).c_str());
    }
}

void checkActions(const WifiResult &res, std::initializer_list<WifiActionType> expected,
                  const char *expr, const char *file, int line)
{
    ++g_checks;
    std::vector<WifiActionType> got;
    got.reserve(res.actions.size());
    for (const WifiAction &action : res.actions) got.push_back(action.type);
    const std::vector<WifiActionType> want(expected);
    if (got != want) {
        ++g_failures;
        std::ostringstream g;
        std::ostringstream w;
        for (size_t i = 0; i < got.size(); ++i) {
            if (i) g << ", ";
            g << static_cast<int>(got[i]);
        }
        for (size_t i = 0; i < want.size(); ++i) {
            if (i) w << ", ";
            w << static_cast<int>(want[i]);
        }
        std::printf("FAIL %s:%d: actions of %s\n  got:  [%s]\n  want: [%s]\n", file, line,
                    expr, g.str().c_str(), w.str().c_str());
    }
}

#define CHECK(expr) check((expr), #expr, __FILE__, __LINE__)
#define CHECK_EQ(a, b) checkEq((a), (b), #a, #b, __FILE__, __LINE__)
#define CHECK_ACTIONS(res, ...) \
    checkActions((res), {__VA_ARGS__}, #res, __FILE__, __LINE__)
#define CHECK_NO_ACTIONS(res) checkActions((res), {}, #res, __FILE__, __LINE__)

const WifiAction *actionOf(const WifiResult &res, WifiActionType type)
{
    for (const WifiAction &action : res.actions) {
        if (action.type == type) return &action;
    }
    return nullptr;
}

WifiCredentials creds(const std::string &ssid, const std::string &pass)
{
    WifiCredentials c;
    c.ssid = ssid;
    c.password = pass;
    return c;
}

void checkInfo(const WifiInfo &info, WifiPhase phase, const std::string &ssid,
               const std::string &ip, bool ap_active, const std::string &ap_ssid,
               const std::string &error, const char *file, int line)
{
    ++g_checks;
    const bool ok = info.phase == phase && info.ssid == ssid && info.ip == ip &&
                    info.ap_active == ap_active && info.ap_ssid == ap_ssid &&
                    info.error == error;
    if (!ok) {
        ++g_failures;
        std::printf("FAIL %s:%d: unexpected WifiInfo\n", file, line);
        std::printf("  got:  phase=%s ssid=%s ip=%s ap=%d ap_ssid=%s error=%s\n",
                    wifi_phase_name(info.phase), show(info.ssid).c_str(),
                    show(info.ip).c_str(), info.ap_active ? 1 : 0,
                    show(info.ap_ssid).c_str(), show(info.error).c_str());
        std::printf("  want: phase=%s ssid=%s ip=%s ap=%d ap_ssid=%s error=%s\n",
                    wifi_phase_name(phase), show(ssid).c_str(), show(ip).c_str(),
                    ap_active ? 1 : 0, show(ap_ssid).c_str(), show(error).c_str());
    }
}

#define CHECK_INFO(info, phase, ssid, ip, ap_active, ap_ssid, error) \
    checkInfo((info), (phase), (ssid), (ip), (ap_active), (ap_ssid), (error), __FILE__, \
              __LINE__)

WifiCore makeCore()
{
    WifiCore core;
    core.setApSsid(kApSsid);
    return core;
}

// Boot with stored credentials and exhaust the 3 attempts -> Offline.
void driveToOffline(WifiCore &core, int64_t &t, const WifiCredentials &c)
{
    WifiResult r = core.boot(t, c);
    CHECK_EQ(r.notice, WN::None);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
    t += kSec;
    r = core.handleEvent(WifiEvent::disconnected(201), t);
    CHECK_EQ(r.notice, WN::RetryScheduled);
    t += kWifiRetryDelayUs;
    r = core.poll(t, 0);
    CHECK_ACTIONS(r, AT::ConnectSta);
    t += kSec;
    r = core.handleEvent(WifiEvent::disconnected(201), t);
    CHECK_EQ(r.notice, WN::RetryScheduled);
    t += kWifiRetryDelayUs;
    r = core.poll(t, 0);
    CHECK_ACTIONS(r, AT::ConnectSta);
    t += kSec;
    r = core.handleEvent(WifiEvent::disconnected(201), t);
    CHECK_EQ(r.notice, WN::AttemptsExhausted);
    t += kSec;
    CHECK_EQ(core.info().phase, WifiPhase::Offline);
}

// Boot with stored credentials and get an IP -> Connected.
void driveToConnected(WifiCore &core, int64_t &t, const WifiCredentials &c,
                      const std::string &ip = "192.168.1.50")
{
    WifiResult r = core.boot(t, c);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
    t += kSec;
    r = core.handleEvent(WifiEvent::gotIp(ip), t);
    CHECK_EQ(r.notice, WN::StaConnected);
    CHECK_NO_ACTIONS(r);
    t += kSec;
    CHECK_EQ(core.info().phase, WifiPhase::Connected);
}

// Start the portal from the current state and expect Setup.
void driveToSetup(WifiCore &core, int64_t &t, bool expect_disconnect = false)
{
    WifiResult r = core.startSetup(t);
    CHECK_EQ(r.notice, WN::SetupStarted);
    if (expect_disconnect) {
        CHECK_ACTIONS(r, AT::DisconnectSta, AT::StartSetupServices);
    } else {
        CHECK_ACTIONS(r, AT::StartSetupServices);
    }
    CHECK_EQ(core.info().phase, WifiPhase::Setup);
    CHECK_EQ(core.info().ap_active, true);
    CHECK_EQ(core.info().ap_ssid, std::string(kApSsid));
    t += kSec;
}

// ---------------------------------------------------------------------------
// Boot
// ---------------------------------------------------------------------------

void testBootStoredAttemptsToOffline()
{
    WifiCore core = makeCore();
    const WifiCredentials home = creds("HomeNet", "password123");
    int64_t t = 10 * kSec;

    WifiResult r = core.boot(t, home);
    CHECK_EQ(r.ok, true);
    CHECK_EQ(r.notice, WN::None);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
    const WifiAction *apply = actionOf(r, AT::ApplyStaConfig);
    CHECK(apply != nullptr && apply->creds == home);
    CHECK_EQ(core.attemptNumber(), 1);
    CHECK_EQ(core.maxAttempts(), 3);
    CHECK_EQ(core.hasStoredCredentials(), true);
    CHECK_INFO(core.info(), WifiPhase::Connecting, "HomeNet", "", false, "", "");
    CHECK_EQ(core.info().ap_ssid, std::string(""));

    // Attempt 1 fails -> retry 2 scheduled after the retry delay.
    t += kSec;
    r = core.handleEvent(WifiEvent::disconnected(201), t);
    CHECK_EQ(r.notice, WN::RetryScheduled);
    CHECK_EQ(r.attempt, 2);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(core.attemptNumber(), 2);
    CHECK_INFO(core.info(), WifiPhase::Connecting, "HomeNet", "", false, "", "");
    CHECK_EQ(core.info().error, std::string(""));

    // Retry must not fire early.
    r = core.poll(t + kWifiRetryDelayUs - 1, 0);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(r.notice, WN::None);
    t += kWifiRetryDelayUs;
    r = core.poll(t, 0);
    CHECK_EQ(r.notice, WN::None);
    CHECK_EQ(r.attempt, 2);
    CHECK_ACTIONS(r, AT::ConnectSta);

    // Attempt 2 fails -> retry 3.
    t += kSec;
    r = core.handleEvent(WifiEvent::disconnected(201), t);
    CHECK_EQ(r.notice, WN::RetryScheduled);
    CHECK_EQ(r.attempt, 3);
    CHECK_EQ(core.attemptNumber(), 3);
    t += kWifiRetryDelayUs;
    r = core.poll(t, 0);
    CHECK_ACTIONS(r, AT::ConnectSta);

    // Attempt 3 fails -> Offline, stored SSID retained, no IP, error explains.
    t += kSec;
    r = core.handleEvent(WifiEvent::disconnected(201), t);
    CHECK_EQ(r.notice, WN::AttemptsExhausted);
    CHECK_EQ(r.attempt, 3);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(core.attemptNumber(), 0);
    CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", false, "",
               kWifiErrorConnect);

    // No hidden fourth attempt.
    r = core.poll(t + 100 * kSec, t + 100 * kSec);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", false, "",
               kWifiErrorConnect);
}

void testBootConnectTimeoutsToOffline()
{
    WifiCore core = makeCore();
    const WifiCredentials home = creds("HomeNet", "password123");
    const int64_t t0 = 5 * kSec;

    WifiResult r = core.boot(t0, home);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);

    // Attempt 1: association/DHCP times out (no disconnect event arrives).
    r = core.poll(t0 + kWifiConnectTimeoutUs - 1, 0);
    CHECK_NO_ACTIONS(r);
    r = core.poll(t0 + kWifiConnectTimeoutUs, 0);
    CHECK_EQ(r.notice, WN::ConnectTimeout);
    CHECK_EQ(r.attempt, 2);
    CHECK_ACTIONS(r, AT::DisconnectSta);
    CHECK_EQ(core.attemptNumber(), 2);
    CHECK_INFO(core.info(), WifiPhase::Connecting, "HomeNet", "", false, "", "");

    // Retry attempt 2 starts after the delay.
    const int64_t t1 = t0 + kWifiConnectTimeoutUs;
    r = core.poll(t1 + kWifiRetryDelayUs, 0);
    CHECK_ACTIONS(r, AT::ConnectSta);
    const int64_t t2 = t1 + kWifiRetryDelayUs;
    // Timeout check is relative to the actual connect start (t2).
    r = core.poll(t2 + kWifiConnectTimeoutUs - 1, 0);
    CHECK_NO_ACTIONS(r);
    r = core.poll(t2 + kWifiConnectTimeoutUs, 0);
    CHECK_EQ(r.notice, WN::ConnectTimeout);
    CHECK_EQ(r.attempt, 3);
    CHECK_ACTIONS(r, AT::DisconnectSta);
    CHECK_EQ(core.attemptNumber(), 3);

    // Attempt 3 times out -> Offline.
    const int64_t t3 = t2 + kWifiConnectTimeoutUs;
    r = core.poll(t3 + kWifiRetryDelayUs, 0);
    CHECK_ACTIONS(r, AT::ConnectSta);
    const int64_t t4 = t3 + kWifiRetryDelayUs;
    r = core.poll(t4 + kWifiConnectTimeoutUs, 0);
    CHECK_EQ(r.notice, WN::ConnectTimeout);
    CHECK_EQ(r.attempt, 3);
    CHECK_ACTIONS(r, AT::DisconnectSta);
    CHECK_EQ(core.attemptNumber(), 0);
    CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", false, "",
               kWifiErrorConnect);
}

void testBootWithoutCredentials()
{
    WifiCore core = makeCore();
    int64_t t = 0;

    WifiResult r = core.boot(t, WifiCredentials{});
    CHECK_EQ(r.ok, true);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", false, "", "");
    CHECK_EQ(core.hasStoredCredentials(), false);
    CHECK_EQ(core.attemptNumber(), 0);

    // Nothing auto-connects, ever.
    r = core.poll(t + 1000 * kSec, t + 1000 * kSec);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", false, "", "");

    // Stale events are ignored.
    r = core.handleEvent(WifiEvent::disconnected(8), t + 1);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(r.notice, WN::None);
    r = core.handleEvent(WifiEvent::gotIp("10.0.0.1"), t + 2);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", false, "", "");

    // Reconnect without stored credentials is rejected and explains why.
    r = core.reconnect(t + 3);
    CHECK_EQ(r.ok, false);
    CHECK_EQ(r.notice, WN::ReconnectRejected);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(core.info().error, std::string(kWifiErrorNoCredentials));
    CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", false, "",
               kWifiErrorNoCredentials);
}

// ---------------------------------------------------------------------------
// Setup portal start / cancel
// ---------------------------------------------------------------------------

void testPortalStartCancelFromNotConfigured()
{
    WifiCore core = makeCore();
    int64_t t = 0;

    driveToSetup(core, t);
    CHECK_INFO(core.info(), WifiPhase::Setup, "", "", true, kApSsid, "");

    // Idempotent while the portal is active.
    WifiResult r = core.startSetup(t);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(core.info(), WifiPhase::Setup, "", "", true, kApSsid, "");

    // Stale driver events from before the portal must not disturb Setup.
    r = core.handleEvent(WifiEvent::disconnected(8), t);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(core.info(), WifiPhase::Setup, "", "", true, kApSsid, "");
    r = core.handleEvent(WifiEvent::gotIp("10.9.9.9"), t);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(core.info(), WifiPhase::Setup, "", "", true, kApSsid, "");
    CHECK_EQ(core.info().ip, std::string(""));

    // Cancel tears down the portal and returns to NotConfigured.
    r = core.cancelSetup();
    CHECK_EQ(r.notice, WN::SetupCancelled);
    CHECK_ACTIONS(r, AT::StopSetupServices);
    CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", false, "", "");

    // Cancel is harmless once back in NotConfigured.
    r = core.cancelSetup();
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(r.notice, WN::SetupCancelled);
    CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", false, "", "");

    // Stale GOT_IP after cancel is ignored.
    r = core.handleEvent(WifiEvent::gotIp("10.1.1.1"), t + 1);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", false, "", "");
}

void testPortalStartCancelWithStoredAndConnected()
{
    const WifiCredentials home = creds("HomeNet", "password123");

    // From Offline: Setup reports the stored target; cancel restores Offline.
    {
        WifiCore core = makeCore();
        int64_t t = 0;
        driveToOffline(core, t, home);
        driveToSetup(core, t);
        CHECK_INFO(core.info(), WifiPhase::Setup, "HomeNet", "", true, kApSsid, "");
        WifiResult r = core.cancelSetup();
        CHECK_EQ(r.notice, WN::SetupCancelled);
        CHECK_ACTIONS(r, AT::StopSetupServices);
        CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", false, "", "");
        CHECK_EQ(core.hasStoredCredentials(), true);
    }

    // From Connected: starting setup disconnects STA first; cancel -> Offline.
    {
        WifiCore core = makeCore();
        int64_t t = 0;
        driveToConnected(core, t, home);
        driveToSetup(core, t, /*expect_disconnect=*/true);
        CHECK_INFO(core.info(), WifiPhase::Setup, "HomeNet", "", true, kApSsid, "");
        WifiResult r = core.cancelSetup();
        CHECK_EQ(r.notice, WN::SetupCancelled);
        CHECK_ACTIONS(r, AT::StopSetupServices);
        CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", false, "", "");
    }

    // From Connecting (boot auto-connect in flight): abort it, then Setup.
    {
        WifiCore core = makeCore();
        int64_t t = 0;
        WifiResult r = core.boot(t, home);
        CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
        t += kSec;
        driveToSetup(core, t, /*expect_disconnect=*/true);
        CHECK_INFO(core.info(), WifiPhase::Setup, "HomeNet", "", true, kApSsid, "");
        // Stale events from the aborted attempt are ignored.
        r = core.handleEvent(WifiEvent::disconnected(8), t);
        CHECK_NO_ACTIONS(r);
        r = core.handleEvent(WifiEvent::gotIp("10.2.2.2"), t + 1);
        CHECK_NO_ACTIONS(r);
        CHECK_INFO(core.info(), WifiPhase::Setup, "HomeNet", "", true, kApSsid, "");
        r = core.cancelSetup();
        CHECK_ACTIONS(r, AT::StopSetupServices);
        CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", false, "", "");
    }
}

// ---------------------------------------------------------------------------
// Setup timeouts: 180 s inactivity + 600 s hard cap
// ---------------------------------------------------------------------------

void testSetupInactivityTimeout()
{
    // NotConfigured -> timeout returns to NotConfigured, clears pending/IP.
    {
        WifiCore core = makeCore();
        const int64_t start = 1 * kSec;
        WifiResult r = core.startSetup(start);
        CHECK_EQ(r.notice, WN::SetupStarted);

        // 179 s idle: still open.
        r = core.poll(start + 179 * kSec, 0);
        CHECK_NO_ACTIONS(r);
        CHECK_INFO(core.info(), WifiPhase::Setup, "", "", true, kApSsid, "");

        // 180 s idle: timeout.
        r = core.poll(start + 180 * kSec, 0);
        CHECK_EQ(r.notice, WN::SetupIdleTimeout);
        CHECK_ACTIONS(r, AT::StopSetupServices);
        CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", false, "", "");
        CHECK_EQ(core.portalActive(), false);
        CHECK_EQ(core.attemptNumber(), 0);

        // Timers are cleared; polling later does nothing.
        r = core.poll(start + 1000 * kSec, 0);
        CHECK_NO_ACTIONS(r);
    }

    // Stored creds -> timeout returns to Offline with stored SSID.
    {
        WifiCore core = makeCore();
        const WifiCredentials home = creds("HomeNet", "password123");
        int64_t t = 0;
        driveToOffline(core, t, home);
        const int64_t start = t;
        WifiResult r = core.startSetup(start);
        CHECK_EQ(r.notice, WN::SetupStarted);
        r = core.poll(start + 180 * kSec, 0);
        CHECK_EQ(r.notice, WN::SetupIdleTimeout);
        CHECK_ACTIONS(r, AT::StopSetupServices);
        CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", false, "", "");
    }

    // Any HTTP activity refreshes the idle timer: last request at t=100 s
    // keeps the portal alive until t=280 s.
    {
        WifiCore core = makeCore();
        WifiResult r = core.startSetup(0);
        CHECK_EQ(r.notice, WN::SetupStarted);
        r = core.poll(100 * kSec, 100 * kSec);
        CHECK_NO_ACTIONS(r);
        r = core.poll(279 * kSec, 100 * kSec);
        CHECK_NO_ACTIONS(r);
        CHECK_INFO(core.info(), WifiPhase::Setup, "", "", true, kApSsid, "");
        r = core.poll(280 * kSec, 100 * kSec);
        CHECK_EQ(r.notice, WN::SetupIdleTimeout);
        CHECK_ACTIONS(r, AT::StopSetupServices);
        CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", false, "", "");
    }

    // A request at t=200 s moves the idle deadline to t=380 s (stays < 600 s).
    {
        WifiCore core = makeCore();
        core.startSetup(0);
        WifiResult r = core.poll(200 * kSec, 200 * kSec);
        CHECK_NO_ACTIONS(r);
        r = core.poll(379 * kSec, 200 * kSec);
        CHECK_NO_ACTIONS(r);
        r = core.poll(380 * kSec, 200 * kSec);
        CHECK_EQ(r.notice, WN::SetupIdleTimeout);
        CHECK_ACTIONS(r, AT::StopSetupServices);
    }
}

void testSetupHardCapTimeout()
{
    // Activity keeps the idle timer fresh, but the 600 s cap still closes the
    // portal even while the phone keeps polling /status.
    {
        WifiCore core = makeCore();
        core.startSetup(0);
        for (int64_t t = 60; t < 600; t += 60) {
            WifiResult r = core.poll(t * kSec, t * kSec);
            CHECK_NO_ACTIONS(r);
            CHECK_INFO(core.info(), WifiPhase::Setup, "", "", true, kApSsid, "");
        }
        // 599 s: last activity at 599 -> idle 0 s, cap not reached.
        WifiResult r = core.poll(599 * kSec, 599 * kSec);
        CHECK_NO_ACTIONS(r);
        // 600 s: idle is only 1 s but the hard cap fires.
        r = core.poll(600 * kSec, 599 * kSec);
        CHECK_EQ(r.notice, WN::SetupHardCapTimeout);
        CHECK_ACTIONS(r, AT::StopSetupServices);
        CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", false, "", "");
    }

    // Hard cap with stored credentials -> Offline.
    {
        WifiCore core = makeCore();
        const WifiCredentials home = creds("HomeNet", "password123");
        int64_t t = 0;
        driveToOffline(core, t, home);
        core.startSetup(0);
        WifiResult r = core.poll(600 * kSec, 599 * kSec);
        CHECK_EQ(r.notice, WN::SetupHardCapTimeout);
        CHECK_ACTIONS(r, AT::StopSetupServices);
        CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", false, "", "");
    }

    // Hard cap while a portal STA attempt is in flight: timeout disconnects the
    // attempt, tears down AP/portal, clears the pending credentials/IP and
    // restores the previously stored SSID (not the attempted one).
    {
        WifiCore core = makeCore();
        const WifiCredentials home = creds("HomeNet", "password123");
        const WifiCredentials other = creds("OtherNet", "otherpass99");
        int64_t t = 0;
        driveToOffline(core, t, home);
        core.startSetup(0);
        WifiResult r = core.poll(585 * kSec, 585 * kSec);  // activity at 585 s
        CHECK_NO_ACTIONS(r);
        r = core.handleEvent(WifiEvent::portalConnect(other.ssid, other.password),
                             585 * kSec);
        CHECK_EQ(r.notice, WN::PortalConnectAccepted);
        CHECK_INFO(core.info(), WifiPhase::Connecting, "OtherNet", "", true, kApSsid, "");

        r = core.poll(600 * kSec, 585 * kSec);
        CHECK_EQ(r.notice, WN::SetupHardCapTimeout);
        CHECK_ACTIONS(r, AT::DisconnectSta, AT::StopSetupServices);
        CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", false, "", "");

        // Late GOT_IP/disconnect from the aborted attempt are stale.
        r = core.handleEvent(WifiEvent::gotIp("10.0.0.5"), 600 * kSec + 1);
        CHECK_NO_ACTIONS(r);
        CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", false, "", "");
        r = core.handleEvent(WifiEvent::disconnected(8), 600 * kSec + 2);
        CHECK_NO_ACTIONS(r);

        // Pending "OtherNet" was never committed: reconnect applies "HomeNet".
        r = core.reconnect(601 * kSec);
        CHECK_EQ(r.ok, true);
        CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
        const WifiAction *apply = actionOf(r, AT::ApplyStaConfig);
        CHECK(apply != nullptr && apply->creds == home);
        CHECK(apply != nullptr && apply->creds != other);
    }
}

// ---------------------------------------------------------------------------
// Portal credential attempts
// ---------------------------------------------------------------------------

void testPortalConnectFailureKeepsPortal()
{
    WifiCore core = makeCore();
    int64_t t = 0;
    driveToSetup(core, t);

    const WifiCredentials bad = creds("WrongNet", "wrongpass1");
    WifiResult r = core.handleEvent(WifiEvent::portalConnect(bad.ssid, bad.password), t);
    CHECK_EQ(r.notice, WN::PortalConnectAccepted);
    CHECK_EQ(r.attempt, 1);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
    const WifiAction *apply = actionOf(r, AT::ApplyStaConfig);
    CHECK(apply != nullptr && apply->creds == bad);
    CHECK_INFO(core.info(), WifiPhase::Connecting, "WrongNet", "", true, kApSsid, "");
    CHECK_EQ(core.attemptNumber(), 1);

    // A second submit while Connecting is ignored (busy).
    r = core.handleEvent(WifiEvent::portalConnect("Second", "secondpass"), t + 1);
    CHECK_EQ(r.notice, WN::PortalConnectIgnored);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(core.info(), WifiPhase::Connecting, "WrongNet", "", true, kApSsid, "");

    // Failure -> Failed, portal stays open, attempted SSID kept for /status,
    // error explains, no automatic retry loop.
    t += kSec;
    r = core.handleEvent(WifiEvent::disconnected(202), t);
    CHECK_EQ(r.notice, WN::PortalAttemptFailed);
    CHECK_EQ(r.attempt, 1);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(core.info(), WifiPhase::Failed, "WrongNet", "", true, kApSsid,
               kWifiErrorConnect);
    CHECK_EQ(core.attemptNumber(), 0);
    CHECK_EQ(core.portalActive(), true);

    // No automatic loop: polls with fresh /status activity keep Failed.
    for (int i = 0; i < 5; ++i) {
        t += 10 * kSec;
        r = core.poll(t, t);
        CHECK_NO_ACTIONS(r);
        CHECK_EQ(core.info().phase, WifiPhase::Failed);
    }
    // Still < 180 s idle since t? Use a quick poll; then verify idle still
    // applies to Failed: after 180 s without requests the portal closes.
    r = core.poll(t + 180 * kSec, t);
    CHECK_EQ(r.notice, WN::SetupIdleTimeout);
    CHECK_ACTIONS(r, AT::StopSetupServices);
    CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", false, "", "");

    // Retry from Failed: a new submit starts a fresh single attempt (no loop).
    {
        WifiCore retry_core = makeCore();
        int64_t t2 = 0;
        driveToSetup(retry_core, t2);
        WifiResult rr = retry_core.handleEvent(WifiEvent::portalConnect("Wrong", "badpass1"), t2);
        CHECK_EQ(rr.notice, WN::PortalConnectAccepted);
        t2 += kSec;
        rr = retry_core.handleEvent(WifiEvent::disconnected(202), t2);
        CHECK_EQ(rr.notice, WN::PortalAttemptFailed);
        CHECK_EQ(retry_core.info().phase, WifiPhase::Failed);

        t2 += kSec;
        rr = retry_core.handleEvent(WifiEvent::portalConnect("Right", "goodpass1"), t2);
        CHECK_EQ(rr.notice, WN::PortalConnectAccepted);
        CHECK_ACTIONS(rr, AT::ApplyStaConfig, AT::ConnectSta);
        const WifiAction *a2 = actionOf(rr, AT::ApplyStaConfig);
        CHECK(a2 != nullptr && a2->creds == creds("Right", "goodpass1"));
        CHECK_INFO(retry_core.info(), WifiPhase::Connecting, "Right", "", true, kApSsid, "");
        CHECK_EQ(retry_core.attemptNumber(), 1);
    }
}

void testPortalConnectFailureRestoresStored()
{
    // Previous stored credentials must never be overwritten by a failed portal
    // attempt; cancelling returns to Offline with the stored SSID.
    WifiCore core = makeCore();
    const WifiCredentials home = creds("HomeNet", "password123");
    const WifiCredentials attempt = creds("NewNet", "newpass99");
    int64_t t = 0;
    driveToOffline(core, t, home);
    driveToSetup(core, t);

    WifiResult r = core.handleEvent(WifiEvent::portalConnect(attempt.ssid, attempt.password), t);
    CHECK_EQ(r.notice, WN::PortalConnectAccepted);
    t += kSec;
    r = core.handleEvent(WifiEvent::disconnected(15), t);
    CHECK_EQ(r.notice, WN::PortalAttemptFailed);
    CHECK_INFO(core.info(), WifiPhase::Failed, "NewNet", "", true, kApSsid,
               kWifiErrorConnect);

    // Reconnect is rejected without stored creds... but here stored creds
    // exist, so reconnect tears down the portal and retries "HomeNet".
    r = core.reconnect(t + 1);
    CHECK_EQ(r.ok, true);
    CHECK_EQ(r.notice, WN::ReconnectRequested);
    CHECK_ACTIONS(r, AT::StopSetupServices, AT::ApplyStaConfig, AT::ConnectSta);
    const WifiAction *apply = actionOf(r, AT::ApplyStaConfig);
    CHECK(apply != nullptr && apply->creds == home);
    CHECK_INFO(core.info(), WifiPhase::Connecting, "HomeNet", "", false, "", "");
    CHECK_EQ(core.info().ap_active, false);
    CHECK_EQ(core.info().ap_ssid, std::string(""));
}

void testPortalConnectSuccessSavesAndTearsDown()
{
    WifiCore core = makeCore();
    const WifiCredentials home = creds("HomeNet", "password123");
    int64_t t = 0;
    driveToSetup(core, t);

    // No SaveCredentials before an IP arrives.
    WifiResult r = core.handleEvent(WifiEvent::portalConnect(home.ssid, home.password), t);
    CHECK_EQ(r.notice, WN::PortalConnectAccepted);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
    CHECK_EQ(actionOf(r, AT::SaveCredentials), nullptr);
    CHECK_INFO(core.info(), WifiPhase::Connecting, "HomeNet", "", true, kApSsid, "");

    // GOT_IP validates and requests the NVS save; IP is NOT exposed yet.
    t += kSec;
    r = core.handleEvent(WifiEvent::gotIp("192.168.1.50"), t);
    CHECK_EQ(r.notice, WN::None);
    CHECK_ACTIONS(r, AT::SaveCredentials);
    const WifiAction *save = actionOf(r, AT::SaveCredentials);
    CHECK(save != nullptr && save->creds == home);
    CHECK_INFO(core.info(), WifiPhase::Connecting, "HomeNet", "", true, kApSsid, "");
    CHECK_EQ(core.info().ip, std::string(""));  // IP only in Connected

    // Duplicate/late GOT_IP while the save is pending is ignored.
    r = core.handleEvent(WifiEvent::gotIp("10.0.0.99"), t + 1);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(core.info(), WifiPhase::Connecting, "HomeNet", "", true, kApSsid, "");

    // Save succeeds: commit pending -> stored/active, IP exposed, portal
    // teardown emitted, phase Connected.
    r = core.onSaveResult(true);
    CHECK_EQ(r.notice, WN::StaConnected);
    CHECK_ACTIONS(r, AT::StopSetupServices);
    CHECK_INFO(core.info(), WifiPhase::Connected, "HomeNet", "192.168.1.50", false, "", "");

    // Stable while connected; duplicate GOT_IP ignored; no pending timers.
    r = core.poll(t + 100 * kSec, 0);
    CHECK_NO_ACTIONS(r);
    r = core.handleEvent(WifiEvent::gotIp("10.0.0.1"), t + 101 * kSec);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(core.info(), WifiPhase::Connected, "HomeNet", "192.168.1.50", false, "", "");

    // Committed credentials are now the stored ones: reconnect uses HomeNet.
    t += 102 * kSec;
    r = core.reconnect(t);
    CHECK_EQ(r.ok, true);
    CHECK_ACTIONS(r, AT::DisconnectSta);
    t += 1 * kSec;
    r = core.handleEvent(WifiEvent::disconnected(8), t);
    CHECK_EQ(r.notice, WN::None);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
    const WifiAction *reapply = actionOf(r, AT::ApplyStaConfig);
    CHECK(reapply != nullptr && reapply->creds == home);
}

void testPortalConnectReplacesStoredCredentials()
{
    WifiCore core = makeCore();
    const WifiCredentials old_creds = creds("OldNet", "oldpass99");
    const WifiCredentials new_creds = creds("NewNet", "newpass99");
    int64_t t = 0;
    driveToOffline(core, t, old_creds);
    driveToSetup(core, t);

    WifiResult r = core.handleEvent(WifiEvent::portalConnect(new_creds.ssid, new_creds.password), t);
    CHECK_EQ(r.notice, WN::PortalConnectAccepted);
    t += kSec;
    r = core.handleEvent(WifiEvent::gotIp("192.168.4.77"), t);
    CHECK_ACTIONS(r, AT::SaveCredentials);
    r = core.onSaveResult(true);
    CHECK_ACTIONS(r, AT::StopSetupServices);
    CHECK_INFO(core.info(), WifiPhase::Connected, "NewNet", "192.168.4.77", false, "", "");

    // Post-connected drop now reconnects with NewNet, not OldNet.
    t += kSec;
    r = core.handleEvent(WifiEvent::disconnected(201), t);
    CHECK_EQ(r.notice, WN::StaDropped);
    const WifiAction *apply = actionOf(r, AT::ApplyStaConfig);
    CHECK(apply != nullptr && apply->creds == new_creds);
}

void testSaveFailureKeepsPortalAndDoesNotCommit()
{
    WifiCore core = makeCore();
    const WifiCredentials old_creds = creds("OldNet", "oldpass99");
    const WifiCredentials new_creds = creds("NewNet", "newpass99");
    int64_t t = 0;
    driveToOffline(core, t, old_creds);
    driveToSetup(core, t);

    WifiResult r = core.handleEvent(WifiEvent::portalConnect(new_creds.ssid, new_creds.password), t);
    CHECK_EQ(r.notice, WN::PortalConnectAccepted);
    t += kSec;
    r = core.handleEvent(WifiEvent::gotIp("192.168.1.88"), t);
    CHECK_ACTIONS(r, AT::SaveCredentials);

    // NVS save failed: Failed + portal stays, error CREDENTIALS NOT SAVED,
    // STA disconnected, IP cleared, attempted SSID visible, no commit.
    r = core.onSaveResult(false);
    CHECK_EQ(r.notice, WN::SaveFailed);
    CHECK_ACTIONS(r, AT::DisconnectSta);
    CHECK_INFO(core.info(), WifiPhase::Failed, "NewNet", "", true, kApSsid,
               kWifiErrorSave);
    CHECK_EQ(core.portalActive(), true);
    CHECK_EQ(core.attemptNumber(), 0);

    // Late GOT_IP / disconnect while Failed are ignored (save failure is final
    // for that attempt).
    r = core.handleEvent(WifiEvent::gotIp("192.168.1.89"), t + 1);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(core.info(), WifiPhase::Failed, "NewNet", "", true, kApSsid,
               kWifiErrorSave);
    r = core.handleEvent(WifiEvent::disconnected(8), t + 2);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(core.info(), WifiPhase::Failed, "NewNet", "", true, kApSsid,
               kWifiErrorSave);

    // A retry from Failed is allowed; on success it commits the new creds.
    r = core.handleEvent(WifiEvent::portalConnect(new_creds.ssid, new_creds.password), t + 3);
    CHECK_EQ(r.notice, WN::PortalConnectAccepted);
    CHECK_INFO(core.info(), WifiPhase::Connecting, "NewNet", "", true, kApSsid, "");
    t += 4 * kSec;
    r = core.handleEvent(WifiEvent::gotIp("192.168.1.90"), t);
    CHECK_ACTIONS(r, AT::SaveCredentials);
    CHECK_INFO(core.info(), WifiPhase::Connecting, "NewNet", "", true, kApSsid, "");
    r = core.onSaveResult(true);
    CHECK_ACTIONS(r, AT::StopSetupServices);
    CHECK_INFO(core.info(), WifiPhase::Connected, "NewNet", "192.168.1.90", false, "", "");
}

void testSaveFailureCancelRestoresOldStored()
{
    WifiCore core = makeCore();
    const WifiCredentials old_creds = creds("OldNet", "oldpass99");
    const WifiCredentials new_creds = creds("NewNet", "newpass99");
    int64_t t = 0;
    driveToOffline(core, t, old_creds);
    driveToSetup(core, t);

    WifiResult r = core.handleEvent(WifiEvent::portalConnect(new_creds.ssid, new_creds.password), t);
    CHECK_EQ(r.notice, WN::PortalConnectAccepted);
    t += kSec;
    r = core.handleEvent(WifiEvent::gotIp("10.0.0.5"), t);
    CHECK_ACTIONS(r, AT::SaveCredentials);
    r = core.onSaveResult(false);
    CHECK_EQ(r.notice, WN::SaveFailed);

    // Cancel from Failed: old stored credentials remain in effect.
    r = core.cancelSetup();
    CHECK_EQ(r.notice, WN::SetupCancelled);
    CHECK_ACTIONS(r, AT::StopSetupServices);
    CHECK_INFO(core.info(), WifiPhase::Offline, "OldNet", "", false, "", "");

    r = core.reconnect(t + 2);
    CHECK_EQ(r.ok, true);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
    const WifiAction *apply = actionOf(r, AT::ApplyStaConfig);
    CHECK(apply != nullptr && apply->creds == old_creds);
    CHECK(apply != nullptr && apply->creds != new_creds);
}

void testPortalSaveFailureWithoutStored()
{
    WifiCore core = makeCore();
    int64_t t = 0;
    driveToSetup(core, t);
    WifiResult r = core.handleEvent(WifiEvent::portalConnect("SomeNet", "somepass1"), t);
    CHECK_EQ(r.notice, WN::PortalConnectAccepted);
    t += kSec;
    r = core.handleEvent(WifiEvent::gotIp("10.0.0.7"), t);
    CHECK_ACTIONS(r, AT::SaveCredentials);
    r = core.onSaveResult(false);
    CHECK_EQ(r.notice, WN::SaveFailed);
    CHECK_INFO(core.info(), WifiPhase::Failed, "SomeNet", "", true, kApSsid,
               kWifiErrorSave);
    CHECK_EQ(core.hasStoredCredentials(), false);

    // Cancel -> NotConfigured, empty SSID/IP, no stored creds.
    r = core.cancelSetup();
    CHECK_ACTIONS(r, AT::StopSetupServices);
    CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", false, "", "");
    r = core.reconnect(t + 5);
    CHECK_EQ(r.ok, false);
    CHECK_EQ(r.notice, WN::ReconnectRejected);
}

// ---------------------------------------------------------------------------
// Cancel vs GOT_IP race / stale events
// ---------------------------------------------------------------------------

void testCancelVsGotIpRace()
{
    // Cancel processed while the portal attempt is still Connecting: the STA
    // attempt is aborted and a GOT_IP that was queued afterwards is stale.
    {
        WifiCore core = makeCore();
        const WifiCredentials home = creds("HomeNet", "password123");
        int64_t t = 0;
        driveToSetup(core, t);
        WifiResult r = core.handleEvent(WifiEvent::portalConnect(home.ssid, home.password), t);
        CHECK_EQ(r.notice, WN::PortalConnectAccepted);
        t += kSec;

        r = core.cancelSetup();
        CHECK_EQ(r.notice, WN::SetupCancelled);
        CHECK_ACTIONS(r, AT::DisconnectSta, AT::StopSetupServices);
        CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", false, "", "");

        // Stale GOT_IP + disconnect from the aborted attempt: ignored, never
        // saved, never exposed as Connected, no IP.
        r = core.handleEvent(WifiEvent::gotIp("192.168.1.50"), t + 1);
        CHECK_NO_ACTIONS(r);
        CHECK_EQ(actionOf(r, AT::SaveCredentials), nullptr);
        CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", false, "", "");
        r = core.handleEvent(WifiEvent::disconnected(8), t + 2);
        CHECK_NO_ACTIONS(r);
        CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", false, "", "");
        r = core.poll(t + 200 * kSec, 0);
        CHECK_NO_ACTIONS(r);
        CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", false, "", "");
    }

    // Cancel processed after Connected (save succeeded): safe no-op.
    {
        WifiCore core = makeCore();
        int64_t t = 0;
        driveToSetup(core, t);
        WifiResult r = core.handleEvent(WifiEvent::portalConnect("HomeNet", "password123"), t);
        CHECK_EQ(r.notice, WN::PortalConnectAccepted);
        t += kSec;
        r = core.handleEvent(WifiEvent::gotIp("192.168.1.50"), t);
        CHECK_ACTIONS(r, AT::SaveCredentials);
        r = core.onSaveResult(true);
        CHECK_ACTIONS(r, AT::StopSetupServices);
        CHECK_INFO(core.info(), WifiPhase::Connected, "HomeNet", "192.168.1.50", false, "", "");

        r = core.cancelSetup();
        CHECK_EQ(r.notice, WN::CancelIgnoredConnected);
        CHECK_NO_ACTIONS(r);
        CHECK_INFO(core.info(), WifiPhase::Connected, "HomeNet", "192.168.1.50", false, "",
                   "");
        CHECK_EQ(core.hasStoredCredentials(), true);
    }

    // Cancel during boot auto-connect (no portal): abort attempt -> Offline.
    {
        WifiCore core = makeCore();
        const WifiCredentials home = creds("HomeNet", "password123");
        int64_t t = 0;
        WifiResult r = core.boot(t, home);
        CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
        t += kSec;
        r = core.cancelSetup();
        CHECK_EQ(r.notice, WN::SetupCancelled);
        CHECK_ACTIONS(r, AT::DisconnectSta);
        CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", false, "", "");
        // Stale GOT_IP from the aborted boot attempt ignored.
        r = core.handleEvent(WifiEvent::gotIp("10.0.0.1"), t + 1);
        CHECK_NO_ACTIONS(r);
        CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", false, "", "");
    }

    // Cancel while Failed: portal closes, error cleared, stored SSID restored.
    {
        WifiCore core = makeCore();
        const WifiCredentials home = creds("HomeNet", "password123");
        int64_t t = 0;
        driveToOffline(core, t, home);
        driveToSetup(core, t);
        WifiResult r = core.handleEvent(WifiEvent::portalConnect("BadNet", "badpass99"), t);
        CHECK_EQ(r.notice, WN::PortalConnectAccepted);
        t += kSec;
        r = core.handleEvent(WifiEvent::disconnected(202), t);
        CHECK_EQ(r.notice, WN::PortalAttemptFailed);
        CHECK_EQ(core.info().phase, WifiPhase::Failed);

        r = core.cancelSetup();
        CHECK_EQ(r.notice, WN::SetupCancelled);
        CHECK_ACTIONS(r, AT::StopSetupServices);
        CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", false, "", "");
    }

    // Cancel while a reconnect is waiting for its disconnect ack: the ack that
    // arrives later is stale and must not start an attempt.
    {
        WifiCore core = makeCore();
        const WifiCredentials home = creds("HomeNet", "password123");
        int64_t t = 0;
        driveToConnected(core, t, home);
        WifiResult r = core.reconnect(t);
        CHECK_EQ(r.ok, true);
        CHECK_ACTIONS(r, AT::DisconnectSta);
        CHECK_INFO(core.info(), WifiPhase::Connecting, "HomeNet", "", false, "", "");

        r = core.cancelSetup();
        CHECK_EQ(r.notice, WN::SetupCancelled);
        CHECK_ACTIONS(r, AT::DisconnectSta);
        CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", false, "", "");
        r = core.handleEvent(WifiEvent::disconnected(8), t + 1);
        CHECK_NO_ACTIONS(r);
        CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", false, "", "");
        r = core.poll(t + 10 * kSec, 0);
        CHECK_NO_ACTIONS(r);
    }
}

void testStaleEventsInEveryPhase()
{
    const WifiCredentials home = creds("HomeNet", "password123");

    // Setup: stale GOT_IP and disconnect ignored (covered above), plus stale
    // PortalConnect with a missing SSID ignored.
    {
        WifiCore core = makeCore();
        int64_t t = 0;
        driveToSetup(core, t);
        WifiResult r = core.handleEvent(WifiEvent::portalConnect("", "password123"), t);
        CHECK_EQ(r.notice, WN::PortalConnectIgnored);
        CHECK_NO_ACTIONS(r);
        CHECK_INFO(core.info(), WifiPhase::Setup, "", "", true, kApSsid, "");
    }

    // Failed: stale GOT_IP / disconnect ignored.
    {
        WifiCore core = makeCore();
        int64_t t = 0;
        driveToSetup(core, t);
        core.handleEvent(WifiEvent::portalConnect("Bad", "badpass99"), t);
        t += kSec;
        core.handleEvent(WifiEvent::disconnected(202), t);
        CHECK_EQ(core.info().phase, WifiPhase::Failed);
        WifiResult r = core.handleEvent(WifiEvent::gotIp("10.0.0.1"), t + 1);
        CHECK_NO_ACTIONS(r);
        r = core.handleEvent(WifiEvent::disconnected(8), t + 2);
        CHECK_NO_ACTIONS(r);
        CHECK_INFO(core.info(), WifiPhase::Failed, "Bad", "", true, kApSsid,
                   kWifiErrorConnect);
    }

    // Offline: stale events and duplicate disconnects ignored.
    {
        WifiCore core = makeCore();
        int64_t t = 0;
        driveToOffline(core, t, home);
        WifiResult r = core.handleEvent(WifiEvent::gotIp("10.0.0.1"), t);
        CHECK_NO_ACTIONS(r);
        r = core.handleEvent(WifiEvent::disconnected(8), t + 1);
        CHECK_NO_ACTIONS(r);
        r = core.handleEvent(WifiEvent::disconnected(201), t + 2);
        CHECK_NO_ACTIONS(r);
        CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", false, "",
                   kWifiErrorConnect);
        CHECK_NO_ACTIONS(core.poll(t + 10 * kSec, 0));
    }

    // Connecting with a retry pending: duplicate disconnects are ignored and
    // do not burn extra attempts.
    {
        WifiCore core = makeCore();
        int64_t t = 0;
        WifiResult r = core.boot(t, home);
        CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
        t += kSec;
        r = core.handleEvent(WifiEvent::disconnected(201), t);
        CHECK_EQ(r.notice, WN::RetryScheduled);
        CHECK_EQ(core.attemptNumber(), 2);
        r = core.handleEvent(WifiEvent::disconnected(201), t + 1);
        CHECK_NO_ACTIONS(r);
        CHECK_EQ(r.notice, WN::None);
        CHECK_EQ(core.attemptNumber(), 2);
        CHECK_INFO(core.info(), WifiPhase::Connecting, "HomeNet", "", false, "", "");
        // Retry still fires once.
        t += kWifiRetryDelayUs;
        r = core.poll(t, 0);
        CHECK_ACTIONS(r, AT::ConnectSta);
        CHECK_EQ(r.attempt, 2);
    }

    // Connected: duplicate GOT_IP ignored; unrelated PortalConnect ignored.
    {
        WifiCore core = makeCore();
        int64_t t = 0;
        driveToConnected(core, t, home);
        WifiResult r = core.handleEvent(WifiEvent::gotIp("10.0.0.2"), t);
        CHECK_NO_ACTIONS(r);
        r = core.handleEvent(WifiEvent::portalConnect("Other", "otherpass1"), t + 1);
        CHECK_EQ(r.notice, WN::PortalConnectIgnored);
        CHECK_NO_ACTIONS(r);
        CHECK_INFO(core.info(), WifiPhase::Connected, "HomeNet", "192.168.1.50", false, "",
                   "");
    }

    // Reconnect ack: the first disconnect after reconnect() starts attempt 1;
    // it is not counted as a failed attempt. A following GOT_IP wins cleanly.
    {
        WifiCore core = makeCore();
        int64_t t = 0;
        driveToConnected(core, t, home);
        WifiResult r = core.reconnect(t);
        CHECK_ACTIONS(r, AT::DisconnectSta);
        t += 1 * kSec;
        r = core.handleEvent(WifiEvent::disconnected(8), t);
        CHECK_EQ(r.notice, WN::None);
        CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
        CHECK_EQ(core.attemptNumber(), 1);
        CHECK_INFO(core.info(), WifiPhase::Connecting, "HomeNet", "", false, "", "");
        r = core.handleEvent(WifiEvent::gotIp("192.168.1.51"), t + 1);
        CHECK_EQ(r.notice, WN::StaConnected);
        CHECK_INFO(core.info(), WifiPhase::Connected, "HomeNet", "192.168.1.51", false, "",
                   "");
    }
}

// ---------------------------------------------------------------------------
// Setup start failure rollback
// ---------------------------------------------------------------------------

void testSetupStartFailureRollback()
{
    // NotConfigured: rollback to NotConfigured, error SETUP FAILED, no creds.
    {
        WifiCore core = makeCore();
        int64_t t = 0;
        WifiResult r = core.startSetup(t);
        CHECK_EQ(r.notice, WN::SetupStarted);
        CHECK_ACTIONS(r, AT::StartSetupServices);
        CHECK_INFO(core.info(), WifiPhase::Setup, "", "", true, kApSsid, "");

        r = core.onSetupStartFailed();
        CHECK_EQ(r.ok, false);
        CHECK_EQ(r.notice, WN::SetupStartFailed);
        CHECK_ACTIONS(r, AT::StopSetupServices, AT::RestoreStaMode);
        CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", false, "",
                   kWifiErrorSetup);

        // Stale GOT_IP after rollback ignored; a retry can start setup again.
        r = core.handleEvent(WifiEvent::gotIp("10.0.0.1"), t + 1);
        CHECK_NO_ACTIONS(r);
        r = core.startSetup(t + 2);
        CHECK_EQ(r.notice, WN::SetupStarted);
        CHECK_ACTIONS(r, AT::StartSetupServices);
        CHECK_INFO(core.info(), WifiPhase::Setup, "", "", true, kApSsid, "");
    }

    // Offline with stored creds: restore STA config, keep creds, phase Offline.
    {
        WifiCore core = makeCore();
        const WifiCredentials home = creds("HomeNet", "password123");
        int64_t t = 0;
        driveToOffline(core, t, home);
        WifiResult r = core.startSetup(t);
        CHECK_EQ(r.notice, WN::SetupStarted);
        CHECK_ACTIONS(r, AT::StartSetupServices);
        r = core.onSetupStartFailed();
        CHECK_EQ(r.ok, false);
        CHECK_EQ(r.notice, WN::SetupStartFailed);
        CHECK_ACTIONS(r, AT::StopSetupServices, AT::RestoreStaMode, AT::ApplyStaConfig);
        const WifiAction *apply = actionOf(r, AT::ApplyStaConfig);
        CHECK(apply != nullptr && apply->creds == home);
        CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", false, "",
                   kWifiErrorSetup);
        CHECK_EQ(core.hasStoredCredentials(), true);

        // Reconnect still works after rollback.
        r = core.reconnect(t + 1);
        CHECK_EQ(r.ok, true);
        CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
        CHECK_INFO(core.info(), WifiPhase::Connecting, "HomeNet", "", false, "", "");
    }

    // Connected: starting setup disconnects first; failure falls back to
    // Offline with the stored SSID and no IP.
    {
        WifiCore core = makeCore();
        const WifiCredentials home = creds("HomeNet", "password123");
        int64_t t = 0;
        driveToConnected(core, t, home);
        WifiResult r = core.startSetup(t);
        CHECK_EQ(r.notice, WN::SetupStarted);
        CHECK_ACTIONS(r, AT::DisconnectSta, AT::StartSetupServices);
        CHECK_INFO(core.info(), WifiPhase::Setup, "HomeNet", "", true, kApSsid, "");

        r = core.onSetupStartFailed();
        CHECK_EQ(r.ok, false);
        CHECK_ACTIONS(r, AT::StopSetupServices, AT::RestoreStaMode, AT::ApplyStaConfig);
        CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", false, "",
                   kWifiErrorSetup);
    }

    // Rollback without an active portal is rejected and changes nothing.
    {
        WifiCore core = makeCore();
        WifiResult r = core.onSetupStartFailed();
        CHECK_EQ(r.ok, false);
        CHECK_NO_ACTIONS(r);
        CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", false, "", "");
    }
}

// ---------------------------------------------------------------------------
// Reconnect / forget / shutdown
// ---------------------------------------------------------------------------

void testReconnectFromOfflineAndConnected()
{
    const WifiCredentials home = creds("HomeNet", "password123");

    // From Offline: apply stored config + connect immediately.
    {
        WifiCore core = makeCore();
        int64_t t = 0;
        driveToOffline(core, t, home);
        WifiResult r = core.reconnect(t);
        CHECK_EQ(r.ok, true);
        CHECK_EQ(r.notice, WN::ReconnectRequested);
        CHECK_EQ(r.attempt, 1);
        CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
        const WifiAction *apply = actionOf(r, AT::ApplyStaConfig);
        CHECK(apply != nullptr && apply->creds == home);
        CHECK_INFO(core.info(), WifiPhase::Connecting, "HomeNet", "", false, "", "");
        CHECK_EQ(core.attemptNumber(), 1);

        t += kSec;
        r = core.handleEvent(WifiEvent::gotIp("192.168.1.60"), t);
        CHECK_EQ(r.notice, WN::StaConnected);
        CHECK_INFO(core.info(), WifiPhase::Connected, "HomeNet", "192.168.1.60", false, "",
                   "");
    }

    // From Connected: disconnect first, wait for the ack, then reconnect.
    {
        WifiCore core = makeCore();
        int64_t t = 0;
        driveToConnected(core, t, home, "192.168.1.61");
        WifiResult r = core.reconnect(t);
        CHECK_EQ(r.ok, true);
        CHECK_EQ(r.notice, WN::ReconnectRequested);
        CHECK_ACTIONS(r, AT::DisconnectSta);
        CHECK_INFO(core.info(), WifiPhase::Connecting, "HomeNet", "", false, "", "");
        CHECK_EQ(core.attemptNumber(), 0);

        // No attempt before the ack arrives; the deadline has not elapsed.
        r = core.poll(t + kWifiReconnectDisconnectTimeoutUs - 1, 0);
        CHECK_NO_ACTIONS(r);

        // Ack arrives -> fresh attempt 1 with stored credentials.
        t += kSec;
        r = core.handleEvent(WifiEvent::disconnected(8), t);
        CHECK_EQ(r.notice, WN::None);
        CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
        CHECK_EQ(core.attemptNumber(), 1);
        CHECK_INFO(core.info(), WifiPhase::Connecting, "HomeNet", "", false, "", "");

        // GOT_IP completes the reconnect.
        r = core.handleEvent(WifiEvent::gotIp("192.168.1.61"), t + 1);
        CHECK_EQ(r.notice, WN::StaConnected);
        CHECK_INFO(core.info(), WifiPhase::Connected, "HomeNet", "192.168.1.61", false, "",
                   "");
    }

    // From Connected with a lost disconnect ack: bounded fallback starts
    // attempt 1 after the reconnect deadline.
    {
        WifiCore core = makeCore();
        int64_t t = 0;
        driveToConnected(core, t, home);
        WifiResult r = core.reconnect(t);
        CHECK_ACTIONS(r, AT::DisconnectSta);
        r = core.poll(t + kWifiReconnectDisconnectTimeoutUs - 1, 0);
        CHECK_NO_ACTIONS(r);
        r = core.poll(t + kWifiReconnectDisconnectTimeoutUs, 0);
        CHECK_EQ(r.notice, WN::ReconnectDisconnectTimeout);
        CHECK_EQ(r.attempt, 1);
        CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
        CHECK_EQ(core.attemptNumber(), 1);
        CHECK_INFO(core.info(), WifiPhase::Connecting, "HomeNet", "", false, "", "");
    }

    // From Connecting (boot attempt in flight): disconnect and wait for ack
    // before restarting; the old attempt does not consume an attempt number.
    {
        WifiCore core = makeCore();
        int64_t t = 0;
        core.boot(t, home);
        t += kSec;
        WifiResult r = core.reconnect(t);
        CHECK_EQ(r.ok, true);
        CHECK_EQ(r.notice, WN::ReconnectRequested);
        CHECK_ACTIONS(r, AT::DisconnectSta);
        CHECK_EQ(core.attemptNumber(), 0);
        CHECK_INFO(core.info(), WifiPhase::Connecting, "HomeNet", "", false, "", "");
        // Stale GOT_IP while waiting for the ack is ignored.
        r = core.handleEvent(WifiEvent::gotIp("10.0.0.1"), t + 1);
        CHECK_NO_ACTIONS(r);
        CHECK_INFO(core.info(), WifiPhase::Connecting, "HomeNet", "", false, "", "");
        // Ack starts attempt 1.
        r = core.handleEvent(WifiEvent::disconnected(8), t + 2);
        CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
        CHECK_EQ(core.attemptNumber(), 1);
    }

    // Reconnect while a portal attempt is in flight: abort it, tear the portal
    // down, wait for the disconnect ack, then reconnect with the stored creds.
    {
        WifiCore core = makeCore();
        const WifiCredentials attempt = creds("NewNet", "newpass99");
        int64_t t = 0;
        driveToOffline(core, t, home);
        driveToSetup(core, t);
        WifiResult r = core.handleEvent(WifiEvent::portalConnect(attempt.ssid, attempt.password), t);
        CHECK_EQ(r.notice, WN::PortalConnectAccepted);
        t += kSec;
        r = core.reconnect(t);
        CHECK_EQ(r.ok, true);
        CHECK_EQ(r.notice, WN::ReconnectRequested);
        CHECK_ACTIONS(r, AT::DisconnectSta, AT::StopSetupServices);
        CHECK_INFO(core.info(), WifiPhase::Connecting, "HomeNet", "", false, "", "");
        CHECK_EQ(core.info().ap_active, false);
        CHECK_EQ(core.info().ap_ssid, std::string(""));
        CHECK_EQ(core.attemptNumber(), 0);

        // Stale GOT_IP from the aborted portal attempt is ignored while waiting
        // for the disconnect acknowledgement.
        r = core.handleEvent(WifiEvent::gotIp("10.9.9.9"), t + 1);
        CHECK_NO_ACTIONS(r);
        CHECK_INFO(core.info(), WifiPhase::Connecting, "HomeNet", "", false, "", "");

        // Disconnect ack starts attempt 1 with the stored credentials.
        r = core.handleEvent(WifiEvent::disconnected(8), t + 2);
        CHECK_EQ(r.notice, WN::None);
        CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
        const WifiAction *apply = actionOf(r, AT::ApplyStaConfig);
        CHECK(apply != nullptr && apply->creds == home);
        CHECK(apply != nullptr && apply->creds != attempt);
        CHECK_EQ(core.attemptNumber(), 1);
        CHECK_INFO(core.info(), WifiPhase::Connecting, "HomeNet", "", false, "", "");
    }

    // Reconnect attempts also retry 3 times total, then Offline.
    {
        WifiCore core = makeCore();
        int64_t t = 0;
        driveToOffline(core, t, home);
        WifiResult r = core.reconnect(t);
        CHECK_EQ(r.ok, true);
        CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
        t += kSec;
        r = core.handleEvent(WifiEvent::disconnected(201), t);
        CHECK_EQ(r.notice, WN::RetryScheduled);
        CHECK_EQ(r.attempt, 2);
        t += kWifiRetryDelayUs;
        r = core.poll(t, 0);
        CHECK_ACTIONS(r, AT::ConnectSta);
        t += kSec;
        r = core.handleEvent(WifiEvent::disconnected(201), t);
        CHECK_EQ(r.notice, WN::RetryScheduled);
        CHECK_EQ(r.attempt, 3);
        t += kWifiRetryDelayUs;
        r = core.poll(t, 0);
        CHECK_ACTIONS(r, AT::ConnectSta);
        t += kSec;
        r = core.handleEvent(WifiEvent::disconnected(201), t);
        CHECK_EQ(r.notice, WN::AttemptsExhausted);
        CHECK_EQ(r.attempt, 3);
        CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", false, "",
                   kWifiErrorConnect);
    }
}

void testForgetClearsStateAndConfig()
{
    const WifiCredentials home = creds("HomeNet", "password123");

    // Connected: disconnect + clear config, NotConfigured, empty everything.
    {
        WifiCore core = makeCore();
        int64_t t = 0;
        driveToConnected(core, t, home);
        WifiResult r = core.forget();
        CHECK_EQ(r.ok, true);
        CHECK_EQ(r.notice, WN::CredentialsForgotten);
        CHECK_ACTIONS(r, AT::DisconnectSta, AT::ClearStaConfig);
        CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", false, "", "");
        CHECK_EQ(core.hasStoredCredentials(), false);

        // Stale events after forget are ignored; reconnect is impossible.
        r = core.handleEvent(WifiEvent::gotIp("10.0.0.1"), t + 1);
        CHECK_NO_ACTIONS(r);
        r = core.handleEvent(WifiEvent::disconnected(8), t + 2);
        CHECK_NO_ACTIONS(r);
        r = core.reconnect(t + 3);
        CHECK_EQ(r.ok, false);
        CHECK_EQ(r.notice, WN::ReconnectRejected);
        CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", false, "",
                   kWifiErrorNoCredentials);
        r = core.poll(t + 100 * kSec, 0);
        CHECK_NO_ACTIONS(r);
    }

    // Offline: only ClearStaConfig (no disconnect needed).
    {
        WifiCore core = makeCore();
        int64_t t = 0;
        driveToOffline(core, t, home);
        WifiResult r = core.forget();
        CHECK_EQ(r.notice, WN::CredentialsForgotten);
        CHECK_ACTIONS(r, AT::ClearStaConfig);
        CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", false, "", "");
    }

    // Portal Failed: stop setup services + clear config; attempted SSID gone.
    {
        WifiCore core = makeCore();
        int64_t t = 0;
        driveToSetup(core, t);
        core.handleEvent(WifiEvent::portalConnect("BadNet", "badpass99"), t);
        t += kSec;
        core.handleEvent(WifiEvent::disconnected(202), t);
        CHECK_EQ(core.info().phase, WifiPhase::Failed);
        WifiResult r = core.forget();
        CHECK_EQ(r.notice, WN::CredentialsForgotten);
        CHECK_ACTIONS(r, AT::StopSetupServices, AT::ClearStaConfig);
        CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", false, "", "");
    }

    // Portal Connecting: stop services, disconnect in-flight attempt, clear.
    {
        WifiCore core = makeCore();
        int64_t t = 0;
        driveToSetup(core, t);
        core.handleEvent(WifiEvent::portalConnect("SomeNet", "somepass1"), t);
        t += kSec;
        CHECK_EQ(core.info().phase, WifiPhase::Connecting);
        WifiResult r = core.forget();
        CHECK_EQ(r.notice, WN::CredentialsForgotten);
        CHECK_ACTIONS(r, AT::DisconnectSta, AT::StopSetupServices, AT::ClearStaConfig);
        CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", false, "", "");
        r = core.handleEvent(WifiEvent::gotIp("10.0.0.2"), t + 1);
        CHECK_NO_ACTIONS(r);
        CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", false, "", "");
    }

    // Setup (idle): stop services + clear, no disconnect.
    {
        WifiCore core = makeCore();
        int64_t t = 0;
        driveToSetup(core, t);
        WifiResult r = core.forget();
        CHECK_EQ(r.notice, WN::CredentialsForgotten);
        CHECK_ACTIONS(r, AT::StopSetupServices, AT::ClearStaConfig);
        CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", false, "", "");
    }

    // Adapter-side NVS erase failure: state/credentials stay; error explains.
    {
        WifiCore core = makeCore();
        int64_t t = 0;
        driveToConnected(core, t, home);
        core.noteError(kWifiErrorForgetFailed);
        CHECK_INFO(core.info(), WifiPhase::Connected, "HomeNet", "192.168.1.50", false, "",
                   kWifiErrorForgetFailed);
        CHECK_EQ(core.hasStoredCredentials(), true);
        // Credentials still usable: reconnect works.
        WifiResult r = core.reconnect(t + 1);
        CHECK_EQ(r.ok, true);
        CHECK_ACTIONS(r, AT::DisconnectSta);
    }
}

void testShutdown()
{
    const WifiCredentials home = creds("HomeNet", "password123");

    // Portal active: stop setup services + stop driver, idempotent.
    {
        WifiCore core = makeCore();
        int64_t t = 0;
        driveToOffline(core, t, home);
        driveToSetup(core, t);
        WifiResult r = core.shutdown();
        CHECK_EQ(r.ok, true);
        CHECK_EQ(r.notice, WN::Shutdown);
        CHECK_ACTIONS(r, AT::StopSetupServices, AT::StopWifiDriver);
        CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", false, "", "");
        CHECK_EQ(core.portalActive(), false);

        r = core.shutdown();
        CHECK_NO_ACTIONS(r);
        r = core.poll(t + 100 * kSec, t + 100 * kSec);
        CHECK_NO_ACTIONS(r);
        // Terminal: events and commands do nothing after shutdown.
        r = core.handleEvent(WifiEvent::gotIp("10.0.0.1"), t + 1);
        CHECK_NO_ACTIONS(r);
        r = core.handleEvent(WifiEvent::disconnected(8), t + 2);
        CHECK_NO_ACTIONS(r);
        r = core.handleEvent(WifiEvent::portalConnect("X", "12345678"), t + 3);
        CHECK_NO_ACTIONS(r);
        r = core.startSetup(t + 4);
        CHECK_EQ(r.ok, false);
        CHECK_NO_ACTIONS(r);
        r = core.reconnect(t + 5);
        CHECK_EQ(r.ok, false);
        CHECK_NO_ACTIONS(r);
        r = core.forget();
        CHECK_EQ(r.ok, false);
        CHECK_NO_ACTIONS(r);
        CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", false, "", "");
    }

    // Connected: only stop driver; state falls back to Offline with stored SSID.
    {
        WifiCore core = makeCore();
        int64_t t = 0;
        driveToConnected(core, t, home);
        WifiResult r = core.shutdown();
        CHECK_ACTIONS(r, AT::StopWifiDriver);
        CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", false, "", "");
    }

    // NotConfigured: only stop driver; stays NotConfigured.
    {
        WifiCore core = makeCore();
        core.setApSsid(kApSsid);
        core.boot(0, WifiCredentials{});
        WifiResult r = core.shutdown();
        CHECK_ACTIONS(r, AT::StopWifiDriver);
        CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", false, "", "");
    }

    // Portal Connecting: stop setup services + stop driver (driver stop tears
    // down the in-flight attempt; no separate DisconnectSta needed).
    {
        WifiCore core = makeCore();
        int64_t t = 0;
        driveToSetup(core, t);
        core.handleEvent(WifiEvent::portalConnect("SomeNet", "somepass1"), t);
        t += kSec;
        WifiResult r = core.shutdown();
        CHECK_ACTIONS(r, AT::StopSetupServices, AT::StopWifiDriver);
        CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", false, "", "");
    }
}

// ---------------------------------------------------------------------------
// Post-connected drop auto-reconnect
// ---------------------------------------------------------------------------

void testPostConnectedDropReconnectThreeAttempts()
{
    WifiCore core = makeCore();
    const WifiCredentials home = creds("HomeNet", "password123");
    int64_t t = 0;
    driveToConnected(core, t, home, "192.168.1.50");

    // Link drops: attempt 1 starts immediately, IP cleared, stored SSID kept.
    WifiResult r = core.handleEvent(WifiEvent::disconnected(200), t);
    CHECK_EQ(r.notice, WN::StaDropped);
    CHECK_EQ(r.attempt, 1);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
    const WifiAction *apply = actionOf(r, AT::ApplyStaConfig);
    CHECK(apply != nullptr && apply->creds == home);
    CHECK_EQ(core.attemptNumber(), 1);
    CHECK_INFO(core.info(), WifiPhase::Connecting, "HomeNet", "", false, "", "");

    // Attempt 1 fails -> retry 2 after delay.
    t += kSec;
    r = core.handleEvent(WifiEvent::disconnected(200), t);
    CHECK_EQ(r.notice, WN::RetryScheduled);
    CHECK_EQ(r.attempt, 2);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(core.info(), WifiPhase::Connecting, "HomeNet", "", false, "", "");
    // Duplicate disconnect during the retry delay does not burn attempt 3.
    r = core.handleEvent(WifiEvent::disconnected(200), t + 1);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(core.attemptNumber(), 2);
    t += kWifiRetryDelayUs;
    r = core.poll(t, 0);
    CHECK_ACTIONS(r, AT::ConnectSta);

    // Attempt 2 fails -> retry 3.
    t += kSec;
    r = core.handleEvent(WifiEvent::disconnected(200), t);
    CHECK_EQ(r.notice, WN::RetryScheduled);
    CHECK_EQ(r.attempt, 3);
    t += kWifiRetryDelayUs;
    r = core.poll(t, 0);
    CHECK_ACTIONS(r, AT::ConnectSta);

    // Attempt 3 fails -> Offline after 3 attempts, no IP, stored SSID retained.
    t += kSec;
    r = core.handleEvent(WifiEvent::disconnected(200), t);
    CHECK_EQ(r.notice, WN::AttemptsExhausted);
    CHECK_EQ(r.attempt, 3);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(core.attemptNumber(), 0);
    CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", false, "",
               kWifiErrorConnect);

    // No further auto-reconnect.
    r = core.poll(t + 100 * kSec, t + 100 * kSec);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", false, "",
               kWifiErrorConnect);
}

void testPostConnectedDropRecoversAndResetsAttempts()
{
    WifiCore core = makeCore();
    const WifiCredentials home = creds("HomeNet", "password123");
    int64_t t = 0;
    driveToConnected(core, t, home, "192.168.1.50");

    // Drop -> attempt 1 fails -> retry attempt 2 -> GOT_IP recovers.
    WifiResult r = core.handleEvent(WifiEvent::disconnected(200), t);
    CHECK_EQ(r.notice, WN::StaDropped);
    t += kSec;
    r = core.handleEvent(WifiEvent::disconnected(200), t);
    CHECK_EQ(r.notice, WN::RetryScheduled);
    t += kWifiRetryDelayUs;
    r = core.poll(t, 0);
    CHECK_ACTIONS(r, AT::ConnectSta);
    t += kSec;
    r = core.handleEvent(WifiEvent::gotIp("192.168.1.77"), t);
    CHECK_EQ(r.notice, WN::StaConnected);
    CHECK_INFO(core.info(), WifiPhase::Connected, "HomeNet", "192.168.1.77", false, "", "");
    CHECK_EQ(core.attemptNumber(), 0);

    // A later drop starts a fresh episode at attempt 1 of 3.
    t += kSec;
    r = core.handleEvent(WifiEvent::disconnected(8), t);
    CHECK_EQ(r.notice, WN::StaDropped);
    CHECK_EQ(r.attempt, 1);
    CHECK_EQ(core.attemptNumber(), 1);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
    CHECK_INFO(core.info(), WifiPhase::Connecting, "HomeNet", "", false, "", "");
}

void testApplyConfigFailureReappliesOnRetry()
{
    // A synchronous esp_wifi_set_config() failure must not be merged with a
    // connect failure: retry 2/3 must re-send ApplyStaConfig before ConnectSta,
    // while a plain connect failure only re-sends ConnectSta.
    WifiCore core = makeCore();
    const WifiCredentials home = creds("HomeNet", "password123");
    int64_t t = 10 * kSec;
    WifiResult r = core.boot(t, home);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
    CHECK_EQ(core.attemptNumber(), 1);

    t += kSec;
    r = core.onConnectActionFailed(t, true);
    CHECK_EQ(r.notice, WN::RetryScheduled);
    CHECK_EQ(r.attempt, 2);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(core.info(), WifiPhase::Connecting, "HomeNet", "", false, "", "");

    t += kWifiRetryDelayUs;
    r = core.poll(t, 0);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
    CHECK_EQ(r.attempt, 2);
    const WifiAction *apply = actionOf(r, AT::ApplyStaConfig);
    CHECK(apply != nullptr && apply->creds == home);

    // A connect-request failure (config already applied) only sends ConnectSta.
    t += kSec;
    r = core.onConnectActionFailed(t, false);
    CHECK_EQ(r.notice, WN::RetryScheduled);
    CHECK_EQ(r.attempt, 3);
    t += kWifiRetryDelayUs;
    r = core.poll(t, 0);
    CHECK_ACTIONS(r, AT::ConnectSta);
    CHECK_EQ(r.attempt, 3);

    // Third config failure exhausts attempts.
    t += kSec;
    r = core.onConnectActionFailed(t, true);
    CHECK_EQ(r.notice, WN::AttemptsExhausted);
    CHECK_EQ(r.attempt, 3);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(core.attemptNumber(), 0);
    CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", false, "",
               kWifiErrorConnect);

    // Portal: a synchronous config failure goes to Failed with the portal kept
    // and no automatic retry loop; a new /connect re-applies its own config.
    WifiCore portal = makeCore();
    int64_t pt = 20 * kSec;
    driveToSetup(portal, pt);
    r = portal.handleEvent(WifiEvent::portalConnect("OldNet", "oldpass123"), pt);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
    r = portal.onConnectActionFailed(pt, true);
    CHECK_EQ(r.notice, WN::PortalAttemptFailed);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(portal.info(), WifiPhase::Failed, "OldNet", "", true, kApSsid,
               kWifiErrorConnect);
    r = portal.poll(pt + 100 * kSec, pt + 100 * kSec);
    CHECK_NO_ACTIONS(r);
    r = portal.handleEvent(WifiEvent::portalConnect("NewNet", "newpass123"), pt + 101 * kSec);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
    apply = actionOf(r, AT::ApplyStaConfig);
    CHECK(apply != nullptr && apply->creds == creds("NewNet", "newpass123"));
}

void testStaleDriverEventsRejectedByGeneration()
{
    // Late GOT_IP from a failed portal attempt must not be accepted for a newer
    // attempt: driver events carry the connect generation stamped at enqueue.
    WifiCore core = makeCore();
    int64_t t = 0;
    driveToSetup(core, t);
    WifiResult r = core.handleEvent(WifiEvent::portalConnect("OldNet", "oldpass123"), t);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
    const uint32_t old_gen = core.connectGeneration();
    CHECK(old_gen != 0);

    WifiEvent disc = WifiEvent::disconnected(202);
    disc.generation = old_gen;
    r = core.handleEvent(disc, t + kSec);
    CHECK_EQ(r.notice, WN::PortalAttemptFailed);
    CHECK_INFO(core.info(), WifiPhase::Failed, "OldNet", "", true, kApSsid,
               kWifiErrorConnect);

    r = core.handleEvent(WifiEvent::portalConnect("NewNet", "newpass123"), t + 2 * kSec);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
    const uint32_t new_gen = core.connectGeneration();
    CHECK(new_gen != old_gen);
    CHECK_EQ(core.info().phase, WifiPhase::Connecting);

    WifiEvent old_ip = WifiEvent::gotIp("10.0.0.9");
    old_ip.generation = old_gen;
    r = core.handleEvent(old_ip, t + 3 * kSec);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(core.info().phase, WifiPhase::Connecting);
    CHECK_EQ(core.info().ip, std::string(""));

    WifiEvent new_ip = WifiEvent::gotIp("10.0.0.10");
    new_ip.generation = new_gen;
    r = core.handleEvent(new_ip, t + 4 * kSec);
    CHECK_ACTIONS(r, AT::SaveCredentials);
    const WifiAction *save = actionOf(r, AT::SaveCredentials);
    CHECK(save != nullptr && save->creds == creds("NewNet", "newpass123"));

    // Reconnect ack: duplicate disconnect from the old association is ignored
    // after the ack already started attempt 1 with a new generation.
    WifiCore rc = makeCore();
    const WifiCredentials home = creds("HomeNet", "password123");
    int64_t rt = 0;
    driveToConnected(rc, rt, home, "192.168.1.50");
    const uint32_t gen_before = rc.connectGeneration();
    r = rc.reconnect(rt);
    CHECK_ACTIONS(r, AT::DisconnectSta);
    CHECK_EQ(rc.info().phase, WifiPhase::Connecting);

    WifiEvent ack = WifiEvent::disconnected(200);
    ack.generation = gen_before;
    r = rc.handleEvent(ack, rt + kSec);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
    CHECK_EQ(rc.attemptNumber(), 1);
    CHECK_EQ(rc.connectGeneration(), gen_before + 1);

    WifiEvent dup = WifiEvent::disconnected(200);
    dup.generation = gen_before;
    r = rc.handleEvent(dup, rt + kSec + 1000);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(rc.attemptNumber(), 1);
    CHECK_EQ(rc.info().phase, WifiPhase::Connecting);

    WifiEvent ip = WifiEvent::gotIp("192.168.1.99");
    ip.generation = rc.connectGeneration();
    r = rc.handleEvent(ip, rt + 3 * kSec);
    CHECK_EQ(r.notice, WN::StaConnected);
    CHECK_INFO(rc.info(), WifiPhase::Connected, "HomeNet", "192.168.1.99", false, "", "");
}

}  // namespace

int main()
{
    testBootStoredAttemptsToOffline();
    testBootConnectTimeoutsToOffline();
    testBootWithoutCredentials();
    testPortalStartCancelFromNotConfigured();
    testPortalStartCancelWithStoredAndConnected();
    testSetupInactivityTimeout();
    testSetupHardCapTimeout();
    testPortalConnectFailureKeepsPortal();
    testPortalConnectFailureRestoresStored();
    testPortalConnectSuccessSavesAndTearsDown();
    testPortalConnectReplacesStoredCredentials();
    testSaveFailureKeepsPortalAndDoesNotCommit();
    testSaveFailureCancelRestoresOldStored();
    testPortalSaveFailureWithoutStored();
    testCancelVsGotIpRace();
    testStaleEventsInEveryPhase();
    testSetupStartFailureRollback();
    testReconnectFromOfflineAndConnected();
    testForgetClearsStateAndConfig();
    testShutdown();
    testPostConnectedDropReconnectThreeAttempts();
    testPostConnectedDropRecoversAndResetsAttempts();
    testApplyConfigFailureReappliesOnRetry();
    testStaleDriverEventsRejectedByGeneration();

    if (g_failures == 0) {
        std::printf("PASS test_wifi_core (%d checks)\n", g_checks);
        return 0;
    }
    std::printf("FAILED test_wifi_core: %d/%d checks failed\n", g_failures, g_checks);
    return 1;
}
