#pragma once

#include <cstddef>
#include <cstdint>

// Read-only assets partition image (INKA container). The image is built at
// build time by tools/pack_assets.py and flashed to the `assets` partition;
// the production adapter mmaps it and hands the mapped bytes to
// assets_init_from_image(). Host tests build the same image and parse it from
// an in-memory buffer.
//
// Format (little-endian), kept in sync with tools/pack_assets.py:
//   header (12 B): magic[4]="INKA", version u8=1, entry_count u8 (1..8),
//                  reserved u16=0, total_size u32 (container bytes without
//                  trailing flash padding)
//   entry table (entry_count * 16 B) at offset 12:
//                  id u8, reserved[3]=0, offset u32 (from image start),
//                  size u32, crc32 u32 (IEEE 802.3, zlib.crc32)
//   payloads:      non-overlapping, in entry-table order, 4-byte aligned
//                  offsets; the packer aligns them to 64 bytes.
//
// Entry ids: 1 = lightday.rle (INKF), 2 = ui.rle (INKF),
//            3 = dashboard_glyphs.bin (INKG).
namespace assets_image {

constexpr size_t kHeaderBytes = 12;
constexpr size_t kEntryBytes = 16;
constexpr int kMaxEntries = 8;
constexpr size_t kMaxHeaderBytes =
    kHeaderBytes + kEntryBytes * static_cast<size_t>(kMaxEntries);
constexpr uint8_t kVersion = 1U;
constexpr size_t kPayloadAlignment = 4U;

enum class EntryId : uint8_t {
    DeckRle = 1,
    UiRle = 2,
    GlyphAtlas = 3,
};

struct Entry {
    EntryId id = EntryId::DeckRle;
    const uint8_t *data = nullptr;
    uint32_t size = 0;
};

struct Image {
    const uint8_t *data = nullptr;
    size_t size = 0;
    int entry_count = 0;
    Entry entries[kMaxEntries] = {};
};

// Parses/validates only the 12-byte header. `header` must contain at least
// kHeaderBytes bytes (the partition adapter passes the fixed-size prefix it
// read from flash). On success writes the declared container size so the
// caller knows how many bytes to mmap.
bool read_header(const uint8_t *header, size_t header_size, size_t *total_size,
                 const char **error);

// Fully validates the image (header, entry table, bounds/order, per-entry
// CRC32) and fills `out`. `image_size` may be larger than the declared
// container size (e.g. a whole partition); trailing padding is ignored.
bool parse(const uint8_t *image, size_t image_size, Image &out, const char **error);

const Entry *find(const Image &image, EntryId id);

uint32_t crc32(const uint8_t *data, size_t size);

}  // namespace assets_image
