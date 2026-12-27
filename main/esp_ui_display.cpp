#include "ui_display.h"

#include <cstdint>
#include <memory>

#include "app_types.h"
#include "canvas.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "sticky_display.h"

// Production UiDisplay adapter: the logical 2bpp framebuffer lives in PSRAM
// (96,000 bytes), while the panel framebuffer belongs to sticky_display. The
// renderer blits the rotated logical frame into the panel canvas and asks this
// adapter for a four-gray or monochrome full refresh.
namespace {

constexpr char kTag[] = "ink.display";

class EspUiDisplay final : public UiDisplay {
public:
    EspUiDisplay() = default;
    ~EspUiDisplay() override
    {
        if (logical_ != nullptr) {
            heap_caps_free(logical_);
            logical_ = nullptr;
        }
    }

    bool init()
    {
        logical_ = static_cast<uint8_t *>(
            heap_caps_malloc(kLogicalBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (logical_ == nullptr) {
            ESP_LOGE(kTag, "Failed to allocate %u-byte logical framebuffer in PSRAM",
                     static_cast<unsigned>(kLogicalBytes));
            return false;
        }
        panel_ = sticky_display_canvas();
        if (panel_ == nullptr) {
            ESP_LOGE(kTag, "Panel canvas unavailable; sticky_display_init() must run first");
            heap_caps_free(logical_);
            logical_ = nullptr;
            return false;
        }
        return true;
    }

    uint8_t *logicalBuffer() override { return logical_; }
    Canvas *panelCanvas() override { return panel_; }

    bool refresh(bool gray4) override
    {
        const esp_err_t err =
            gray4 ? sticky_display_refresh() : sticky_display_refresh_monochrome();
        if (err != ESP_OK) {
            ESP_LOGE(kTag, "%s refresh failed: %s", gray4 ? "gray4" : "monochrome",
                     esp_err_to_name(err));
            return false;
        }
        return true;
    }

    const char *lastRefreshMode() override
    {
        return sticky_display_last_refresh_mode();
    }

private:
    uint8_t *logical_ = nullptr;
    Canvas *panel_ = nullptr;
};

}  // namespace

std::unique_ptr<UiDisplay> createUiDisplay()
{
    auto display = std::make_unique<EspUiDisplay>();
    if (!display->init()) {
        return nullptr;
    }
    return display;
}
