#include "wifi_core.h"

#include <algorithm>
#include <utility>

WifiEvent WifiEvent::disconnected(int reason)
{
    WifiEvent event;
    event.type = WifiEventType::StaDisconnected;
    event.reason = reason;
    return event;
}

WifiEvent WifiEvent::gotIp(std::string ip)
{
    WifiEvent event;
    event.type = WifiEventType::GotIp;
    event.ip = std::move(ip);
    return event;
}

WifiEvent WifiEvent::portalConnect(std::string ssid, std::string password)
{
    WifiEvent event;
    event.type = WifiEventType::PortalConnect;
    event.creds.ssid = std::move(ssid);
    event.creds.password = std::move(password);
    return event;
}

WifiAction WifiAction::simple(WifiActionType type)
{
    WifiAction action;
    action.type = type;
    return action;
}

WifiAction WifiAction::withCredentials(WifiActionType type, const WifiCredentials &creds)
{
    WifiAction action;
    action.type = type;
    action.creds = creds;
    return action;
}

WifiCore::WifiCore(WifiCoreConfig config) : config_(config)
{
    if (config_.max_attempts < 1) config_.max_attempts = 1;
}

void WifiCore::pushConnect(WifiResult &result)
{
    ++connect_generation_;
    result.actions.push_back(WifiAction::simple(WifiActionType::ConnectSta));
}

void WifiCore::setApSsid(std::string ap_ssid)
{
    ap_ssid_ = std::move(ap_ssid);
}

void WifiCore::clearAttemptState()
{
    in_flight_ = false;
    awaiting_disconnect_ = false;
    retry_pending_ = false;
    retry_apply_config_ = false;
    saving_ = false;
    attempt_ = 0;
    attempt_started_us_ = 0;
    retry_at_us_ = 0;
    reconnect_deadline_us_ = 0;
    pending_ip_.clear();
}

void WifiCore::clearPortalState()
{
    portal_active_ = false;
    setup_started_us_ = 0;
    last_activity_us_ = 0;
}

std::string WifiCore::displaySsid() const
{
    switch (phase_) {
    case WifiPhase::NotConfigured:
        return std::string();
    case WifiPhase::Setup:
        // No attempt yet: report the stored target (may be empty).
        return stored_.ssid;
    case WifiPhase::Connecting:
        return active_.ssid.empty() ? stored_.ssid : active_.ssid;
    case WifiPhase::Connected:
        return active_.ssid.empty() ? stored_.ssid : active_.ssid;
    case WifiPhase::Failed:
        // Show the attempted SSID to /status; the UI hides it in Failed state.
        return failed_ssid_;
    case WifiPhase::Offline:
        return stored_.ssid;
    }
    return std::string();
}

WifiInfo WifiCore::info() const
{
    WifiInfo out;
    out.phase = phase_;
    out.ap_active = portal_active_;
    out.ap_ssid = portal_active_ ? ap_ssid_ : std::string();
    out.ssid = displaySsid();
    // IP is only ever exposed in Connected; pending GOT_IP while saving is not.
    out.ip = (phase_ == WifiPhase::Connected) ? ip_ : std::string();
    out.error = error_;
    return out;
}

void WifiCore::noteError(const std::string &error)
{
    error_ = error;
}

// ---------------------------------------------------------------------------
// Boot / init failure
// ---------------------------------------------------------------------------

WifiResult WifiCore::boot(int64_t now_us, const WifiCredentials &stored)
{
    WifiResult result;
    stored_ = stored;
    pending_ = WifiCredentials{};
    active_ = WifiCredentials{};
    clearAttemptState();
    clearPortalState();
    shutdown_done_ = false;
    failed_ssid_.clear();
    ip_.clear();
    error_.clear();

    if (stored_.ssid.empty()) {
        phase_ = WifiPhase::NotConfigured;
        return result;  // no stored credentials: stay NotConfigured
    }

    phase_ = WifiPhase::Connecting;
    active_ = stored_;
    attempt_ = 1;
    in_flight_ = true;
    attempt_started_us_ = now_us;
    result.actions.push_back(WifiAction::withCredentials(WifiActionType::ApplyStaConfig, stored_));
    pushConnect(result);
    result.attempt = 1;
    return result;
}

WifiResult WifiCore::initFailed(const WifiCredentials &stored)
{
    WifiResult result;
    result.ok = false;
    stored_ = stored;
    pending_ = WifiCredentials{};
    active_ = WifiCredentials{};
    clearAttemptState();
    clearPortalState();
    failed_ssid_.clear();
    ip_.clear();
    error_ = kWifiErrorSetup;
    phase_ = stored_.ssid.empty() ? WifiPhase::NotConfigured : WifiPhase::Offline;
    return result;
}

// ---------------------------------------------------------------------------
// Setup portal commands
// ---------------------------------------------------------------------------

WifiResult WifiCore::startSetup(int64_t now_us)
{
    WifiResult result;
    if (shutdown_done_) {
        result.ok = false;
        return result;
    }
    if (portal_active_) {
        // Already provisioning (Setup / portal Connecting / Failed): idempotent.
        return result;
    }

    const bool disconnect = in_flight_ || awaiting_disconnect_ || phase_ == WifiPhase::Connected;
    pending_ = WifiCredentials{};
    active_ = WifiCredentials{};
    clearAttemptState();
    failed_ssid_.clear();
    ip_.clear();
    error_.clear();
    phase_ = WifiPhase::Setup;
    portal_active_ = true;
    setup_started_us_ = now_us;
    last_activity_us_ = now_us;

    if (disconnect) result.actions.push_back(WifiAction::simple(WifiActionType::DisconnectSta));
    result.actions.push_back(WifiAction::simple(WifiActionType::StartSetupServices));
    result.notice = WifiNotice::SetupStarted;
    return result;
}

WifiResult WifiCore::onSetupStartFailed()
{
    WifiResult result;
    if (shutdown_done_ || !portal_active_) {
        result.ok = false;
        return result;
    }
    const bool has_stored = !stored_.ssid.empty();
    clearPortalState();
    pending_ = WifiCredentials{};
    active_ = WifiCredentials{};
    clearAttemptState();
    failed_ssid_.clear();
    ip_.clear();
    phase_ = has_stored ? WifiPhase::Offline : WifiPhase::NotConfigured;
    error_ = kWifiErrorSetup;

    // Tear down any partial AP/HTTP/DNS, make sure STA mode is running again,
    // and (only when credentials exist) restore the STA config. Do not
    // reconnect automatically: the command reports failure and the page falls
    // back to Offline/NotConfigured.
    result.actions.push_back(WifiAction::simple(WifiActionType::StopSetupServices));
    result.actions.push_back(WifiAction::simple(WifiActionType::RestoreStaMode));
    if (has_stored) {
        result.actions.push_back(
            WifiAction::withCredentials(WifiActionType::ApplyStaConfig, stored_));
    }
    result.ok = false;
    result.notice = WifiNotice::SetupStartFailed;
    return result;
}

WifiResult WifiCore::cancelSetup()
{
    WifiResult result;
    if (shutdown_done_) return result;
    if (phase_ == WifiPhase::Connected) {
        // The attempt already reached Connected before cancel was processed:
        // never clobber a connected session.
        result.notice = WifiNotice::CancelIgnoredConnected;
        return result;
    }

    const bool disconnect = in_flight_ || awaiting_disconnect_;
    const bool was_portal = portal_active_;

    // Abort any in-flight STA attempt before tearing the AP/portal down.
    if (disconnect) result.actions.push_back(WifiAction::simple(WifiActionType::DisconnectSta));
    if (was_portal) result.actions.push_back(WifiAction::simple(WifiActionType::StopSetupServices));

    pending_ = WifiCredentials{};
    active_ = WifiCredentials{};
    clearAttemptState();
    clearPortalState();
    failed_ssid_.clear();
    ip_.clear();
    error_.clear();
    phase_ = stored_.ssid.empty() ? WifiPhase::NotConfigured : WifiPhase::Offline;
    result.notice = WifiNotice::SetupCancelled;
    return result;
}

// ---------------------------------------------------------------------------
// Reconnect / forget / shutdown
// ---------------------------------------------------------------------------

WifiResult WifiCore::reconnect(int64_t now_us)
{
    WifiResult result;
    if (shutdown_done_) {
        result.ok = false;
        return result;
    }
    if (stored_.ssid.empty()) {
        error_ = kWifiErrorNoCredentials;
        result.ok = false;
        result.notice = WifiNotice::ReconnectRejected;
        return result;
    }

    const bool was_portal = portal_active_;
    // If a link is up or an attempt is in flight, disconnect first and let the
    // resulting STA_DISCONNECTED event (or the bounded fallback timeout) start
    // the fresh attempt. This keeps the old disconnect event from being
    // mistaken for a failure of the new attempt.
    const bool await_disconnect = phase_ == WifiPhase::Connected || in_flight_ || awaiting_disconnect_;

    pending_ = WifiCredentials{};
    failed_ssid_.clear();
    ip_.clear();
    error_.clear();
    saving_ = false;
    retry_pending_ = false;
    retry_apply_config_ = false;
    active_ = stored_;

    if (await_disconnect) {
        result.actions.push_back(WifiAction::simple(WifiActionType::DisconnectSta));
    }
    if (was_portal) {
        result.actions.push_back(WifiAction::simple(WifiActionType::StopSetupServices));
        clearPortalState();
    }

    if (await_disconnect) {
        in_flight_ = false;
        awaiting_disconnect_ = true;
        reconnect_deadline_us_ = now_us + config_.reconnect_disconnect_timeout_us;
        attempt_ = 0;
        phase_ = WifiPhase::Connecting;
    } else {
        awaiting_disconnect_ = false;
        attempt_ = 1;
        in_flight_ = true;
        attempt_started_us_ = now_us;
        phase_ = WifiPhase::Connecting;
        result.actions.push_back(
            WifiAction::withCredentials(WifiActionType::ApplyStaConfig, stored_));
        pushConnect(result);
        result.attempt = 1;
    }
    result.notice = WifiNotice::ReconnectRequested;
    return result;
}

WifiResult WifiCore::forget()
{
    WifiResult result;
    if (shutdown_done_) {
        result.ok = false;
        return result;
    }
    const bool was_portal = portal_active_;
    const bool disconnect = phase_ == WifiPhase::Connected || in_flight_ || awaiting_disconnect_;

    if (disconnect) result.actions.push_back(WifiAction::simple(WifiActionType::DisconnectSta));
    if (was_portal) result.actions.push_back(WifiAction::simple(WifiActionType::StopSetupServices));
    result.actions.push_back(WifiAction::simple(WifiActionType::ClearStaConfig));

    stored_ = WifiCredentials{};
    pending_ = WifiCredentials{};
    active_ = WifiCredentials{};
    clearAttemptState();
    clearPortalState();
    failed_ssid_.clear();
    ip_.clear();
    error_.clear();
    phase_ = WifiPhase::NotConfigured;
    result.notice = WifiNotice::CredentialsForgotten;
    return result;
}

WifiResult WifiCore::shutdown()
{
    WifiResult result;
    if (shutdown_done_) return result;
    shutdown_done_ = true;

    if (portal_active_) {
        result.actions.push_back(WifiAction::simple(WifiActionType::StopSetupServices));
    }
    result.actions.push_back(WifiAction::simple(WifiActionType::StopWifiDriver));

    pending_ = WifiCredentials{};
    active_ = WifiCredentials{};
    clearAttemptState();
    clearPortalState();
    failed_ssid_.clear();
    ip_.clear();
    error_.clear();
    phase_ = stored_.ssid.empty() ? WifiPhase::NotConfigured : WifiPhase::Offline;
    result.notice = WifiNotice::Shutdown;
    return result;
}

// ---------------------------------------------------------------------------
// Attempt failure / stale-aware event handling
// ---------------------------------------------------------------------------

WifiResult WifiCore::attemptFailed(int64_t now_us, bool disconnect_needed, bool timed_out)
{
    WifiResult result;
    const int failed_attempt = attempt_;

    if (portal_active_) {
        // Portal setup attempt failed: keep AP/HTTP/DNS open for a retry, no
        // automatic loop. Remember the attempted SSID for /status only.
        failed_ssid_ = active_.ssid;
        phase_ = WifiPhase::Failed;
        error_ = kWifiErrorConnect;
        pending_ = WifiCredentials{};
        active_ = WifiCredentials{};
        pending_ip_.clear();
        ip_.clear();
        in_flight_ = false;
        retry_pending_ = false;
        retry_apply_config_ = false;
        attempt_ = 0;
        if (disconnect_needed) {
            result.actions.push_back(WifiAction::simple(WifiActionType::DisconnectSta));
        }
        result.notice = timed_out ? WifiNotice::ConnectTimeout : WifiNotice::PortalAttemptFailed;
        result.attempt = failed_attempt;
        return result;
    }

    in_flight_ = false;
    retry_pending_ = false;
    pending_ip_.clear();
    ip_.clear();

    if (attempt_ < config_.max_attempts) {
        ++attempt_;
        retry_pending_ = true;
        retry_at_us_ = now_us + config_.retry_delay_us;
        phase_ = WifiPhase::Connecting;
        error_.clear();
        if (disconnect_needed) {
            result.actions.push_back(WifiAction::simple(WifiActionType::DisconnectSta));
        }
        result.notice = timed_out ? WifiNotice::ConnectTimeout : WifiNotice::RetryScheduled;
        result.attempt = attempt_;
        return result;
    }

    phase_ = WifiPhase::Offline;
    error_ = kWifiErrorConnect;
    retry_apply_config_ = false;
    active_ = WifiCredentials{};
    pending_ = WifiCredentials{};
    attempt_ = 0;
    if (disconnect_needed) {
        result.actions.push_back(WifiAction::simple(WifiActionType::DisconnectSta));
    }
    result.notice = timed_out ? WifiNotice::ConnectTimeout : WifiNotice::AttemptsExhausted;
    result.attempt = failed_attempt;
    return result;
}

WifiResult WifiCore::onConnectActionFailed(int64_t now_us, bool config_failed)
{
    WifiResult result;
    if (shutdown_done_ || phase_ != WifiPhase::Connecting || !in_flight_ ||
        awaiting_disconnect_ || saving_) {
        return result;
    }
    // ApplyStaConfig / ConnectSta failed synchronously: the driver is not
    // associating, so no disconnect is needed before the next attempt.
    retry_apply_config_ = config_failed;
    return attemptFailed(now_us, false, false);
}

WifiResult WifiCore::onSaveResult(bool saved)
{
    WifiResult result;
    if (shutdown_done_ || !saving_) return result;
    saving_ = false;

    if (saved) {
        stored_ = pending_;
        active_ = pending_;
        pending_ = WifiCredentials{};
        ip_ = pending_ip_;
        pending_ip_.clear();
        failed_ssid_.clear();
        phase_ = WifiPhase::Connected;
        error_.clear();
        in_flight_ = false;
        awaiting_disconnect_ = false;
        retry_pending_ = false;
        retry_apply_config_ = false;
        attempt_ = 0;
        // Portal is torn down after the credentials are safely committed.
        clearPortalState();
        result.actions.push_back(WifiAction::simple(WifiActionType::StopSetupServices));
        result.notice = WifiNotice::StaConnected;
    } else {
        // Do not commit pending credentials, do not stop the portal, drop the
        // STA link and keep the attempted SSID for /status.
        failed_ssid_ = pending_.ssid;
        pending_ = WifiCredentials{};
        active_ = WifiCredentials{};
        pending_ip_.clear();
        ip_.clear();
        phase_ = WifiPhase::Failed;
        error_ = kWifiErrorSave;
        in_flight_ = false;
        awaiting_disconnect_ = false;
        retry_pending_ = false;
        retry_apply_config_ = false;
        attempt_ = 0;
        result.actions.push_back(WifiAction::simple(WifiActionType::DisconnectSta));
        result.notice = WifiNotice::SaveFailed;
    }
    return result;
}

WifiResult WifiCore::handleEvent(const WifiEvent &event, int64_t now_us)
{
    WifiResult result;
    if (shutdown_done_) return result;
    if ((event.type == WifiEventType::GotIp ||
         event.type == WifiEventType::StaDisconnected) &&
        event.generation != 0 && event.generation != connect_generation_) {
        // Late event from a previous association (e.g. GOT_IP arriving after a
        // new portal attempt, or a duplicate disconnect after the reconnect
        // ack already started attempt 1).
        return result;
    }

    switch (event.type) {
    case WifiEventType::PortalConnect: {
        if (!portal_active_ || (phase_ != WifiPhase::Setup && phase_ != WifiPhase::Failed) ||
            event.creds.ssid.empty()) {
            result.notice = WifiNotice::PortalConnectIgnored;
            return result;
        }
        pending_ = event.creds;
        active_ = event.creds;
        phase_ = WifiPhase::Connecting;
        error_.clear();
        failed_ssid_.clear();
        pending_ip_.clear();
        ip_.clear();
        attempt_ = 1;
        in_flight_ = true;
        awaiting_disconnect_ = false;
        retry_pending_ = false;
        retry_apply_config_ = false;
        saving_ = false;
        attempt_started_us_ = now_us;
        result.actions.push_back(
            WifiAction::withCredentials(WifiActionType::ApplyStaConfig, pending_));
        pushConnect(result);
        result.notice = WifiNotice::PortalConnectAccepted;
        result.attempt = 1;
        return result;
    }

    case WifiEventType::GotIp: {
        if (phase_ != WifiPhase::Connecting || !in_flight_ || saving_ || awaiting_disconnect_ ||
            active_.ssid.empty()) {
            // Stale/duplicate GOT_IP (e.g. arrived after cancel or after the
            // attempt already failed): ignore.
            return result;
        }
        if (portal_active_) {
            // Hold the IP until NVS save succeeds; never expose it in
            // Connecting. The action result comes back via onSaveResult().
            pending_ = active_;
            saving_ = true;
            pending_ip_ = event.ip;
            result.actions.push_back(
                WifiAction::withCredentials(WifiActionType::SaveCredentials, pending_));
            return result;
        }
        phase_ = WifiPhase::Connected;
        ip_ = event.ip;
        error_.clear();
        in_flight_ = false;
        retry_pending_ = false;
        retry_apply_config_ = false;
        attempt_ = 0;
        result.notice = WifiNotice::StaConnected;
        return result;
    }

    case WifiEventType::StaDisconnected: {
        if (awaiting_disconnect_) {
            // Disconnect ack for reconnect(): now start attempt 1 fresh.
            awaiting_disconnect_ = false;
            active_ = stored_;
            phase_ = WifiPhase::Connecting;
            attempt_ = 1;
            in_flight_ = true;
            attempt_started_us_ = now_us;
            retry_pending_ = false;
            retry_apply_config_ = false;
            ip_.clear();
            error_.clear();
            result.actions.push_back(
                WifiAction::withCredentials(WifiActionType::ApplyStaConfig, stored_));
            pushConnect(result);
            result.attempt = 1;
            return result;
        }
        if (saving_) {
            // NVS save is in progress for a just-received IP; let onSaveResult
            // decide. A real link drop will be delivered again afterwards.
            return result;
        }
        if (phase_ == WifiPhase::Connected) {
            // Post-connected drop: auto-reconnect, attempt 1 of 3.
            if (stored_.ssid.empty()) {
                phase_ = WifiPhase::Offline;
                ip_.clear();
                error_ = kWifiErrorConnect;
                result.notice = WifiNotice::AttemptsExhausted;
                return result;
            }
            active_ = stored_;
            phase_ = WifiPhase::Connecting;
            ip_.clear();
            error_.clear();
            attempt_ = 1;
            in_flight_ = true;
            attempt_started_us_ = now_us;
            retry_pending_ = false;
            retry_apply_config_ = false;
            awaiting_disconnect_ = false;
            result.actions.push_back(
                WifiAction::withCredentials(WifiActionType::ApplyStaConfig, stored_));
            pushConnect(result);
            result.notice = WifiNotice::StaDropped;
            result.attempt = 1;
            return result;
        }
        if (phase_ == WifiPhase::Connecting && in_flight_) {
            return attemptFailed(now_us, false, false);
        }
        // Stale disconnect: Setup/Failed/Offline/NotConfigured, or a duplicate
        // during the retry delay. Never let it disturb current state.
        return result;
    }
    }
    return result;
}

// ---------------------------------------------------------------------------
// Timers
// ---------------------------------------------------------------------------

WifiResult WifiCore::poll(int64_t now_us, int64_t last_activity_us)
{
    WifiResult result;
    if (shutdown_done_) return result;
    if (last_activity_us > last_activity_us_) last_activity_us_ = last_activity_us;

    // Reconnect waiting for the disconnect acknowledgement: bounded fallback so
    // a lost ack never leaves the state machine stuck in Connecting.
    if (awaiting_disconnect_) {
        if (now_us < reconnect_deadline_us_) return result;
        awaiting_disconnect_ = false;
        active_ = stored_;
        phase_ = WifiPhase::Connecting;
        attempt_ = 1;
        in_flight_ = true;
        attempt_started_us_ = now_us;
        retry_pending_ = false;
        retry_apply_config_ = false;
        ip_.clear();
        error_.clear();
        result.actions.push_back(
            WifiAction::withCredentials(WifiActionType::ApplyStaConfig, stored_));
        pushConnect(result);
        result.notice = WifiNotice::ReconnectDisconnectTimeout;
        result.attempt = 1;
        return result;
    }

    if (portal_active_) {
        const int64_t last_activity = std::max(last_activity_us_, setup_started_us_);
        const bool idle_expired =
            now_us - last_activity >= config_.setup_inactivity_timeout_us;
        const bool hard_cap_expired =
            now_us - setup_started_us_ >= config_.setup_hard_cap_us;
        if (idle_expired || hard_cap_expired) {
            // Timeout always closes the portal. Disconnect any in-flight STA
            // attempt, drop pending credentials/IP, and return to the stored
            // credentials' resting state.
            const bool disconnect = in_flight_ || awaiting_disconnect_ || retry_pending_ ||
                                    saving_ || phase_ == WifiPhase::Connecting;
            if (disconnect) {
                result.actions.push_back(WifiAction::simple(WifiActionType::DisconnectSta));
            }
            result.actions.push_back(WifiAction::simple(WifiActionType::StopSetupServices));

            const bool has_stored = !stored_.ssid.empty();
            pending_ = WifiCredentials{};
            active_ = WifiCredentials{};
            clearAttemptState();
            clearPortalState();
            failed_ssid_.clear();
            ip_.clear();
            error_.clear();
            phase_ = has_stored ? WifiPhase::Offline : WifiPhase::NotConfigured;
            // Idle is checked first: if both deadlines have passed, inactivity
            // was the first condition reached (activity keeps idle fresh, so
            // only the hard cap fires while the phone is still polling).
            result.notice = idle_expired ? WifiNotice::SetupIdleTimeout
                                         : WifiNotice::SetupHardCapTimeout;
            return result;
        }
        if (in_flight_ && !saving_ &&
            now_us - attempt_started_us_ >= config_.connect_timeout_us) {
            return attemptFailed(now_us, true, true);
        }
        return result;
    }

    if (retry_pending_ && now_us >= retry_at_us_) {
        retry_pending_ = false;
        in_flight_ = true;
        attempt_started_us_ = now_us;
        error_.clear();
        if (retry_apply_config_) {
            retry_apply_config_ = false;
            result.actions.push_back(
                WifiAction::withCredentials(WifiActionType::ApplyStaConfig, active_));
        }
        pushConnect(result);
        result.attempt = attempt_;
        return result;
    }
    if (in_flight_ && now_us - attempt_started_us_ >= config_.connect_timeout_us) {
        return attemptFailed(now_us, true, true);
    }
    return result;
}
