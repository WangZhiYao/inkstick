// Host tests for the pure WiFi/BLE provisioning state machine (wifi_core.cpp).
//
// The core is driven with explicit timestamps and synchronous action results
// (SaveCredentials -> onSaveResult). No ESP-IDF dependencies.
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
constexpr char kBleName[] = "INKSTICK-99151C";
constexpr char kPin[] = "042317";
constexpr char kToken[] =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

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
               const std::string &ip, const std::string &error, const std::string &pin,
               const char *file, int line)
{
    ++g_checks;
    const bool ok = info.phase == phase && info.ssid == ssid && info.ip == ip &&
                    info.error == error && info.pin == pin && info.ble_name == kBleName;
    if (!ok) {
        ++g_failures;
        std::printf("FAIL %s:%d: unexpected WifiInfo\n", file, line);
        std::printf("  got:  phase=%s ssid=%s ip=%s error=%s pin=%s ble_name=%s\n",
                    wifi_phase_name(info.phase), show(info.ssid).c_str(),
                    show(info.ip).c_str(), show(info.error).c_str(), show(info.pin).c_str(),
                    show(info.ble_name).c_str());
        std::printf("  want: phase=%s ssid=%s ip=%s error=%s pin=%s ble_name=%s\n",
                    wifi_phase_name(phase), show(ssid).c_str(), show(ip).c_str(),
                    show(error).c_str(), show(pin).c_str(), show(kBleName).c_str());
    }
}

#define CHECK_INFO(info, phase, ssid, ip, error, pin) \
    checkInfo((info), (phase), (ssid), (ip), (error), (pin), __FILE__, __LINE__)

WifiCore makeCore()
{
    WifiCore core;
    core.setBleName(kBleName);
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
    r = core.poll(t);
    CHECK_ACTIONS(r, AT::ConnectSta);
    t += kSec;
    r = core.handleEvent(WifiEvent::disconnected(201), t);
    CHECK_EQ(r.notice, WN::RetryScheduled);
    t += kWifiRetryDelayUs;
    r = core.poll(t);
    CHECK_ACTIONS(r, AT::ConnectSta);
    t += kSec;
    r = core.handleEvent(WifiEvent::disconnected(201), t);
    CHECK_EQ(r.notice, WN::AttemptsExhausted);
    t += kSec;
    CHECK_EQ(core.info().phase, WifiPhase::Offline);
}

// Boot with stored credentials and get an IP -> Connected.
void driveToConnected(WifiCore &core, int64_t &t, const WifiCredentials &c)
{
    WifiResult r = core.boot(t, c);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
    t += kSec;
    WifiEvent got = WifiEvent::gotIp("192.168.1.42");
    got.generation = core.connectGeneration();
    r = core.handleEvent(got, t);
    CHECK_EQ(r.notice, WN::StaConnected);
    CHECK_EQ(core.info().phase, WifiPhase::Connected);
}

// Start BLE and submit credentials -> BleConnecting.
void driveToBleConnecting(WifiCore &core, int64_t &t, bool external_power,
                          const std::string &ssid, const std::string &pass)
{
    WifiResult r = core.startBleSetup(t, external_power, kPin);
    CHECK_EQ(r.notice, WN::BleStarted);
    CHECK_ACTIONS(r, AT::StartBleServices);
    t += kSec;
    r = core.handleEvent(WifiEvent::bleCredReceived(ssid, pass), t);
    CHECK_EQ(r.notice, WN::BleCredsAccepted);
    CHECK_EQ(core.info().phase, WifiPhase::BleConnecting);
}

// BLE start -> creds -> BleConnected -> save success -> Connected (BLE kept).
void driveToBleConnected(WifiCore &core, int64_t &t, bool external_power,
                         const WifiCredentials &c, const std::string &ip,
                         const std::string &token)
{
    driveToBleConnecting(core, t, external_power, c.ssid, c.password);
    t += kSec;
    WifiResult r = core.handleEvent(WifiEvent::bleConnected(ip, token), t);
    const WifiAction *save = actionOf(r, AT::SaveCredentials);
    CHECK(save != nullptr);
    if (save != nullptr) {
        CHECK_EQ(save->creds.ssid, c.ssid);
        CHECK_EQ(save->creds.password, c.password);
        CHECK_EQ(save->token, token);
    }
    CHECK_EQ(r.notice, WN::None);
    t += 1000;
    r = core.onSaveResult(true, t);
    CHECK_EQ(r.notice, WN::StaConnected);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(core.info().phase, WifiPhase::Connected);
    CHECK_EQ(core.info().ip, ip);
}

// ---------------------------------------------------------------------------
// Regression: plain STA boot / retry / timeouts / initial failure
// ---------------------------------------------------------------------------

void testBootStoredAttemptsToOffline()
{
    WifiCore core = makeCore();
    int64_t t = 0;
    const WifiCredentials c = creds("HomeNet", "secret123");

    WifiResult r = core.boot(t, c);
    CHECK(r.ok);
    CHECK_EQ(r.notice, WN::None);
    CHECK_EQ(r.attempt, 1);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
    const WifiAction *apply = actionOf(r, AT::ApplyStaConfig);
    CHECK(apply != nullptr && apply->creds == c);
    CHECK_EQ(core.connectGeneration(), static_cast<uint32_t>(2));
    CHECK_INFO(core.info(), WifiPhase::Connecting, "HomeNet", "", "", "");

    // Attempt 1 fails -> retry 2 scheduled, then started after backoff.
    t += kSec;
    r = core.handleEvent(WifiEvent::disconnected(201), t);
    CHECK_EQ(r.notice, WN::RetryScheduled);
    CHECK_EQ(r.attempt, 2);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(core.attemptNumber(), 2);
    CHECK_EQ(core.connectGeneration(), static_cast<uint32_t>(2));

    t += kWifiRetryDelayUs - 1;
    r = core.poll(t);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(r.notice, WN::None);
    t += 1;
    r = core.poll(t);
    CHECK_EQ(r.notice, WN::None);
    CHECK_EQ(r.attempt, 2);
    CHECK_ACTIONS(r, AT::ConnectSta);
    CHECK_EQ(core.connectGeneration(), static_cast<uint32_t>(3));
    CHECK_INFO(core.info(), WifiPhase::Connecting, "HomeNet", "", "", "");

    // Attempt 2 fails -> retry 3.
    t += kSec;
    r = core.handleEvent(WifiEvent::disconnected(201), t);
    CHECK_EQ(r.notice, WN::RetryScheduled);
    CHECK_EQ(r.attempt, 3);
    t += kWifiRetryDelayUs;
    r = core.poll(t);
    CHECK_ACTIONS(r, AT::ConnectSta);
    CHECK_EQ(core.connectGeneration(), static_cast<uint32_t>(4));

    // Attempt 3 fails -> exhausted, Offline with CONNECT error; no auto retry.
    t += kSec;
    r = core.handleEvent(WifiEvent::disconnected(201), t);
    CHECK_EQ(r.notice, WN::AttemptsExhausted);
    CHECK_EQ(r.attempt, 3);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(core.attemptNumber(), 0);
    CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", kWifiErrorConnect, "");
    t += 60 * kSec;
    r = core.poll(t);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(r.notice, WN::None);
    CHECK_EQ(core.info().phase, WifiPhase::Offline);
}

void testBootConnectTimeoutsToOffline()
{
    WifiCore core = makeCore();
    int64_t t = 0;
    const WifiCredentials c = creds("HomeNet", "secret123");

    WifiResult r = core.boot(t, c);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);

    t = kWifiConnectTimeoutUs - 1;
    r = core.poll(t);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(r.notice, WN::None);

    t = kWifiConnectTimeoutUs;
    r = core.poll(t);
    CHECK_EQ(r.notice, WN::ConnectTimeout);
    CHECK_EQ(r.attempt, 2);
    CHECK_ACTIONS(r, AT::DisconnectSta);
    t += kWifiRetryDelayUs;
    r = core.poll(t);
    CHECK_ACTIONS(r, AT::ConnectSta);
    CHECK_EQ(r.attempt, 2);
    CHECK_EQ(core.attemptNumber(), 2);

    t += kWifiConnectTimeoutUs;
    r = core.poll(t);
    CHECK_EQ(r.notice, WN::ConnectTimeout);
    CHECK_EQ(r.attempt, 3);
    CHECK_ACTIONS(r, AT::DisconnectSta);
    t += kWifiRetryDelayUs;
    r = core.poll(t);
    CHECK_ACTIONS(r, AT::ConnectSta);
    CHECK_EQ(core.attemptNumber(), 3);

    t += kWifiConnectTimeoutUs;
    r = core.poll(t);
    CHECK_EQ(r.notice, WN::ConnectTimeout);
    CHECK_EQ(r.attempt, 3);
    CHECK_ACTIONS(r, AT::DisconnectSta);
    CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", kWifiErrorConnect, "");
    CHECK_EQ(core.attemptNumber(), 0);
    CHECK_NO_ACTIONS(core.poll(t + 60 * kSec));
}

void testBootWithoutCredentialsAndInitFailed()
{
    WifiCore core = makeCore();
    WifiResult r = core.boot(0, WifiCredentials{});
    CHECK(r.ok);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", "", "");
    CHECK(!core.hasStoredCredentials());

    r = core.initFailed(creds("Stored", "password1"));
    CHECK(!r.ok);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(core.info(), WifiPhase::Offline, "Stored", "", kWifiErrorSetup, "");
    CHECK(core.hasStoredCredentials());

    r = core.initFailed(WifiCredentials{});
    CHECK(!r.ok);
    CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", kWifiErrorSetup, "");

    core.noteError("CUSTOM ERROR");
    CHECK_EQ(core.info().error, std::string("CUSTOM ERROR"));
    CHECK_EQ(core.info().phase, WifiPhase::NotConfigured);
}

void testApplyConfigFailureReappliesOnRetry()
{
    WifiCore core = makeCore();
    int64_t t = 0;
    const WifiCredentials c = creds("HomeNet", "secret123");

    core.boot(t, c);
    t += kSec;
    WifiResult r = core.onConnectActionFailed(t, true);
    CHECK_EQ(r.notice, WN::RetryScheduled);
    CHECK_EQ(r.attempt, 2);
    CHECK_NO_ACTIONS(r);
    t += kWifiRetryDelayUs;
    r = core.poll(t);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
    CHECK(actionOf(r, AT::ApplyStaConfig) != nullptr &&
          actionOf(r, AT::ApplyStaConfig)->creds == c);

    t += kSec;
    r = core.onConnectActionFailed(t, false);
    CHECK_EQ(r.notice, WN::RetryScheduled);
    t += kWifiRetryDelayUs;
    r = core.poll(t);
    CHECK_ACTIONS(r, AT::ConnectSta);

    t += kSec;
    r = core.onConnectActionFailed(t, false);
    CHECK_EQ(r.notice, WN::AttemptsExhausted);
    CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", kWifiErrorConnect, "");

    // Not in flight any more: ignored.
    r = core.onConnectActionFailed(t, false);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(r.notice, WN::None);
}

// ---------------------------------------------------------------------------
// BLE session commands
// ---------------------------------------------------------------------------

void testBleStartRejectionsAndIdempotency()
{
    // Allowed from NotConfigured; idempotent while the session is active.
    WifiCore core = makeCore();
    int64_t t = 0;
    WifiResult r = core.startBleSetup(t, false, kPin);
    CHECK(r.ok);
    CHECK_EQ(r.notice, WN::BleStarted);
    CHECK_ACTIONS(r, AT::StartBleServices);
    CHECK(core.bleActive());
    CHECK_INFO(core.info(), WifiPhase::BleSetup, "", "", "", kPin);

    // Idempotent: no new actions/notice and no activity/timer reset.
    t = 100 * kSec;
    r = core.startBleSetup(t, false, "999999");
    CHECK(r.ok);
    CHECK_EQ(r.notice, WN::None);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(core.info().pin, std::string(kPin));
    // The idle deadline still runs from the original start (t=0).
    r = core.poll(kBleIdleTimeoutUs);
    CHECK_EQ(r.notice, WN::BleIdleTimeout);
    CHECK_ACTIONS(r, AT::StopBleServices);
    CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", "", "");
    CHECK(!core.bleActive());

    // Allowed from Offline (stored credentials exist).
    WifiCore offline = makeCore();
    int64_t ot = 0;
    driveToOffline(offline, ot, creds("HomeNet", "secret123"));
    r = offline.startBleSetup(ot, true, kPin);
    CHECK(r.ok);
    CHECK_EQ(r.notice, WN::BleStarted);
    CHECK_EQ(offline.info().phase, WifiPhase::BleSetup);
    CHECK_EQ(offline.info().ssid, std::string(""));
    CHECK_EQ(offline.info().error, std::string(""));

    // Rejected from Connecting: CONNECT IN PROGRESS, no state change.
    WifiCore connecting = makeCore();
    int64_t ct = 0;
    connecting.boot(ct, creds("HomeNet", "secret123"));
    r = connecting.startBleSetup(ct, false, kPin);
    CHECK(!r.ok);
    CHECK_EQ(r.notice, WN::BleStartRejected);
    CHECK_NO_ACTIONS(r);
    CHECK(!connecting.bleActive());
    CHECK_INFO(connecting.info(), WifiPhase::Connecting, "HomeNet", "", kWifiErrorBusy, "");

    // Rejected from Connected: FORGET WIFI FIRST.
    WifiCore connected = makeCore();
    int64_t nt = 0;
    driveToConnected(connected, nt, creds("HomeNet", "secret123"));
    r = connected.startBleSetup(nt, false, kPin);
    CHECK(!r.ok);
    CHECK_EQ(r.notice, WN::BleStartRejected);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(connected.info(), WifiPhase::Connected, "HomeNet", "192.168.1.42",
               kWifiErrorForgetFirst, "");

    // Rejected while Connected in the token-grace tail: the session stays up.
    WifiCore grace = makeCore();
    int64_t gt = 0;
    driveToBleConnected(grace, gt, false, creds("NewNet", "newpass1"), "10.0.0.5", kToken);
    r = grace.startBleSetup(gt, false, kPin);
    CHECK(!r.ok);
    CHECK_EQ(r.notice, WN::BleStartRejected);
    CHECK_NO_ACTIONS(r);
    CHECK(grace.bleActive());
    CHECK_INFO(grace.info(), WifiPhase::Connected, "NewNet", "10.0.0.5",
               kWifiErrorForgetFirst, kPin);

    // Idempotent in BleFailed (session + PIN kept for retry).
    WifiCore failed = makeCore();
    int64_t ft = 0;
    driveToBleConnecting(failed, ft, false, "NewNet", "newpass1");
    ft += kSec;
    failed.handleEvent(WifiEvent::bleCredFailed(), ft);
    CHECK_EQ(failed.info().phase, WifiPhase::BleFailed);
    r = failed.startBleSetup(ft, false, "111111");
    CHECK(r.ok);
    CHECK_EQ(r.notice, WN::None);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(failed.info().pin, std::string(kPin));
    CHECK_EQ(failed.info().phase, WifiPhase::BleFailed);
}

void testBleStartFailureRollback()
{
    // With stored credentials -> Offline + SETUP FAILED.
    WifiCore core = makeCore();
    int64_t t = 0;
    const WifiCredentials c = creds("HomeNet", "secret123");
    driveToOffline(core, t, c);
    WifiResult r = core.startBleSetup(t, false, kPin);
    CHECK_EQ(r.notice, WN::BleStarted);
    r = core.onBleStartFailed();
    CHECK(!r.ok);
    CHECK_EQ(r.notice, WN::BleStartFailed);
    CHECK_ACTIONS(r, AT::StopBleServices);
    CHECK(!core.bleActive());
    CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", kWifiErrorSetup, "");
    CHECK(core.hasStoredCredentials());

    // Without stored credentials -> NotConfigured.
    WifiCore fresh = makeCore();
    fresh.startBleSetup(0, false, kPin);
    r = fresh.onBleStartFailed();
    CHECK(!r.ok);
    CHECK_ACTIONS(r, AT::StopBleServices);
    CHECK_INFO(fresh.info(), WifiPhase::NotConfigured, "", "", kWifiErrorSetup, "");

    // No active session: no-op failure.
    r = fresh.onBleStartFailed();
    CHECK(!r.ok);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(r.notice, WN::None);
}

void testBleCancelSetup()
{
    // From BleSetup (NotConfigured): stop BLE only.
    WifiCore core = makeCore();
    int64_t t = 0;
    core.startBleSetup(t, false, kPin);
    t += kSec;
    WifiResult r = core.cancelSetup();
    CHECK(r.ok);
    CHECK_EQ(r.notice, WN::BleCancelled);
    CHECK_ACTIONS(r, AT::StopBleServices);
    CHECK(!core.bleActive());
    CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", "", "");

    // From BleSetup (stored): back to Offline with the stored SSID.
    WifiCore stored = makeCore();
    int64_t st = 0;
    driveToOffline(stored, st, creds("HomeNet", "secret123"));
    stored.startBleSetup(st, false, kPin);
    r = stored.cancelSetup();
    CHECK_EQ(r.notice, WN::BleCancelled);
    CHECK_ACTIONS(r, AT::StopBleServices);
    CHECK_INFO(stored.info(), WifiPhase::Offline, "HomeNet", "", "", "");
    CHECK(stored.hasStoredCredentials());

    // From BleConnecting: stop BLE, then disconnect the in-flight STA.
    WifiCore connecting = makeCore();
    int64_t ct = 0;
    driveToBleConnecting(connecting, ct, false, "NewNet", "newpass1");
    r = connecting.cancelSetup();
    CHECK_EQ(r.notice, WN::BleCancelled);
    CHECK_ACTIONS(r, AT::StopBleServices, AT::DisconnectSta);
    CHECK_INFO(connecting.info(), WifiPhase::NotConfigured, "", "", "", "");
    CHECK(!connecting.bleActive());

    // From BleFailed: only stop BLE (no connect in flight).
    WifiCore failed = makeCore();
    int64_t ft = 0;
    driveToBleConnecting(failed, ft, false, "NewNet", "newpass1");
    failed.handleEvent(WifiEvent::bleCredFailed(), ft + kSec);
    CHECK_EQ(failed.info().phase, WifiPhase::BleFailed);
    r = failed.cancelSetup();
    CHECK_EQ(r.notice, WN::BleCancelled);
    CHECK_ACTIONS(r, AT::StopBleServices);
    CHECK_INFO(failed.info(), WifiPhase::NotConfigured, "", "", "", "");
    CHECK_EQ(failed.info().error, std::string(""));

    // Connected (token grace): safe no-op, session stays up.
    WifiCore grace = makeCore();
    int64_t gt = 0;
    driveToBleConnected(grace, gt, false, creds("NewNet", "newpass1"), "10.0.0.5", kToken);
    r = grace.cancelSetup();
    CHECK(r.ok);
    CHECK_EQ(r.notice, WN::CancelIgnoredConnected);
    CHECK_NO_ACTIONS(r);
    CHECK(grace.bleActive());
    CHECK_INFO(grace.info(), WifiPhase::Connected, "NewNet", "10.0.0.5", "", kPin);

    // No BLE session: must not disturb plain Connecting / Offline states.
    WifiCore plain = makeCore();
    int64_t pt = 0;
    plain.boot(pt, creds("HomeNet", "secret123"));
    pt += kSec;
    plain.handleEvent(WifiEvent::disconnected(201), pt);
    // retry_pending in Connecting; cancelSetup is a no-op.
    r = plain.cancelSetup();
    CHECK(r.ok);
    CHECK_EQ(r.notice, WN::None);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(plain.info().phase, WifiPhase::Connecting);
    CHECK_EQ(plain.attemptNumber(), 2);

    WifiCore offline = makeCore();
    int64_t ot = 0;
    driveToOffline(offline, ot, creds("HomeNet", "secret123"));
    r = offline.cancelSetup();
    CHECK(r.ok);
    CHECK_EQ(r.notice, WN::None);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(offline.info(), WifiPhase::Offline, "HomeNet", "", kWifiErrorConnect, "");
}

// ---------------------------------------------------------------------------
// BLE provisioning events
// ---------------------------------------------------------------------------

void testBleCredReceived()
{
    WifiCore core = makeCore();
    int64_t t = 0;
    core.startBleSetup(t, false, kPin);
    t += kSec;
    WifiResult r = core.handleEvent(WifiEvent::bleCredReceived("HomeNet", "secret123"), t);
    CHECK_EQ(r.notice, WN::BleCredsAccepted);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(core.info(), WifiPhase::BleConnecting, "HomeNet", "", "", kPin);
    CHECK_EQ(core.connectGeneration(), static_cast<uint32_t>(1));

    // Empty SSID is ignored.
    r = core.handleEvent(WifiEvent::bleCredReceived("", "secret123"), t);
    CHECK_EQ(r.notice, WN::BleCredsIgnored);
    CHECK_EQ(core.info().phase, WifiPhase::BleConnecting);
    CHECK_EQ(core.info().ssid, std::string("HomeNet"));

    // Retry after failure: accepted again in the same session.
    t += kSec;
    r = core.handleEvent(WifiEvent::bleCredFailed(), t);
    CHECK_EQ(r.notice, WN::BleCredFailed);
    CHECK_EQ(core.info().phase, WifiPhase::BleFailed);
    CHECK_INFO(core.info(), WifiPhase::BleFailed, "", "", kWifiErrorConnect, kPin);
    t += kSec;
    r = core.handleEvent(WifiEvent::bleCredReceived("OtherNet", "otherpass"), t);
    CHECK_EQ(r.notice, WN::BleCredsAccepted);
    CHECK_INFO(core.info(), WifiPhase::BleConnecting, "OtherNet", "", "", kPin);

    // Once Connected (token grace), new credentials are ignored.
    WifiCore grace = makeCore();
    int64_t gt = 0;
    driveToBleConnected(grace, gt, false, creds("NewNet", "newpass1"), "10.0.0.5", kToken);
    r = grace.handleEvent(WifiEvent::bleCredReceived("Evil", "evilpass"), gt);
    CHECK_EQ(r.notice, WN::BleCredsIgnored);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(grace.info().phase, WifiPhase::Connected);
    CHECK_EQ(grace.info().ssid, std::string("NewNet"));

    // No active BLE session: ignored with explicit notice.
    WifiCore idle = makeCore();
    r = idle.handleEvent(WifiEvent::bleCredReceived("HomeNet", "secret123"), 0);
    CHECK_EQ(r.notice, WN::BleCredsIgnored);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(idle.info(), WifiPhase::NotConfigured, "", "", "", "");
}

void testBleCredFailed()
{
    WifiCore core = makeCore();
    int64_t t = 0;
    driveToBleConnecting(core, t, false, "HomeNet", "secret123");
    t += kSec;
    WifiResult r = core.handleEvent(WifiEvent::bleCredFailed(), t);
    CHECK_EQ(r.notice, WN::BleCredFailed);
    CHECK_ACTIONS(r, AT::ResetBleProvisioningState);
    CHECK_INFO(core.info(), WifiPhase::BleFailed, "", "", kWifiErrorConnect, kPin);
    CHECK(core.bleActive());

    // Accepted even from BleSetup (invalid credentials filtered by adapter).
    WifiCore setup = makeCore();
    int64_t st = 0;
    setup.startBleSetup(st, false, kPin);
    r = setup.handleEvent(WifiEvent::bleCredFailed(), st + kSec);
    CHECK_EQ(r.notice, WN::BleCredFailed);
    CHECK_ACTIONS(r, AT::ResetBleProvisioningState);
    CHECK_INFO(setup.info(), WifiPhase::BleFailed, "", "", kWifiErrorConnect, kPin);

    // Ignored in Connected token grace.
    WifiCore grace = makeCore();
    int64_t gt = 0;
    driveToBleConnected(grace, gt, false, creds("NewNet", "newpass1"), "10.0.0.5", kToken);
    r = grace.handleEvent(WifiEvent::bleCredFailed(), gt);
    CHECK_EQ(r.notice, WN::None);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(grace.info().phase, WifiPhase::Connected);
    CHECK_EQ(grace.info().error, std::string(""));

    // Ignored while BLE is inactive.
    WifiCore idle = makeCore();
    r = idle.handleEvent(WifiEvent::bleCredFailed(), 0);
    CHECK_EQ(r.notice, WN::None);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(idle.info(), WifiPhase::NotConfigured, "", "", "", "");
}

void testBleConnectedSaveAndTokenGrace()
{
    // 30 s token timeout: stop BLE, stay Connected.
    WifiCore timeout = makeCore();
    int64_t t = 0;
    const WifiCredentials c = creds("HomeNet", "secret123");
    driveToBleConnecting(timeout, t, false, c.ssid, c.password);
    const uint32_t gen_before = timeout.connectGeneration();
    t += kSec;
    WifiResult r = timeout.handleEvent(WifiEvent::bleConnected("192.168.1.42", kToken), t);
    CHECK_EQ(r.notice, WN::None);
    const WifiAction *save = actionOf(r, AT::SaveCredentials);
    CHECK(save != nullptr);
    if (save != nullptr) {
        CHECK(save->creds == c);
        CHECK_EQ(save->token, std::string(kToken));
    }
    // Duplicate BleConnected while the save is pending is ignored.
    WifiResult dup = timeout.handleEvent(WifiEvent::bleConnected("1.2.3.4", kToken), t);
    CHECK_NO_ACTIONS(dup);
    // IP is not exposed while saving.
    CHECK_INFO(timeout.info(), WifiPhase::BleConnecting, "HomeNet", "", "", kPin);
    t += 1000;
    r = timeout.onSaveResult(true, t);
    CHECK_EQ(r.notice, WN::StaConnected);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(timeout.connectGeneration(), gen_before + 1);
    CHECK_INFO(timeout.info(), WifiPhase::Connected, "HomeNet", "192.168.1.42", "", kPin);
    CHECK(timeout.bleActive());
    CHECK(timeout.hasStoredCredentials());

    // An online RECONNECT during the token-grace tail is rejected with a busy
    // error; it must be cleared when BLE stops (no stale error on Connected).
    r = timeout.reconnect(t);
    CHECK(!r.ok);
    CHECK_EQ(r.notice, WN::ReconnectRejected);
    CHECK_EQ(timeout.info().error, std::string(kWifiErrorBusy));

    // 30 s without token: still Connected, BLE stops, PIN cleared.
    t += kBleTokenTimeoutUs - 1;
    r = timeout.poll(t);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(r.notice, WN::None);
    CHECK(timeout.bleActive());
    t += 1;
    r = timeout.poll(t);
    CHECK_EQ(r.notice, WN::BleTokenTimeout);
    CHECK_ACTIONS(r, AT::StopBleServices);
    CHECK(!timeout.bleActive());
    CHECK_INFO(timeout.info(), WifiPhase::Connected, "HomeNet", "192.168.1.42", "", "");
    CHECK_EQ(timeout.info().error, std::string(""));
    // No repeat notice afterwards; 500 ms stop delay does not apply.
    r = timeout.poll(t + 10 * kSec);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(r.notice, WN::None);
    CHECK_INFO(timeout.info(), WifiPhase::Connected, "HomeNet", "192.168.1.42", "", "");

    // After the grace ends, a real drop can trigger the normal reconnect.
    WifiEvent drop = WifiEvent::disconnected(201);
    drop.generation = timeout.connectGeneration();
    r = timeout.handleEvent(drop, t + 11 * kSec);
    CHECK_EQ(r.notice, WN::StaDropped);
    CHECK_EQ(r.attempt, 1);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
    CHECK(actionOf(r, AT::ApplyStaConfig)->creds == c);

    // Token issued path: stop ~500 ms after the token is fetched.
    WifiCore issued = makeCore();
    int64_t it = 0;
    driveToBleConnected(issued, it, false, creds("NewNet", "newpass1"), "10.0.0.5", kToken);
    r = issued.handleEvent(WifiEvent::bleTokenIssued(), it);
    CHECK_EQ(r.notice, WN::BleTokenIssued);
    CHECK_NO_ACTIONS(r);
    // Only reported once.
    r = issued.handleEvent(WifiEvent::bleTokenIssued(), it + 1);
    CHECK_EQ(r.notice, WN::None);
    CHECK_NO_ACTIONS(r);
    it += kBleTokenStopDelayUs - 1;
    r = issued.poll(it);
    CHECK_EQ(r.notice, WN::None);
    CHECK_NO_ACTIONS(r);
    CHECK(issued.bleActive());
    it += 1;
    r = issued.poll(it);
    CHECK_EQ(r.notice, WN::BleTokenStop);
    CHECK_ACTIONS(r, AT::StopBleServices);
    CHECK(!issued.bleActive());
    CHECK_INFO(issued.info(), WifiPhase::Connected, "NewNet", "10.0.0.5", "", "");
    // The 30 s token timeout must not fire after a token was issued+stopped.
    r = issued.poll(it + kBleTokenTimeoutUs + kSec);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(r.notice, WN::None);
    CHECK_EQ(issued.info().phase, WifiPhase::Connected);

    // BleTokenIssued before save completes is ignored.
    WifiCore pending = makeCore();
    int64_t pt = 0;
    driveToBleConnecting(pending, pt, false, "HomeNet", "secret123");
    pending.handleEvent(WifiEvent::bleConnected("192.168.1.42", kToken), pt + 1);
    r = pending.handleEvent(WifiEvent::bleTokenIssued(), pt + 2);
    CHECK_EQ(r.notice, WN::None);
    CHECK_NO_ACTIONS(r);
}

void testBleSaveFailure()
{
    // With old stored credentials: old creds must survive; BLE stays up in the
    // STORE_FAILED grace (phase Offline + save error), then STORE_FAILED served
    // -> ~500 ms later StopBleServices + DisconnectSta.
    WifiCore core = makeCore();
    int64_t t = 0;
    const WifiCredentials old_creds = creds("OldNet", "oldpass12");
    driveToOffline(core, t, old_creds);
    // Some error from the exhausted attempts; starting BLE clears it.
    WifiResult r = core.startBleSetup(t, false, kPin);
    CHECK_EQ(r.notice, WN::BleStarted);
    CHECK_EQ(core.info().error, std::string(""));
    t += kSec;
    r = core.handleEvent(WifiEvent::bleCredReceived("NewNet", "newpass1"), t);
    CHECK_EQ(r.notice, WN::BleCredsAccepted);
    t += kSec;
    r = core.handleEvent(WifiEvent::bleConnected("10.0.0.5", kToken), t);
    CHECK(actionOf(r, AT::SaveCredentials) != nullptr);

    // STORE_FAILED before the save result is ignored.
    r = core.handleEvent(WifiEvent::bleStoreFailedIssued(), t + 1);
    CHECK_EQ(r.notice, WN::None);
    CHECK_NO_ACTIONS(r);

    t += 1000;
    r = core.onSaveResult(false, t);
    CHECK_EQ(r.notice, WN::SaveFailed);
    CHECK_NO_ACTIONS(r);
    CHECK(core.bleActive());
    // Old credentials preserved in Offline; PIN stays in memory while BLE is up.
    CHECK_INFO(core.info(), WifiPhase::Offline, "OldNet", "", kWifiErrorSave, kPin);
    CHECK(core.hasStoredCredentials());

    // Serving STORE_FAILED starts the 500 ms stop grace; duplicates are ignored.
    r = core.handleEvent(WifiEvent::bleStoreFailedIssued(), t + 100);
    CHECK_EQ(r.notice, WN::BleStoreFailedServed);
    CHECK_NO_ACTIONS(r);
    r = core.handleEvent(WifiEvent::bleStoreFailedIssued(), t + 200);
    CHECK_EQ(r.notice, WN::None);
    CHECK_NO_ACTIONS(r);
    // Not yet 500 ms after the response: BLE stays up.
    r = core.poll(t + 100 + kBleTokenStopDelayUs - 1);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(r.notice, WN::None);
    CHECK(core.bleActive());
    // 500 ms after the response: stop BLE + disconnect STA.
    r = core.poll(t + 100 + kBleTokenStopDelayUs);
    CHECK_EQ(r.notice, WN::BleStoreFailedStop);
    CHECK_ACTIONS(r, AT::StopBleServices, AT::DisconnectSta);
    CHECK(!core.bleActive());
    CHECK_INFO(core.info(), WifiPhase::Offline, "OldNet", "", kWifiErrorSave, "");

    // Token grace timers are gone; no further token stop/notice.
    r = core.poll(t + kBleTokenTimeoutUs + 10 * kSec);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(r.notice, WN::None);
    CHECK_EQ(core.info().phase, WifiPhase::Offline);

    // The old credentials are still what reconnect() programs.
    r = core.reconnect(t + 2 * kSec);
    CHECK(r.ok);
    CHECK_EQ(r.notice, WN::ReconnectRequested);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
    const WifiAction *apply = actionOf(r, AT::ApplyStaConfig);
    CHECK(apply != nullptr && apply->creds == old_creds);

    // Without any stored credentials: back to NotConfigured + save error; the
    // same grace applies and times out 30 s after the failure if never fetched.
    WifiCore fresh = makeCore();
    int64_t ft = 0;
    driveToBleConnecting(fresh, ft, false, "NewNet", "newpass1");
    ft += kSec;
    fresh.handleEvent(WifiEvent::bleConnected("10.0.0.5", kToken), ft);
    ft += 1000;
    r = fresh.onSaveResult(false, ft);
    CHECK_EQ(r.notice, WN::SaveFailed);
    CHECK_NO_ACTIONS(r);
    CHECK(fresh.bleActive());
    CHECK_INFO(fresh.info(), WifiPhase::NotConfigured, "", "", kWifiErrorSave, kPin);
    CHECK(!fresh.hasStoredCredentials());
    r = fresh.poll(ft + kBleTokenTimeoutUs - 1);
    CHECK_NO_ACTIONS(r);
    CHECK(fresh.bleActive());
    r = fresh.poll(ft + kBleTokenTimeoutUs);
    CHECK_EQ(r.notice, WN::BleStoreFailedTimeout);
    CHECK_ACTIONS(r, AT::StopBleServices, AT::DisconnectSta);
    CHECK(!fresh.bleActive());
    CHECK_INFO(fresh.info(), WifiPhase::NotConfigured, "", "", kWifiErrorSave, "");
    // No late timeout after the grace ended.
    r = fresh.poll(ft + kBleTokenTimeoutUs + kSec);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(r.notice, WN::None);

    // onSaveResult with no pending save is a no-op.
    r = fresh.onSaveResult(false, ft);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(r.notice, WN::None);
    CHECK_EQ(fresh.info().error, kWifiErrorSave);
}

void testBleSaveFailureCancel()
{
    // Cancel during the STORE_FAILED grace stops BLE and disconnects the STA
    // that the provisioning manager kept connected, then returns to NotConfigured.
    WifiCore core = makeCore();
    int64_t t = 0;
    driveToBleConnecting(core, t, false, "NewNet", "newpass1");
    t += kSec;
    core.handleEvent(WifiEvent::bleConnected("10.0.0.5", kToken), t);
    t += 1000;
    WifiResult r = core.onSaveResult(false, t);
    CHECK_EQ(r.notice, WN::SaveFailed);
    CHECK(core.bleActive());
    r = core.cancelSetup();
    CHECK_EQ(r.notice, WN::BleCancelled);
    CHECK_ACTIONS(r, AT::StopBleServices, AT::DisconnectSta);
    CHECK(!core.bleActive());
    CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", "", "");
    r = core.poll(t + kBleTokenTimeoutUs + kSec);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(r.notice, WN::None);
}

void testBleSecureSessionAndActivity()
{
    // Secure session exempts idle, but the 600 s hard cap still applies.
    WifiCore core = makeCore();
    int64_t t = 0;
    core.startBleSetup(t, false, kPin);
    t = 100 * kSec;
    WifiResult r = core.handleEvent(WifiEvent::bleSecureSession(), t);
    CHECK_EQ(r.notice, WN::None);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(core.info().phase, WifiPhase::BleSetup);

    r = core.poll(t + kBleIdleTimeoutUs - 1);  // 279.999 s: idle would fire at 280 s
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(r.notice, WN::None);
    r = core.poll(kBleHardCapUs - 1);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(r.notice, WN::None);
    CHECK(core.bleActive());
    r = core.poll(kBleHardCapUs);
    CHECK_EQ(r.notice, WN::BleHardCapTimeout);
    CHECK_ACTIONS(r, AT::StopBleServices);
    CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", "", "");
    CHECK(!core.bleActive());

    // Secure session starts at t=0: idle never fires, hard cap at 600 s.
    WifiCore early = makeCore();
    early.startBleSetup(0, false, kPin);
    early.handleEvent(WifiEvent::bleSecureSession(), 0);
    r = early.poll(kBleIdleTimeoutUs);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(r.notice, WN::None);
    CHECK(early.bleActive());
    r = early.poll(kBleHardCapUs);
    CHECK_EQ(r.notice, WN::BleHardCapTimeout);
    CHECK_ACTIONS(r, AT::StopBleServices);

    // BleConnecting idle timeout: stop BLE then disconnect the STA attempt.
    WifiCore connecting = makeCore();
    int64_t ct = 0;
    driveToBleConnecting(connecting, ct, false, "HomeNet", "secret123");
    r = connecting.poll(ct + kBleIdleTimeoutUs - 1);
    CHECK_NO_ACTIONS(r);
    r = connecting.poll(ct + kBleIdleTimeoutUs);
    CHECK_EQ(r.notice, WN::BleIdleTimeout);
    CHECK_ACTIONS(r, AT::StopBleServices, AT::DisconnectSta);
    CHECK_INFO(connecting.info(), WifiPhase::NotConfigured, "", "", "", "");

    // BleFailed idle timeout: BLE stops, no disconnect action.
    WifiCore failed = makeCore();
    int64_t ft = 0;
    driveToBleConnecting(failed, ft, false, "HomeNet", "secret123");
    failed.handleEvent(WifiEvent::bleCredFailed(), ft);
    r = failed.poll(ft + kBleIdleTimeoutUs - 1);
    CHECK_NO_ACTIONS(r);
    r = failed.poll(ft + kBleIdleTimeoutUs);
    CHECK_EQ(r.notice, WN::BleIdleTimeout);
    CHECK_ACTIONS(r, AT::StopBleServices);
    CHECK_INFO(failed.info(), WifiPhase::NotConfigured, "", "", "", "");

    // Failed credentials refresh activity for the idle timer.
    WifiCore refresh = makeCore();
    int64_t rt = 0;
    driveToBleConnecting(refresh, rt, false, "HomeNet", "secret123");
    refresh.handleEvent(WifiEvent::bleCredFailed(), rt + 100 * kSec);
    r = refresh.poll(rt + 100 * kSec + kBleIdleTimeoutUs - 1);
    CHECK_NO_ACTIONS(r);
    CHECK(refresh.bleActive());
    r = refresh.poll(rt + 100 * kSec + kBleIdleTimeoutUs);
    CHECK_EQ(r.notice, WN::BleIdleTimeout);
}

void testBleTimeoutsUsbAndBattery()
{
    // Battery: 180 s idle even while still in BleSetup.
    WifiCore battery = makeCore();
    battery.startBleSetup(0, false, kPin);
    WifiResult r = battery.poll(kBleIdleTimeoutUs - 1);
    CHECK_NO_ACTIONS(r);
    r = battery.poll(kBleIdleTimeoutUs);
    CHECK_EQ(r.notice, WN::BleIdleTimeout);
    CHECK_ACTIONS(r, AT::StopBleServices);
    CHECK_INFO(battery.info(), WifiPhase::NotConfigured, "", "", "", "");

    // USB: no idle / hard-cap timeout at all, even without a secure session.
    WifiCore usb = makeCore();
    usb.startBleSetup(0, true, kPin);
    r = usb.poll(kBleHardCapUs + 1000 * kSec);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(r.notice, WN::None);
    CHECK(usb.bleActive());
    CHECK_INFO(usb.info(), WifiPhase::BleSetup, "", "", "", kPin);

    // USB: token timeout still applies after a successful connection.
    WifiCore usb_conn = makeCore();
    int64_t t = 0;
    driveToBleConnected(usb_conn, t, true, creds("HomeNet", "secret123"),
                        "192.168.1.42", kToken);
    r = usb_conn.poll(t + kBleTokenTimeoutUs - 1);
    CHECK_NO_ACTIONS(r);
    r = usb_conn.poll(t + kBleTokenTimeoutUs);
    CHECK_EQ(r.notice, WN::BleTokenTimeout);
    CHECK_ACTIONS(r, AT::StopBleServices);
    CHECK_INFO(usb_conn.info(), WifiPhase::Connected, "HomeNet", "192.168.1.42", "", "");
}

// ---------------------------------------------------------------------------
// Ownership / stale events / commands
// ---------------------------------------------------------------------------

void testBleDriverEventsIgnored()
{
    WifiCore core = makeCore();
    int64_t t = 0;
    core.startBleSetup(t, false, kPin);
    t += kSec;
    WifiEvent got = WifiEvent::gotIp("1.2.3.4");
    got.generation = core.connectGeneration();
    WifiResult r = core.handleEvent(got, t);
    CHECK_EQ(r.notice, WN::None);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(core.info(), WifiPhase::BleSetup, "", "", "", kPin);

    WifiEvent drop = WifiEvent::disconnected(201);
    drop.generation = core.connectGeneration();
    r = core.handleEvent(drop, t);
    CHECK_EQ(r.notice, WN::None);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(core.info(), WifiPhase::BleSetup, "", "", "", kPin);
    // No retry/in-flight timers run while BLE owns the STA.
    r = core.poll(t + 30 * kSec);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(r.notice, WN::None);
    CHECK_EQ(core.info().phase, WifiPhase::BleSetup);

    // In BleConnecting the manager is connecting; driver events are ignored.
    WifiCore connecting = makeCore();
    int64_t ct = 0;
    driveToBleConnecting(connecting, ct, false, "HomeNet", "secret123");
    got.generation = connecting.connectGeneration();
    r = connecting.handleEvent(got, ct + 1);
    CHECK_NO_ACTIONS(r);
    drop.generation = connecting.connectGeneration();
    r = connecting.handleEvent(drop, ct + 2);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(connecting.info(), WifiPhase::BleConnecting, "HomeNet", "", "", kPin);
}

void testBleEventsIgnoredWhenInactive()
{
    WifiCore core = makeCore();
    int64_t t = 0;
    WifiResult r = core.handleEvent(WifiEvent::bleSecureSession(), t);
    CHECK_EQ(r.notice, WN::None);
    CHECK_NO_ACTIONS(r);
    r = core.handleEvent(WifiEvent::bleCredFailed(), t);
    CHECK_EQ(r.notice, WN::None);
    CHECK_NO_ACTIONS(r);
    r = core.handleEvent(WifiEvent::bleConnected("1.2.3.4", kToken), t);
    CHECK_EQ(r.notice, WN::None);
    CHECK_NO_ACTIONS(r);
    r = core.handleEvent(WifiEvent::bleTokenIssued(), t);
    CHECK_EQ(r.notice, WN::None);
    CHECK_NO_ACTIONS(r);
    r = core.handleEvent(WifiEvent::bleCredReceived("HomeNet", "secret123"), t);
    CHECK_EQ(r.notice, WN::BleCredsIgnored);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", "", "");

    // During a plain Connecting attempt too.
    WifiCore plain = makeCore();
    int64_t pt = 0;
    plain.boot(pt, creds("HomeNet", "secret123"));
    r = plain.handleEvent(WifiEvent::bleCredReceived("Other", "password1"), pt + 1);
    CHECK_EQ(r.notice, WN::BleCredsIgnored);
    r = plain.handleEvent(WifiEvent::bleSecureSession(), pt + 2);
    CHECK_EQ(r.notice, WN::None);
    CHECK_EQ(plain.info().phase, WifiPhase::Connecting);
    CHECK_EQ(plain.info().ssid, std::string("HomeNet"));
}

void testStaleEventsAndGeneration()
{
    WifiCore core = makeCore();
    int64_t t = 0;
    const WifiCredentials c = creds("HomeNet", "secret123");
    core.boot(t, c);
    CHECK_EQ(core.connectGeneration(), static_cast<uint32_t>(2));

    // Late GOT_IP from an older generation is ignored.
    WifiEvent stale = WifiEvent::gotIp("10.0.0.1");
    stale.generation = 1;
    WifiResult r = core.handleEvent(stale, t + kSec);
    CHECK_EQ(r.notice, WN::None);
    CHECK_EQ(core.info().phase, WifiPhase::Connecting);
    CHECK_EQ(core.info().ip, std::string(""));

    // Current generation (or unstamped 0) is accepted.
    WifiEvent current = WifiEvent::gotIp("192.168.1.42");
    current.generation = core.connectGeneration();
    r = core.handleEvent(current, t + 2 * kSec);
    CHECK_EQ(r.notice, WN::StaConnected);
    CHECK_INFO(core.info(), WifiPhase::Connected, "HomeNet", "192.168.1.42", "", "");

    // Stale disconnect is ignored.
    WifiEvent old_drop = WifiEvent::disconnected(201);
    old_drop.generation = 1;
    r = core.handleEvent(old_drop, t + 3 * kSec);
    CHECK_EQ(r.notice, WN::None);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(core.info().phase, WifiPhase::Connected);

    // Duplicate disconnect with the current generation while in the retry
    // delay is stale and must not burn another attempt.
    WifiEvent drop = WifiEvent::disconnected(201);
    drop.generation = core.connectGeneration();
    r = core.handleEvent(drop, t + 4 * kSec);
    CHECK_EQ(r.notice, WN::StaDropped);
    CHECK_EQ(r.attempt, 1);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
    r = core.handleEvent(drop, t + 4 * kSec + 1);
    CHECK_EQ(r.notice, WN::None);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(core.attemptNumber(), 1);

    // Unstamped (generation 0) lives in host tests only and is accepted.
    WifiCore unstamped = makeCore();
    unstamped.boot(0, c);
    r = unstamped.handleEvent(WifiEvent::gotIp("10.1.1.1"), kSec);
    CHECK_EQ(r.notice, WN::StaConnected);

    // BLE save success bumps the generation; old driver events are stale.
    WifiCore ble = makeCore();
    int64_t bt = 0;
    driveToBleConnecting(ble, bt, false, c.ssid, c.password);
    const uint32_t before = ble.connectGeneration();
    bt += kSec;
    ble.handleEvent(WifiEvent::bleConnected("10.0.0.5", kToken), bt);
    bt += 1000;
    ble.onSaveResult(true, bt);
    const uint32_t after = ble.connectGeneration();
    CHECK_EQ(after, before + 1);
    WifiEvent late = WifiEvent::gotIp("1.1.1.1");
    late.generation = before;
    r = ble.handleEvent(late, bt + 1);
    CHECK_EQ(r.notice, WN::None);
    CHECK_EQ(ble.info().ip, std::string("10.0.0.5"));
}

void testReconnect()
{
    // Offline with stored credentials: immediate fresh attempt.
    WifiCore core = makeCore();
    int64_t t = 0;
    const WifiCredentials c = creds("HomeNet", "secret123");
    driveToOffline(core, t, c);
    const uint32_t gen = core.connectGeneration();
    WifiResult r = core.reconnect(t);
    CHECK(r.ok);
    CHECK_EQ(r.notice, WN::ReconnectRequested);
    CHECK_EQ(r.attempt, 1);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
    CHECK(actionOf(r, AT::ApplyStaConfig)->creds == c);
    CHECK_EQ(core.connectGeneration(), gen + 1);
    CHECK_INFO(core.info(), WifiPhase::Connecting, "HomeNet", "", "", "");

    // No stored credentials: rejected.
    WifiCore fresh = makeCore();
    r = fresh.reconnect(0);
    CHECK(!r.ok);
    CHECK_EQ(r.notice, WN::ReconnectRejected);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(fresh.info(), WifiPhase::NotConfigured, "", "", kWifiErrorNoCredentials, "");

    // Connected: disconnect first and wait for the ack (or 1.5 s fallback).
    WifiCore connected = makeCore();
    int64_t nt = 0;
    driveToConnected(connected, nt, c);
    r = connected.reconnect(nt);
    CHECK(r.ok);
    CHECK_EQ(r.notice, WN::ReconnectRequested);
    CHECK_EQ(r.attempt, 0);
    CHECK_ACTIONS(r, AT::DisconnectSta);
    CHECK_INFO(connected.info(), WifiPhase::Connecting, "HomeNet", "", "", "");
    // Ack arrives: fresh attempt 1.
    r = connected.handleEvent(WifiEvent::disconnected(8), nt + kSec);
    CHECK_EQ(r.notice, WN::None);
    CHECK_EQ(r.attempt, 1);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
    CHECK_EQ(connected.attemptNumber(), 1);
    CHECK_EQ(connected.info().ssid, std::string("HomeNet"));

    // Lost ack: bounded fallback starts attempt 1.
    WifiCore lost = makeCore();
    int64_t lt = 0;
    driveToConnected(lost, lt, c);
    lost.reconnect(lt);
    r = lost.poll(lt + kWifiReconnectDisconnectTimeoutUs - 1);
    CHECK_NO_ACTIONS(r);
    r = lost.poll(lt + kWifiReconnectDisconnectTimeoutUs);
    CHECK_EQ(r.notice, WN::ReconnectDisconnectTimeout);
    CHECK_EQ(r.attempt, 1);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);

    // In-flight Connecting: disconnect first, ack starts the new attempt.
    WifiCore inflight = makeCore();
    int64_t it = 0;
    inflight.boot(it, c);
    it += kSec;
    r = inflight.reconnect(it);
    CHECK_ACTIONS(r, AT::DisconnectSta);
    CHECK_EQ(r.notice, WN::ReconnectRequested);
    CHECK_EQ(inflight.info().phase, WifiPhase::Connecting);
    r = inflight.handleEvent(WifiEvent::disconnected(8), it + 1);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
    CHECK_EQ(r.attempt, 1);

    // BLE session active: rejected with CONNECT IN PROGRESS, state unchanged.
    WifiCore ble = makeCore();
    int64_t bt = 0;
    ble.startBleSetup(bt, false, kPin);
    r = ble.reconnect(bt + 1);
    CHECK(!r.ok);
    CHECK_EQ(r.notice, WN::ReconnectRejected);
    CHECK_NO_ACTIONS(r);
    CHECK_INFO(ble.info(), WifiPhase::BleSetup, "", "", kWifiErrorBusy, kPin);
    CHECK(ble.bleActive());
}

void testPostConnectedDropReconnect()
{
    WifiCore core = makeCore();
    int64_t t = 0;
    const WifiCredentials c = creds("HomeNet", "secret123");
    driveToConnected(core, t, c);
    uint32_t gen = core.connectGeneration();

    WifiEvent drop = WifiEvent::disconnected(201);
    drop.generation = gen;
    WifiResult r = core.handleEvent(drop, t + kSec);
    CHECK_EQ(r.notice, WN::StaDropped);
    CHECK_EQ(r.attempt, 1);
    CHECK_ACTIONS(r, AT::ApplyStaConfig, AT::ConnectSta);
    CHECK_EQ(core.attemptNumber(), 1);
    CHECK_EQ(core.info().phase, WifiPhase::Connecting);
    CHECK_EQ(core.info().ip, std::string(""));

    // Fail attempt 1 -> retry 2; fail 2 -> retry 3; fail 3 -> Offline.
    t += 2 * kSec;
    r = core.handleEvent(WifiEvent::disconnected(201), t);
    CHECK_EQ(r.notice, WN::RetryScheduled);
    CHECK_EQ(r.attempt, 2);
    t += kWifiRetryDelayUs;
    r = core.poll(t);
    CHECK_ACTIONS(r, AT::ConnectSta);
    t += kSec;
    r = core.handleEvent(WifiEvent::disconnected(201), t);
    CHECK_EQ(r.notice, WN::RetryScheduled);
    CHECK_EQ(r.attempt, 3);
    t += kWifiRetryDelayUs;
    r = core.poll(t);
    CHECK_ACTIONS(r, AT::ConnectSta);
    t += kSec;
    r = core.handleEvent(WifiEvent::disconnected(201), t);
    CHECK_EQ(r.notice, WN::AttemptsExhausted);
    CHECK_EQ(r.attempt, 3);
    CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", kWifiErrorConnect, "");

    // Recover after a drop: the next drop starts again at attempt 1.
    WifiCore recover = makeCore();
    int64_t rt = 0;
    driveToConnected(recover, rt, c);
    WifiEvent first = WifiEvent::disconnected(201);
    first.generation = recover.connectGeneration();
    recover.handleEvent(first, rt + kSec);
    rt += 2 * kSec;
    WifiEvent got = WifiEvent::gotIp("192.168.1.43");
    got.generation = recover.connectGeneration();
    r = recover.handleEvent(got, rt);
    CHECK_EQ(r.notice, WN::StaConnected);
    CHECK_EQ(recover.attemptNumber(), 0);
    CHECK_INFO(recover.info(), WifiPhase::Connected, "HomeNet", "192.168.1.43", "", "");
    WifiEvent second = WifiEvent::disconnected(201);
    second.generation = recover.connectGeneration();
    r = recover.handleEvent(second, rt + kSec);
    CHECK_EQ(r.notice, WN::StaDropped);
    CHECK_EQ(r.attempt, 1);
}

void testForget()
{
    // Connected: disconnect + clear config, all credentials dropped.
    WifiCore core = makeCore();
    int64_t t = 0;
    const WifiCredentials c = creds("HomeNet", "secret123");
    driveToConnected(core, t, c);
    WifiResult r = core.forget();
    CHECK(r.ok);
    CHECK_EQ(r.notice, WN::CredentialsForgotten);
    CHECK_ACTIONS(r, AT::DisconnectSta, AT::ClearStaConfig);
    CHECK(!core.hasStoredCredentials());
    CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", "", "");

    // Connecting in flight: disconnect + clear.
    WifiCore connecting = makeCore();
    int64_t ct = 0;
    connecting.boot(ct, c);
    r = connecting.forget();
    CHECK_ACTIONS(r, AT::DisconnectSta, AT::ClearStaConfig);
    CHECK_INFO(connecting.info(), WifiPhase::NotConfigured, "", "", "", "");

    // Offline: just clear the STA config.
    WifiCore offline = makeCore();
    int64_t ot = 0;
    driveToOffline(offline, ot, c);
    r = offline.forget();
    CHECK_ACTIONS(r, AT::ClearStaConfig);
    CHECK_EQ(r.notice, WN::CredentialsForgotten);
    CHECK_INFO(offline.info(), WifiPhase::NotConfigured, "", "", "", "");

    // BLE session (BleSetup): stop BLE, disconnect STA, clear config.
    WifiCore ble = makeCore();
    int64_t bt = 0;
    driveToOffline(ble, bt, c);
    ble.startBleSetup(bt, false, kPin);
    r = ble.forget();
    CHECK_ACTIONS(r, AT::StopBleServices, AT::DisconnectSta, AT::ClearStaConfig);
    CHECK(!ble.bleActive());
    CHECK_INFO(ble.info(), WifiPhase::NotConfigured, "", "", "", "");

    // BLE Connected token grace: same order, session + link torn down.
    WifiCore grace = makeCore();
    int64_t gt = 0;
    driveToBleConnected(grace, gt, false, creds("NewNet", "newpass1"), "10.0.0.5", kToken);
    r = grace.forget();
    CHECK_ACTIONS(r, AT::StopBleServices, AT::DisconnectSta, AT::ClearStaConfig);
    CHECK(!grace.bleActive());
    CHECK_INFO(grace.info(), WifiPhase::NotConfigured, "", "", "", "");

    // Shutdown: rejected.
    WifiCore down = makeCore();
    down.shutdown();
    r = down.forget();
    CHECK(!r.ok);
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(r.notice, WN::None);
}

void testShutdown()
{
    // Connected: stop driver, state returns to Offline (stored kept).
    WifiCore core = makeCore();
    int64_t t = 0;
    driveToConnected(core, t, creds("HomeNet", "secret123"));
    WifiResult r = core.shutdown();
    CHECK(r.ok);
    CHECK_EQ(r.notice, WN::Shutdown);
    CHECK_ACTIONS(r, AT::StopWifiDriver);
    CHECK_INFO(core.info(), WifiPhase::Offline, "HomeNet", "", "", "");
    CHECK(core.hasStoredCredentials());
    // Idempotent.
    r = core.shutdown();
    CHECK_NO_ACTIONS(r);
    CHECK_EQ(r.notice, WN::None);
    CHECK_EQ(core.info().phase, WifiPhase::Offline);

    // BLE session with stored credentials: StopBleServices before StopWifiDriver.
    WifiCore ble = makeCore();
    int64_t bt = 0;
    driveToOffline(ble, bt, creds("HomeNet", "secret123"));
    ble.startBleSetup(bt, false, kPin);
    r = ble.shutdown();
    CHECK_EQ(r.notice, WN::Shutdown);
    CHECK_ACTIONS(r, AT::StopBleServices, AT::StopWifiDriver);
    CHECK(!ble.bleActive());
    CHECK_INFO(ble.info(), WifiPhase::Offline, "HomeNet", "", "", "");

    // BLE session without stored credentials: same order -> NotConfigured.
    WifiCore fresh = makeCore();
    fresh.startBleSetup(0, false, kPin);
    r = fresh.shutdown();
    CHECK_ACTIONS(r, AT::StopBleServices, AT::StopWifiDriver);
    CHECK_INFO(fresh.info(), WifiPhase::NotConfigured, "", "", "", "");

    // All commands are inert after shutdown.
    r = fresh.startBleSetup(1, false, kPin);
    CHECK(!r.ok);
    CHECK_NO_ACTIONS(r);
    r = fresh.cancelSetup();
    CHECK_NO_ACTIONS(r);
    r = fresh.reconnect(1);
    CHECK(!r.ok);
    CHECK_NO_ACTIONS(r);
    r = fresh.forget();
    CHECK(!r.ok);
    CHECK_NO_ACTIONS(r);
    r = fresh.handleEvent(WifiEvent::gotIp("1.2.3.4"), 1);
    CHECK_NO_ACTIONS(r);
    r = fresh.poll(1);
    CHECK_NO_ACTIONS(r);
    r = fresh.onSaveResult(true, 1);
    CHECK_NO_ACTIONS(r);
    r = fresh.onBleStartFailed();
    CHECK(!r.ok);
    CHECK_NO_ACTIONS(r);
}

void testInfoFieldsAcrossPhases()
{
    WifiCore core = makeCore();
    CHECK_INFO(core.info(), WifiPhase::NotConfigured, "", "", "", "");

    // BleSetup: empty SSID/IP, error cleared by start.
    core.noteError("OLD ERROR");
    core.startBleSetup(0, false, kPin);
    CHECK_INFO(core.info(), WifiPhase::BleSetup, "", "", "", kPin);

    // BleConnecting exposes the attempted SSID.
    core.handleEvent(WifiEvent::bleCredReceived("HomeNet", "secret123"), kSec);
    CHECK_INFO(core.info(), WifiPhase::BleConnecting, "HomeNet", "", "", kPin);

    // BleFailed: empty SSID, connect error, PIN still shown.
    core.handleEvent(WifiEvent::bleCredFailed(), 2 * kSec);
    CHECK_INFO(core.info(), WifiPhase::BleFailed, "", "", kWifiErrorConnect, kPin);

    // Retry with valid creds then save -> Connected with IP + PIN in grace.
    core.handleEvent(WifiEvent::bleCredReceived("HomeNet", "secret123"), 3 * kSec);
    core.handleEvent(WifiEvent::bleConnected("192.168.1.42", kToken), 4 * kSec);
    core.onSaveResult(true, 4 * kSec + 1000);
    CHECK_INFO(core.info(), WifiPhase::Connected, "HomeNet", "192.168.1.42", "", kPin);

    // Token timeout clears the PIN but keeps the link.
    WifiResult r = core.poll(4 * kSec + 1000 + kBleTokenTimeoutUs);
    CHECK_EQ(r.notice, WN::BleTokenTimeout);
    CHECK_INFO(core.info(), WifiPhase::Connected, "HomeNet", "192.168.1.42", "", "");

    // BLE name is set once and survives every transition.
    CHECK_EQ(core.info().ble_name, std::string(kBleName));

    // Offline exposes the stored SSID; IP is never shown outside Connected.
    WifiCore offline = makeCore();
    int64_t t = 0;
    driveToOffline(offline, t, creds("StoredNet", "secret123"));
    CHECK_INFO(offline.info(), WifiPhase::Offline, "StoredNet", "", kWifiErrorConnect, "");
    offline.reconnect(t);
    CHECK_INFO(offline.info(), WifiPhase::Connecting, "StoredNet", "", "", "");
    offline.cancelSetup();
    CHECK_INFO(offline.info(), WifiPhase::Connecting, "StoredNet", "", "", "");
}

}  // namespace

int main()
{
    testBootStoredAttemptsToOffline();
    testBootConnectTimeoutsToOffline();
    testBootWithoutCredentialsAndInitFailed();
    testApplyConfigFailureReappliesOnRetry();
    testBleStartRejectionsAndIdempotency();
    testBleStartFailureRollback();
    testBleCancelSetup();
    testBleCredReceived();
    testBleCredFailed();
    testBleConnectedSaveAndTokenGrace();
    testBleSaveFailure();
    testBleSaveFailureCancel();
    testBleSecureSessionAndActivity();
    testBleTimeoutsUsbAndBattery();
    testBleDriverEventsIgnored();
    testBleEventsIgnoredWhenInactive();
    testStaleEventsAndGeneration();
    testReconnect();
    testPostConnectedDropReconnect();
    testForget();
    testShutdown();
    testInfoFieldsAcrossPhases();

    if (g_failures == 0) {
        std::printf("PASS test_wifi_core (%d checks)\n", g_checks);
        return 0;
    }
    std::printf("FAILED test_wifi_core: %d/%d checks failed\n", g_failures, g_checks);
    return 1;
}
