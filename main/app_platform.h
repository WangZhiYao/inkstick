#pragma once

#include "app_types.h"

// Port between the deep App module and the hardware/UI world. Production
// adapter: EspPlatform (HAL display/input/sensors/sound/power). Host tests
// provide an in-memory fake, so screen transitions, refresh bookkeeping and
// power sequences are testable without an ESP32.
class AppPlatform {
public:
    virtual ~AppPlatform() = default;

    virtual int64_t nowUs() = 0;

    // Blocks up to timeout_ms for an input event. Returns false on timeout.
    virtual bool waitEvent(InputEvent &event, TapPoint &tap, uint32_t timeout_ms) = 0;
    virtual void completeEvent(InputEvent event) = 0;
    virtual void clearSleepRequest() = 0;
    // Input guard for non-event work (boot, automatic refresh, sleep/power-off
    // page paints): drops new input and invalidates queued input until false.
    // OrientationChanged / EnterDeepSleep are not blocked.
    virtual void setInputBusy(bool busy) = 0;

    // Renders the view to the e-paper and refreshes. Returns false on failure.
    virtual bool present(const AppView &view) = 0;
    virtual void displayStandby() = 0;

    virtual bool soundEnabled() = 0;
    virtual bool setSoundEnabled(bool enabled) = 0;
    virtual void playSound(SoundCue cue) = 0;

    // full=false reads battery + charger only (MENU status strip / power-off
    // page). full=true also reads SHT40 and IMU (DEVICE page).
    virtual SensorSnapshot readSensors(bool full) = 0;

    virtual bool readOrientation(Orientation &orientation) = 0;

    virtual void delayMs(uint32_t ms) = 0;
    virtual uint32_t randomBelow(uint32_t n) = 0;

    // Production implementations do not return (deep sleep / power latch off).
    virtual void enterDeepSleep() = 0;
    virtual void powerOff() = 0;
};
