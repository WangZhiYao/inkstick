#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "wifi_core.h"

// BLE provisioning transport wrapper (private to modules/wifi).
//
// Owns the espressif/network_provisioning manager in NETWORK_PROV_MODE_SESSION_ONLY
// with the BLE (NimBLE) scheme, Security2 SRP6a (fixed username "inkpost" and a
// per-session six-digit PIN), the custom "device-token" endpoint, and the small
// amount of state shared between the protocomm/manager tasks and the main task:
//   - CRED_SUCCESS -> atomic flag (the main task reads the netif IP + makes the
//     token and feeds WifiCore::handleEvent(bleConnected)),
//   - device-token handler -> atomic token_issued / store_failed_issued flags,
//   - token state (NotReady / Ready / StoreFailed) guarded by a mutex.
//
// All manager lifecycle calls (start/stop/reset) happen on the main task.
// NETWORK_PROV_END only logs; only stop() deinitializes the manager (and thus
// tears down the BLE transport). Nothing here logs the PIN, the token or the
// WiFi password; the endpoint handler itself performs no logging at all.
class BleProv {
public:
    enum class TokenState : uint8_t { NotReady, Ready, StoreFailed };

    using EventSink = std::function<void(const WifiEvent &)>;

    BleProv();
    ~BleProv();
    BleProv(const BleProv &) = delete;
    BleProv &operator=(const BleProv &) = delete;

    // Thread-safe sink that enqueues events for the main-task pump. Must be set
    // before start(); the BLE/manager event callbacks only ever call it.
    void setEventSink(EventSink sink);
    void setDeviceId(std::string device_id);

    // Starts the manager + BLE transport + provisioning endpoints. Generates a
    // fresh random salt and SRP verifier for `pin`. Returns false after rolling
    // back any partially started state (manager deinit, salt/verifier freed,
    // token state cleared). Must be called from the main task.
    bool start(const std::string &ble_name, const std::string &pin);
    // Deinitializes the manager (stops BLE), frees salt/verifier, clears the
    // token state. Idempotent; main task only.
    void stop();

    bool managerInited() const;

    // ---- main-task helpers -------------------------------------------------
    // CRED_SUCCESS signal. The callback only sets the flag (no netif access,
    // no token generation, no credential logging).
    bool credSuccessPending() const;
    void clearCredSuccess();
    // One-shot token-issued signal set by the endpoint handler.
    bool takeTokenIssued();
    // One-shot STORE_FAILED-served signal set by the endpoint handler.
    bool takeStoreFailedIssued();

    // ---- token state (mutex protected; the endpoint only reads it) --------
    void setTokenReady(const std::string &token);
    void setTokenStoreFailed();
    void clearToken();

    // Reset the provisioning state machine after a failed credential attempt
    // so the phone can retry in the same BLE session.
    void resetProvisioningState();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
