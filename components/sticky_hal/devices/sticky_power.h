#pragma once

// Logs whether this boot followed deep sleep.
void sticky_power_log_wakeup_reason();

// Waits for the AI button release, configures it as the wake source, preserves
// the board power latch, and enters deep sleep. This function does not return.
[[noreturn]] void sticky_power_enter_deep_sleep();

// True power-off from SETTINGS > POWER OFF: waits for AI release, powers down
// the peripherals, releases PWR_HOLD/PWR_LOCK and enters deep sleep. On battery
// the board powers off; on USB it may remain in deep sleep until AI wakes it or
// USB is unplugged. This function does not return.
[[noreturn]] void sticky_power_power_off();
