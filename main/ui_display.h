#pragma once

#include <cstdint>
#include <memory>

class Canvas;

// Adapter seam for the e-paper panel. Production adapter: EspUiDisplay (HAL
// sticky_display); host tests can use a buffer-backed fake.
class UiDisplay {
public:
    virtual ~UiDisplay() = default;

    // 96,000-byte 2bpp logical framebuffer supplied by the adapter (PSRAM on
    // the device, heap buffer in tests).
    virtual uint8_t *logicalBuffer() = 0;

    // 800x480 panel canvas (the 180-degree rotation is handled in refresh).
    virtual Canvas *panelCanvas() = 0;

    // Refreshes the panel: gray4=true -> four-gray full refresh; false ->
    // black-and-white full refresh. Returns false on failure.
    virtual bool refresh(bool gray4) = 0;

    virtual const char *lastRefreshMode() = 0;
};

std::unique_ptr<UiDisplay> createUiDisplay();
