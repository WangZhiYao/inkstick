#pragma once

// Captive-portal DNS responder task shared by the WiFi setup portal and the
// TIME settings portal. Pure reply construction lives in captive_dns.*;
// this adapter only owns the UDP socket and FreeRTOS task.
class CaptiveDnsServer {
public:
    CaptiveDnsServer();
    ~CaptiveDnsServer();
    CaptiveDnsServer(const CaptiveDnsServer &) = delete;
    CaptiveDnsServer &operator=(const CaptiveDnsServer &) = delete;

    // Starts the UDP:53 task. Returns false when the socket/task cannot start;
    // safe to call repeatedly (returns true when already running).
    bool start();
    // Stops the task with a bounded wait. Safe to call repeatedly.
    void stop();
    bool running() const;

private:
    struct Impl;
    Impl *impl_ = nullptr;
};
