#include "frame_store.h"

#include <cstdint>
#include <cstring>

#include "canvas.h"
#include "esp_log.h"

namespace {

constexpr char kTag[] = "ink.frames";

constexpr size_t kFrameBytes = 96000;  // 800x480 or 480x800 at 2bpp
constexpr size_t kHeaderBytes = 12;
constexpr uint8_t kFormatVersion = 1U;
constexpr uint16_t kReservedField = 0U;

uint16_t read_u16(const uint8_t *p)
{
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) |
                                 (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t read_u32(const uint8_t *p)
{
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

bool isSupportedCanvas(const Canvas &canvas)
{
    if (canvas.data() == nullptr) {
        return false;
    }
    const uint16_t width = canvas.width();
    const uint16_t height = canvas.height();
    if (width == 800 && height == 480) {
        return canvas.stride() == 200;
    }
    if (width == 480 && height == 800) {
        return canvas.stride() == 120;
    }
    return false;
}

}  // namespace

esp_err_t frame_store_init(FrameStore &store, const uint8_t *start, const uint8_t *end,
                           const char *name)
{
    const char *label = name != nullptr ? name : "(unnamed)";
    if (start == nullptr || end == nullptr || end <= start) {
        ESP_LOGE(kTag, "%s: empty blob", label);
        return ESP_ERR_INVALID_ARG;
    }
    const size_t total = static_cast<size_t>(end - start);
    if (total < kHeaderBytes) {
        ESP_LOGE(kTag, "%s: blob too small (%u)", label, static_cast<unsigned>(total));
        return ESP_ERR_INVALID_SIZE;
    }
    if (std::memcmp(start, "INKF", 4) != 0 || start[4] != kFormatVersion) {
        ESP_LOGE(kTag, "%s: bad magic/version", label);
        return ESP_ERR_INVALID_STATE;
    }
    const uint16_t reserved = read_u16(start + 6);
    const int count = start[5];
    const uint32_t frame_size = read_u32(start + 8);
    if (count <= 0 || count > FrameStore::kMaxFrames || frame_size != kFrameBytes ||
        reserved != kReservedField) {
        ESP_LOGE(kTag, "%s: count=%d frame_size=%u reserved=%u", label, count,
                 static_cast<unsigned>(frame_size), static_cast<unsigned>(reserved));
        return ESP_ERR_INVALID_STATE;
    }

    const size_t table_bytes = 4U * static_cast<size_t>(count + 1);
    const size_t header = kHeaderBytes + table_bytes;
    if (total < header) {
        ESP_LOGE(kTag, "%s: truncated offset table", label);
        return ESP_ERR_INVALID_SIZE;
    }
    // Compare as uint64_t so the check is meaningful on 64-bit hosts without
    // triggering -Wtype-limits on the 32-bit ESP32 target (where size_t is 32
    // bits); offsets are u32 in the blob format.
    const uint64_t payload_bytes =
        static_cast<uint64_t>(total) - static_cast<uint64_t>(header);
    if (payload_bytes > 0xFFFFFFFFULL) {
        ESP_LOGE(kTag, "%s: RLE payload too large (%llu)", label,
                 static_cast<unsigned long long>(payload_bytes));
        return ESP_ERR_INVALID_SIZE;
    }
    const uint32_t data_bytes = static_cast<uint32_t>(payload_bytes);

    // Build the candidate in a local so a malformed offset table can never
    // partially overwrite an already-initialized store.
    FrameStore candidate;
    candidate.data = start + header;
    candidate.count = count;
    uint32_t previous = 0;
    for (int i = 0; i <= count; ++i) {
        const uint32_t offset = read_u32(start + kHeaderBytes + 4U * static_cast<size_t>(i));
        if (offset > data_bytes) {
            ESP_LOGE(kTag, "%s: offset %d (%u) beyond RLE data (%u)", label, i,
                     static_cast<unsigned>(offset), static_cast<unsigned>(data_bytes));
            return ESP_ERR_INVALID_SIZE;
        }
        if (i == 0) {
            if (offset != 0) {
                ESP_LOGE(kTag, "%s: first offset is %u, expected 0", label,
                         static_cast<unsigned>(offset));
                return ESP_ERR_INVALID_SIZE;
            }
        } else {
            if (offset <= previous) {
                ESP_LOGE(kTag, "%s: offsets not increasing at %d (%u <= %u)", label, i,
                         static_cast<unsigned>(offset), static_cast<unsigned>(previous));
                return ESP_ERR_INVALID_SIZE;
            }
            const uint32_t length = offset - previous;
            if ((length & 1U) != 0U) {
                // Every RLE stream is a sequence of (run, value) byte pairs.
                ESP_LOGE(kTag, "%s: frame %d has odd RLE stream length %u", label, i - 1,
                         static_cast<unsigned>(length));
                return ESP_ERR_INVALID_SIZE;
            }
        }
        candidate.offsets[i] = offset;
        previous = offset;
    }
    if (candidate.offsets[count] != data_bytes) {
        ESP_LOGE(kTag, "%s: offset table ends at %u, RLE data is %u bytes", label,
                 static_cast<unsigned>(candidate.offsets[count]),
                 static_cast<unsigned>(data_bytes));
        return ESP_ERR_INVALID_SIZE;
    }

    store = candidate;
    ESP_LOGI(kTag, "%s: %d frames, %u bytes RLE", label, count,
             static_cast<unsigned>(data_bytes));
    return ESP_OK;
}

int frame_store_count(const FrameStore &store)
{
    return store.count;
}

esp_err_t frame_store_render(const FrameStore &store, int index, Canvas &canvas)
{
    if (store.data == nullptr || store.count <= 0 || store.count > FrameStore::kMaxFrames ||
        index < 0 || index >= store.count) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!isSupportedCanvas(canvas)) {
        ESP_LOGE(kTag, "canvas is not a 96,000-byte 800x480/480x800 frame (stride %u * height %u)",
                 static_cast<unsigned>(canvas.stride()),
                 static_cast<unsigned>(canvas.height()));
        return ESP_ERR_INVALID_STATE;
    }

    // Guard against a manually constructed / stale FrameStore before taking
    // pointer differences for the RLE stream.
    const uint32_t begin = store.offsets[index];
    const uint32_t finish = store.offsets[index + 1];
    const uint32_t limit = store.offsets[store.count];
    if (begin > finish || finish > limit) {
        ESP_LOGE(kTag, "invalid frame bounds at %d (%u..%u, blob %u)", index,
                 static_cast<unsigned>(begin), static_cast<unsigned>(finish),
                 static_cast<unsigned>(limit));
        return ESP_ERR_INVALID_ARG;
    }
    if (((finish - begin) & 1U) != 0U) {
        ESP_LOGE(kTag, "frame %d has odd RLE stream length %u", index,
                 static_cast<unsigned>(finish - begin));
        return ESP_ERR_INVALID_SIZE;
    }

    const uint8_t *p = store.data + begin;
    const uint8_t *end = store.data + finish;
    uint8_t *out = canvas.data();
    size_t pos = 0;
    while (p < end) {
        if (static_cast<size_t>(end - p) < 2U) {
            ESP_LOGE(kTag, "frame %d: truncated RLE pair", index);
            return ESP_ERR_INVALID_SIZE;
        }
        const uint8_t run = p[0];
        const uint8_t value = p[1];
        p += 2;
        if (run == 0 || pos + run > kFrameBytes) {
            ESP_LOGE(kTag, "corrupt RLE at frame %d / %u (run %u)", index,
                     static_cast<unsigned>(pos), static_cast<unsigned>(run));
            return ESP_ERR_INVALID_SIZE;
        }
        std::memset(out + pos, value, run);
        pos += run;
    }
    if (pos != kFrameBytes) {
        ESP_LOGE(kTag, "frame %d decoded %u bytes, expected %u", index,
                 static_cast<unsigned>(pos), static_cast<unsigned>(kFrameBytes));
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}
