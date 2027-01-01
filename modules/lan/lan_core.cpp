#include "lan_core.h"

#include <chrono>
#include <mutex>
#include <string>
#include <utility>

namespace {

LanHttpResponse errorResponse(int status, const char *error, const std::string &reason)
{
    LanHttpResponse response;
    response.status = status;
    response.body = lanErrorJson(error);
    response.reason = reason;
    return response;
}

}  // namespace

LanCore::LanCore(LanIdentity identity) : identity_(std::move(identity))
{
    status_.identity = identity_;
}

void LanCore::refreshToken(const std::string &token)
{
    token_cache_.refresh(token);
}

void LanCore::clearToken()
{
    token_cache_.clear();
}

void LanCore::poll(const LanObservation &observation, const TimeConfig &config,
                   bool &has_pending_config, TimeConfig &pending_config)
{
    has_pending_config = false;
    std::lock_guard<std::mutex> lock(mutex_);
    status_.identity = identity_;
    status_.observed = observation;
    config_ = config;
    if (pending_valid_ && !pending_taken_ && !shutting_down_) {
        pending_taken_ = true;
        pending_config = pending_config_;
        has_pending_config = true;
    }
}

void LanCore::completeTimeConfig(bool ok, const std::string &error,
                                 const TimeConfig &applied)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (ok) {
        config_ = applied;
    }
    if (pending_valid_ && pending_taken_) {
        pending_ok_ = ok;
        pending_error_ = error;
        pending_applied_ = applied;
        pending_done_ = true;
        cv_.notify_all();
    }
}

void LanCore::shutdown()
{
    token_cache_.clear();
    std::lock_guard<std::mutex> lock(mutex_);
    shutting_down_ = true;
    cv_.notify_all();
}

bool LanCore::shuttingDown() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return shutting_down_;
}

LanHttpResponse LanCore::handle(const LanHttpRequest &request, uint32_t timeout_ms)
{
    const bool is_get_status =
        request.method == kLanMethodGet && request.path == kLanPathStatus;
    const bool is_get_time =
        request.method == kLanMethodGet && request.path == kLanPathTimeConfig;
    const bool is_put_time =
        request.method == kLanMethodPut && request.path == kLanPathTimeConfig;
    if (!is_get_status && !is_get_time && !is_put_time) {
        return errorResponse(404, kLanErrorNotFound, "not_found");
    }
    if (!request.has_token_header || !token_cache_.authorize(request.token)) {
        return errorResponse(401, kLanErrorUnauthorized, "unauthorized");
    }
    if (is_get_status) {
        LanStatus snapshot;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            snapshot = status_;
        }
        LanHttpResponse response;
        response.status = 200;
        response.body = lanStatusJson(snapshot);
        response.reason = "ok";
        return response;
    }
    if (is_get_time) {
        TimeConfig config;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            config = config_;
        }
        LanHttpResponse response;
        response.status = 200;
        response.body = lanTimeConfigJson(config);
        response.reason = "ok";
        return response;
    }

    TimeConfig parsed;
    std::string error;
    if (!parseLanTimeConfigJson(request.body, parsed, error)) {
        return errorResponse(400, error.c_str(), error);
    }
    return handleTimePut(parsed, timeout_ms);
}

LanHttpResponse LanCore::handleTimePut(const TimeConfig &config, uint32_t timeout_ms)
{
    std::unique_lock<std::mutex> lock(mutex_);
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    if (!cv_.wait_until(lock, deadline,
                        [this] { return !pending_valid_ || shutting_down_; })) {
        return errorResponse(500, kLanErrorSettingsNotSaved, "busy");
    }
    if (shutting_down_) {
        return errorResponse(500, kLanErrorSettingsNotSaved, "shutdown");
    }

    pending_valid_ = true;
    pending_taken_ = false;
    pending_done_ = false;
    pending_ok_ = false;
    pending_error_.clear();
    pending_config_ = config;
    pending_applied_ = TimeConfig{};

    const bool completed = cv_.wait_until(lock, deadline, [this] {
        return pending_done_ || shutting_down_;
    });
    if (!completed || shutting_down_) {
        const bool stopped = shutting_down_;
        pending_valid_ = false;
        pending_taken_ = false;
        pending_done_ = false;
        pending_ok_ = false;
        pending_error_.clear();
        pending_config_ = TimeConfig{};
        pending_applied_ = TimeConfig{};
        lock.unlock();
        cv_.notify_all();
        return errorResponse(500, kLanErrorSettingsNotSaved,
                             stopped ? "shutdown" : "timeout");
    }

    const bool ok = pending_ok_;
    const std::string error = pending_error_;
    const TimeConfig applied = pending_applied_;
    pending_valid_ = false;
    pending_taken_ = false;
    pending_done_ = false;
    pending_ok_ = false;
    pending_error_.clear();
    pending_config_ = TimeConfig{};
    pending_applied_ = TimeConfig{};
    lock.unlock();
    cv_.notify_all();

    if (ok) {
        LanHttpResponse response;
        response.status = 200;
        response.body = lanTimeConfigJson(applied);
        response.reason = "ok";
        return response;
    }
    if (error == kTimeErrorOffset || error == kTimeErrorNtp || error == kTimeErrorRefresh) {
        return errorResponse(400, error.c_str(), error);
    }
    return errorResponse(500, kLanErrorSettingsNotSaved, "settings_not_saved");
}
