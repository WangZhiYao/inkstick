#include "assets.h"

#include <cstdint>

#include "assets_image.h"
#include "esp_log.h"
#include "esp_partition.h"

// Production adapter: the read-only RLE frames and DASHBOARD glyph atlas live
// in the `assets` data partition (partitions.csv: type data, subtype 0x40,
// label "assets", 0x820000/0x1000000) as one INKA image built by
// tools/pack_assets.py. Map only the declared image size and keep the mapping
// for the lifetime of the firmware; FrameStore and glyph bitmaps point into
// the mapped flash directly.
namespace {

constexpr char kTag[] = "ink.assets";
constexpr char kPartitionLabel[] = "assets";
constexpr uint8_t kAssetsSubtype = 0x40;

}  // namespace

esp_err_t assets_init()
{
    const esp_partition_t *partition = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, static_cast<esp_partition_subtype_t>(kAssetsSubtype),
        kPartitionLabel);
    if (partition == nullptr) {
        ESP_LOGE(kTag,
                 "assets partition not found; flash the current partition table and "
                 "assets image (idf.py flash)");
        return ESP_ERR_NOT_FOUND;
    }

    uint8_t header[assets_image::kMaxHeaderBytes] = {};
    const size_t read_size = partition->size < sizeof(header)
                                 ? static_cast<size_t>(partition->size)
                                 : sizeof(header);
    esp_err_t err = esp_partition_read(partition, 0, header, read_size);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "assets partition header read failed: %s", esp_err_to_name(err));
        return err;
    }
    size_t image_size = 0;
    const char *reason = nullptr;
    if (!assets_image::read_header(header, read_size, &image_size, &reason) ||
        image_size > partition->size) {
        ESP_LOGE(kTag,
                 "assets partition holds no valid image (%s); build and flash "
                 "build/assets.bin (idf.py flash)",
                 reason != nullptr ? reason : "declared image exceeds partition size");
        return ESP_ERR_INVALID_STATE;
    }

    const void *mapped = nullptr;
    esp_partition_mmap_handle_t handle = 0;
    err = esp_partition_mmap(partition, 0, image_size, ESP_PARTITION_MMAP_DATA, &mapped,
                             &handle);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "assets partition mmap failed (%u bytes): %s",
                 static_cast<unsigned>(image_size), esp_err_to_name(err));
        return err;
    }
    err = assets_init_from_image(static_cast<const uint8_t *>(mapped), image_size);
    if (err != ESP_OK) {
        esp_partition_munmap(handle);
        return err;
    }
    ESP_LOGI(kTag, "assets partition mapped: %u bytes", static_cast<unsigned>(image_size));
    return ESP_OK;
}
