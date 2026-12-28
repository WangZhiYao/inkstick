#pragma once

#include "app_platform.h"
#include "ui_renderer.h"

// Production AppPlatform adapter: wraps HAL input/display/sensors/sound/power.
class EspPlatform : public AppPlatform {
public:
    explicit EspPlatform(UiRenderer &renderer);

    int64_t nowUs() override;
    bool waitEvent(InputEvent &event, TapPoint &tap, uint32_t timeout_ms) override;
    void completeEvent(InputEvent event) override;
    void clearSleepRequest() override;
    void setInputBusy(bool busy) override;
    bool present(const AppView &view) override;
    void displayStandby() override;
    bool soundEnabled() override;
    bool setSoundEnabled(bool enabled) override;
    void playSound(SoundCue cue) override;
    SensorSnapshot readSensors(bool full) override;
    bool readOrientation(Orientation &orientation) override;
    void delayMs(uint32_t ms) override;
    uint32_t randomBelow(uint32_t n) override;
    void enterDeepSleep() override;
    void powerOff() override;

private:
    UiRenderer &renderer_;
};
