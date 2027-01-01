#pragma once

#include <memory>

#include "wifi_setup.h"

// Production ESP-IDF implementation of the WifiService seam. The concrete
// adapter is defined in wifi_esp.cpp; createWifiService() (declared in
// wifi_setup.h) returns an instance of this class.
class WifiEsp final : public WifiService {
public:
    WifiEsp();
    ~WifiEsp() override;
    WifiEsp(const WifiEsp &) = delete;
    WifiEsp &operator=(const WifiEsp &) = delete;

    bool init() override;
    void poll() override;
    WifiInfo info() const override;
    bool rssi(int &dbm) const override;
    bool startBleSetup(const BleSetupRequest &request = BleSetupRequest{}) override;
    void cancelSetup() override;
    bool reconnect() override;
    bool forget() override;
    void shutdown() override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
