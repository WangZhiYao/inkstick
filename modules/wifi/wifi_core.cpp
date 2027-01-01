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

WifiEvent WifiEvent::bleCredReceived(std::string ssid, std::string password)
{
    WifiEvent event;
    event.type = WifiEventType::BleCredReceived;
    event.creds.ssid = std::move(ssid);
    event.creds.password = std::move(password);
    return event;
}

WifiEvent WifiEvent::bleCredFailed()
{
    WifiEvent event;
    event.type = WifiEventType::BleCredFailed;
    return event;
}

WifiEvent WifiEvent::bleConnected(std::string ip, std::string token)
{
    WifiEvent event;
    event.type = WifiEventType::BleConnected;
    event.ip = std::move(ip);
    event.token = std::move(token);
    return event;
}

WifiEvent WifiEvent::bleSecureSession()
{
    WifiEvent event;
    event.type = WifiEventType::BleSecureSession;
    return event;
}

WifiEvent WifiEvent::bleTokenIssued()
{
    WifiEvent event;
    event.type = WifiEventType::BleTokenIssued;
    return event;
}

WifiEvent WifiEvent::bleStoreFailedIssued()
{
    WifiEvent event;
    event.type = WifiEventType::BleStoreFailedIssued;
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

WifiAction WifiAction::saveCredentials(const WifiCredentials &creds, const std::string &token)
{
    WifiAction action;
    action.type = WifiActionType::SaveCredentials;
    action.creds = creds;
    action.token = token;
    return action;
}

WifiCore::WifiCore(WifiCoreConfig config) : config_(config)
{
    if (config_.max_attempts < 1) config_.max_attempts = 1;
}

void WifiCore::setBleName(std::string ble_name)
{
    ble_name_ = std::move(ble_name);
}

void WifiCore::pushConnect(WifiResult &result)
{
    ++connect_generation_;
    result.actions.push_back(WifiAction::simple(WifiActionType::ConnectSta));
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
    pending_token_.clear();
}

void WifiCore::clearBleState()
{
    ble_active_ = false;
    external_power_ = false;
    secure_session_ = false;
    token_ready_ = false;
    token_issued_ = false;
    save_failed_ble_ = false;
    store_failed_served_ = false;
    pin_.clear();
    ble_started_us_ = 0;
    ble_last_activity_us_ = 0;
    ble_connected_us_ = 0;
    token_issued_us_ = 0;
    save_failed_us_ = 0;
    store_failed_served_us_ = 0;
}

std::string WifiCore::displaySsid() const
{
    switch (phase_) {
    case WifiPhase::NotConfigured:
        return std::string();
    case WifiPhase::Connecting:
    case WifiPhase::Connected:
        return active_.ssid.empty() ? stored_.ssid : active_.ssid;
    case WifiPhase::Offline:
        return stored_.ssid;
    case WifiPhase::BleSetup:
        return std::string();
    case WifiPhase::BleConnecting:
        return active_.ssid;
    case WifiPhase::BleFailed:
        return std::string();
    }
    return std::string();
}

WifiInfo WifiCore::info() const
{
    WifiInfo out;
    out.phase = phase_;
    out.ssid = displaySsid();
    // IP is only ever exposed in Connected; pending GOT_IP while saving is not.
    out.ip = (phase_ == WifiPhase::Connected) ? ip_ : std::string();
    out.error = error_;
    // The pairing PIN is only visible while the BLE session is active
    // (including the token-grace tail of Connected).
    out.pin = ble_active_ ? pin_ : std::string();
    out.ble_name = ble_name_;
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
    clearBleState();
    shutdown_done_ = false;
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
    clearBleState();
    ip_.clear();
    error_ = kWifiErrorSetup;
    phase_ = stored_.ssid.empty() ? WifiPhase::NotConfigured : WifiPhase::Offline;
    return result;
}

// ---------------------------------------------------------------------------
// BLE pairing session commands
// ---------------------------------------------------------------------------

WifiResult WifiCore::startBleSetup(int64_t now_us, bool external_power, std::string pin)
{
    WifiResult result;
    if (shutdown_done_) {
        result.ok = false;
        return result;
    }
    if (ble_active_) {
        if (phase_ == WifiPhase::BleSetup || phase_ == WifiPhase::BleConnecting ||
            phase_ == WifiPhase::BleFailed) {
            // Already provisioning: idempotent, no state change, no new PIN/SRP.
            return result;
        }
        if (phase_ == WifiPhase::Connected) {
            error_ = kWifiErrorForgetFirst;
        } else {
            error_ = kWifiErrorBusy;
        }
        result.ok = false;
        result.notice = WifiNotice::BleStartRejected;
        return result;
    }
    if (phase_ == WifiPhase::Connected) {
        error_ = kWifiErrorForgetFirst;
        result.ok = false;
        result.notice = WifiNotice::BleStartRejected;
        return result;
    }
    if (phase_ == WifiPhase::Connecting) {
        error_ = kWifiErrorBusy;
        result.ok = false;
        result.notice = WifiNotice::BleStartRejected;
        return result;
    }
    if (phase_ != WifiPhase::NotConfigured && phase_ != WifiPhase::Offline) {
        // Defensive: Ble* phases without an active session are not reachable.
        result.ok = false;
        result.notice = WifiNotice::BleStartRejected;
        return result;
    }

    clearAttemptState();
    clearBleState();
    pending_ = WifiCredentials{};
    active_ = WifiCredentials{};
    ip_.clear();
    error_.clear();

    phase_ = WifiPhase::BleSetup;
    ble_active_ = true;
    external_power_ = external_power;
    pin_ = std::move(pin);
    ble_started_us_ = now_us;
    ble_last_activity_us_ = now_us;

    result.actions.push_back(WifiAction::simple(WifiActionType::StartBleServices));
    result.notice = WifiNotice::BleStarted;
    return result;
}

WifiResult WifiCore::onBleStartFailed()
{
    WifiResult result;
    if (shutdown_done_ || !ble_active_) {
        result.ok = false;
        return result;
    }
    clearBleState();
    clearAttemptState();
    pending_ = WifiCredentials{};
    active_ = WifiCredentials{};
    ip_.clear();
    error_ = kWifiErrorSetup;
    phase_ = stored_.ssid.empty() ? WifiPhase::NotConfigured : WifiPhase::Offline;
    result.actions.push_back(WifiAction::simple(WifiActionType::StopBleServices));
    result.ok = false;
    result.notice = WifiNotice::BleStartFailed;
    return result;
}

WifiResult WifiCore::cancelSetup()
{
    WifiResult result;
    if (shutdown_done_) return result;
    if (phase_ == WifiPhase::Connected) {
        // The link is already up (possibly in the token-grace tail): never
        // clobber a connected session. No-op.
        result.notice = WifiNotice::CancelIgnoredConnected;
        return result;
    }
    if (!ble_active_) {
        // No BLE session: cancelSetup must not disturb a plain Connecting /
        // Offline / NotConfigured state.
        return result;
    }

    const bool was_connecting = phase_ == WifiPhase::BleConnecting;
    const bool save_failed_grace = save_failed_ble_;
    result.actions.push_back(WifiAction::simple(WifiActionType::StopBleServices));
    if (was_connecting || save_failed_grace) {
        result.actions.push_back(WifiAction::simple(WifiActionType::DisconnectSta));
    }

    clearBleState();
    clearAttemptState();
    pending_ = WifiCredentials{};
    active_ = WifiCredentials{};
    ip_.clear();
    error_.clear();
    phase_ = stored_.ssid.empty() ? WifiPhase::NotConfigured : WifiPhase::Offline;
    result.notice = WifiNotice::BleCancelled;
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
    if (ble_active_) {
        error_ = kWifiErrorBusy;
        result.ok = false;
        result.notice = WifiNotice::ReconnectRejected;
        return result;
    }
    if (stored_.ssid.empty()) {
        error_ = kWifiErrorNoCredentials;
        result.ok = false;
        result.notice = WifiNotice::ReconnectRejected;
        return result;
    }

    // If a link is up or an attempt is in flight, disconnect first and let the
    // resulting STA_DISCONNECTED event (or the bounded fallback timeout) start
    // the fresh attempt. This keeps the old disconnect event from being
    // mistaken for a failure of the new attempt.
    const bool await_disconnect = phase_ == WifiPhase::Connected || in_flight_ || awaiting_disconnect_;

    pending_ = WifiCredentials{};
    ip_.clear();
    error_.clear();
    saving_ = false;
    retry_pending_ = false;
    retry_apply_config_ = false;
    active_ = stored_;

    if (await_disconnect) result.actions.push_back(WifiAction::simple(WifiActionType::DisconnectSta));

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
    const bool was_ble = ble_active_;
    const bool disconnect = phase_ == WifiPhase::Connected || in_flight_ || awaiting_disconnect_ ||
                            was_ble;

    if (was_ble) result.actions.push_back(WifiAction::simple(WifiActionType::StopBleServices));
    if (disconnect) result.actions.push_back(WifiAction::simple(WifiActionType::DisconnectSta));
    result.actions.push_back(WifiAction::simple(WifiActionType::ClearStaConfig));

    stored_ = WifiCredentials{};
    pending_ = WifiCredentials{};
    active_ = WifiCredentials{};
    clearAttemptState();
    clearBleState();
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

    if (ble_active_) {
        result.actions.push_back(WifiAction::simple(WifiActionType::StopBleServices));
    }
    result.actions.push_back(WifiAction::simple(WifiActionType::StopWifiDriver));

    pending_ = WifiCredentials{};
    active_ = WifiCredentials{};
    clearAttemptState();
    clearBleState();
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

    in_flight_ = false;
    retry_pending_ = false;
    pending_ip_.clear();
    pending_token_.clear();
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

WifiResult WifiCore::onSaveResult(bool saved, int64_t now_us)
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
        pending_token_.clear();
        phase_ = WifiPhase::Connected;
        error_.clear();
        clearAttemptState();
        token_ready_ = true;
        token_issued_ = false;
        token_issued_us_ = 0;
        ble_connected_us_ = now_us;
        ble_last_activity_us_ = now_us;
        // A BLE-established link gets its own generation so the post-session
        // link check and later driver events are distinguishable.
        ++connect_generation_;
        result.notice = WifiNotice::StaConnected;
    } else {
        // Do not commit pending credentials/token: old stored credentials and
        // the old device token stay. Keep the BLE session + STA link up for the
        // STORE_FAILED grace so the token endpoint can report the failure;
        // finishSaveFailedGrace() stops BLE + disconnects STA after the
        // response is served (or after the 30 s cap).
        phase_ = stored_.ssid.empty() ? WifiPhase::NotConfigured : WifiPhase::Offline;
        error_ = kWifiErrorSave;
        pending_ = WifiCredentials{};
        active_ = WifiCredentials{};
        ip_.clear();
        clearAttemptState();
        token_ready_ = false;
        token_issued_ = false;
        token_issued_us_ = 0;
        save_failed_ble_ = true;
        store_failed_served_ = false;
        save_failed_us_ = now_us;
        store_failed_served_us_ = 0;
        result.notice = WifiNotice::SaveFailed;
    }
    return result;
}

WifiResult WifiCore::handleEvent(const WifiEvent &event, int64_t now_us)
{
    WifiResult result;
    if (shutdown_done_) return result;

    const bool driver_event =
        event.type == WifiEventType::StaDisconnected || event.type == WifiEventType::GotIp;
    if (driver_event) {
        // During a BLE session the network_provisioning manager owns the STA:
        // its driver events must never reach the plain STA state machine.
        if (ble_active_) return result;
        if (event.generation != 0 && event.generation != connect_generation_) {
            // Late event from a previous association (e.g. GOT_IP arriving
            // after a new attempt, or a duplicate disconnect after the
            // reconnect ack already started attempt 1).
            return result;
        }
    } else if (!ble_active_) {
        if (event.type == WifiEventType::BleCredReceived) {
            result.notice = WifiNotice::BleCredsIgnored;
        }
        return result;
    }

    switch (event.type) {
    case WifiEventType::GotIp: {
        if (phase_ != WifiPhase::Connecting || !in_flight_ || saving_ ||
            awaiting_disconnect_ || active_.ssid.empty()) {
            // Stale/duplicate GOT_IP (e.g. arrived after cancel or after the
            // attempt already failed): ignore.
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
        // Stale disconnect: Offline/NotConfigured, or a duplicate during the
        // retry delay. Never let it disturb current state.
        return result;
    }

    case WifiEventType::BleSecureSession: {
        secure_session_ = true;
        ble_last_activity_us_ = now_us;
        return result;
    }

    case WifiEventType::BleCredReceived: {
        if ((phase_ != WifiPhase::BleSetup && phase_ != WifiPhase::BleFailed) ||
            event.creds.ssid.empty()) {
            result.notice = WifiNotice::BleCredsIgnored;
            return result;
        }
        pending_ = event.creds;
        active_ = event.creds;
        phase_ = WifiPhase::BleConnecting;
        error_.clear();
        ip_.clear();
        saving_ = false;
        token_ready_ = false;
        token_issued_ = false;
        pending_ip_.clear();
        pending_token_.clear();
        ble_last_activity_us_ = now_us;
        result.notice = WifiNotice::BleCredsAccepted;
        return result;
    }

    case WifiEventType::BleCredFailed: {
        // Accept from BleSetup too: a filtered/invalid CRED_RECV must not
        // leave the adapter stuck in BleSetup after the manager gave up.
        if (phase_ != WifiPhase::BleSetup && phase_ != WifiPhase::BleConnecting) {
            return result;
        }
        phase_ = WifiPhase::BleFailed;
        error_ = kWifiErrorConnect;
        active_ = WifiCredentials{};
        pending_ = WifiCredentials{};
        saving_ = false;
        token_ready_ = false;
        token_issued_ = false;
        pending_ip_.clear();
        pending_token_.clear();
        ble_last_activity_us_ = now_us;
        result.actions.push_back(WifiAction::simple(WifiActionType::ResetBleProvisioningState));
        result.notice = WifiNotice::BleCredFailed;
        return result;
    }

    case WifiEventType::BleConnected: {
        if (phase_ != WifiPhase::BleConnecting || active_.ssid.empty() || saving_) {
            return result;
        }
        saving_ = true;
        pending_ = active_;
        pending_ip_ = event.ip;
        pending_token_ = event.token;
        ble_last_activity_us_ = now_us;
        result.actions.push_back(WifiAction::saveCredentials(pending_, event.token));
        return result;
    }

    case WifiEventType::BleTokenIssued: {
        if (phase_ != WifiPhase::Connected || !token_ready_ || token_issued_) {
            return result;
        }
        token_issued_ = true;
        token_issued_us_ = now_us;
        ble_last_activity_us_ = now_us;
        result.notice = WifiNotice::BleTokenIssued;
        return result;
    }

    case WifiEventType::BleStoreFailedIssued: {
        if (!save_failed_ble_ || store_failed_served_) {
            return result;
        }
        store_failed_served_ = true;
        store_failed_served_us_ = now_us;
        result.notice = WifiNotice::BleStoreFailedServed;
        return result;
    }
    }
    return result;
}

// ---------------------------------------------------------------------------
// Timers
// ---------------------------------------------------------------------------

void WifiCore::stopBleSession(WifiResult &result, WifiNotice notice,
                              bool disconnect_if_connecting)
{
    const bool was_connected = phase_ == WifiPhase::Connected;
    const bool was_connecting = phase_ == WifiPhase::BleConnecting;

    result.actions.push_back(WifiAction::simple(WifiActionType::StopBleServices));
    if (disconnect_if_connecting && was_connecting) {
        result.actions.push_back(WifiAction::simple(WifiActionType::DisconnectSta));
    }
    clearBleState();

    if (was_connected) {
        // Token-grace tail of a successful pairing: the link, stored
        // credentials and IP stay untouched. A transient rejection error from
        // an online RECONNECT/SET UP attempt during the grace tail is cleared
        // so it cannot linger on the Connected page after BLE stops. Other
        // errors (e.g. a failed FORGET NVS erase) are preserved.
        if (error_ == kWifiErrorBusy || error_ == kWifiErrorForgetFirst) {
            error_.clear();
        }
        result.notice = notice;
        return;
    }

    pending_ = WifiCredentials{};
    active_ = WifiCredentials{};
    clearAttemptState();
    ip_.clear();
    error_.clear();
    phase_ = stored_.ssid.empty() ? WifiPhase::NotConfigured : WifiPhase::Offline;
    result.notice = notice;
}

void WifiCore::finishSaveFailedGrace(WifiResult &result, WifiNotice notice)
{
    result.actions.push_back(WifiAction::simple(WifiActionType::StopBleServices));
    result.actions.push_back(WifiAction::simple(WifiActionType::DisconnectSta));
    clearBleState();
    phase_ = stored_.ssid.empty() ? WifiPhase::NotConfigured : WifiPhase::Offline;
    error_ = kWifiErrorSave;
    result.notice = notice;
}

WifiResult WifiCore::poll(int64_t now_us)
{
    WifiResult result;
    if (shutdown_done_) return result;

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

    if (ble_active_) {
        // Save-failed grace: the token endpoint serves STORE_FAILED while BLE
        // stays up; stop ~500 ms after it was served, or 30 s after the failure
        // when it was never fetched.
        if (save_failed_ble_) {
            if (store_failed_served_ &&
                now_us >= store_failed_served_us_ + config_.ble_token_stop_delay_us) {
                finishSaveFailedGrace(result, WifiNotice::BleStoreFailedStop);
                return result;
            }
            if (!store_failed_served_ &&
                now_us - save_failed_us_ >= config_.ble_token_timeout_us) {
                finishSaveFailedGrace(result, WifiNotice::BleStoreFailedTimeout);
                return result;
            }
        }
        // Battery-powered sessions have an inactivity limit (exempt once the
        // secure session is up) plus a hard cap; USB sessions have no limit.
        if (!external_power_) {
            if (!secure_session_ &&
                now_us - ble_last_activity_us_ >= config_.ble_idle_timeout_us) {
                stopBleSession(result, WifiNotice::BleIdleTimeout, true);
                return result;
            }
            if (now_us - ble_started_us_ >= config_.ble_hard_cap_us) {
                stopBleSession(result, WifiNotice::BleHardCapTimeout, true);
                return result;
            }
        }

        // Device-token grace: stop ~500 ms after the token was fetched, or
        // 30 s after Connected if it never was. The link stays Connected.
        if (phase_ == WifiPhase::Connected && token_ready_) {
            if (token_issued_ &&
                now_us >= token_issued_us_ + config_.ble_token_stop_delay_us) {
                stopBleSession(result, WifiNotice::BleTokenStop, true);
                return result;
            }
            if (!token_issued_ &&
                now_us - ble_connected_us_ >= config_.ble_token_timeout_us) {
                stopBleSession(result, WifiNotice::BleTokenTimeout, true);
                return result;
            }
        }
        // Still active: while BLE is up the manager owns the STA, so the plain
        // retry / in-flight timers below must not run.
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
