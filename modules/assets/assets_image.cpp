#include "assets_image.h"

#include <array>
#include <cstring>

namespace {

uint16_t readU16(const uint8_t *p)
{
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) |
                                 (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t readU32(const uint8_t *p)
{
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

bool fail(const char **error, const char *message)
{
    if (error != nullptr) {
        *error = message;
    }
    return false;
}

const std::array<uint32_t, 256> &crcTable()
{
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> rows{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t value = i;
            for (int bit = 0; bit < 8; ++bit) {
                value = (value & 1U) != 0U ? (value >> 1) ^ 0xEDB88320U : value >> 1;
            }
            rows[i] = value;
        }
        return rows;
    }();
    return table;
}

}  // namespace

namespace assets_image {

uint32_t crc32(const uint8_t *data, size_t size)
{
    if (data == nullptr || size == 0) {
        return 0;
    }
    const std::array<uint32_t, 256> &table = crcTable();
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0; i < size; ++i) {
        crc = table[(crc ^ data[i]) & 0xFFU] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFU;
}

bool read_header(const uint8_t *header, size_t header_size, size_t *total_size,
                 const char **error)
{
    if (header == nullptr || header_size < kHeaderBytes) {
        return fail(error, "truncated INKA header");
    }
    if (std::memcmp(header, "INKA", 4) != 0) {
        return fail(error, "bad INKA magic (assets partition not flashed?)");
    }
    if (header[4] != kVersion) {
        return fail(error, "unsupported INKA version");
    }
    const int entry_count = header[5];
    if (entry_count <= 0 || entry_count > kMaxEntries) {
        return fail(error, "invalid INKA entry count");
    }
    if (readU16(header + 6) != 0U) {
        return fail(error, "non-zero INKA reserved field");
    }
    const uint32_t declared = readU32(header + 8);
    const uint64_t table_end =
        static_cast<uint64_t>(kHeaderBytes) +
        static_cast<uint64_t>(entry_count) * static_cast<uint64_t>(kEntryBytes);
    if (static_cast<uint64_t>(declared) < table_end) {
        return fail(error, "INKA total_size smaller than header/table");
    }
    if (total_size != nullptr) {
        *total_size = static_cast<size_t>(declared);
    }
    return true;
}

bool parse(const uint8_t *image, size_t image_size, Image &out, const char **error)
{
    out = Image{};
    if (image == nullptr) {
        return fail(error, "null INKA image");
    }
    size_t declared = 0;
    if (!read_header(image, image_size, &declared, error)) {
        return false;
    }
    if (declared > image_size) {
        return fail(error, "INKA image shorter than declared total_size");
    }

    const int entry_count = image[5];
    const uint64_t table_end =
        static_cast<uint64_t>(kHeaderBytes) +
        static_cast<uint64_t>(entry_count) * static_cast<uint64_t>(kEntryBytes);
    uint64_t cursor = table_end;
    int previous_id = 0;
    Image candidate;
    candidate.data = image;
    candidate.size = declared;
    candidate.entry_count = entry_count;

    for (int i = 0; i < entry_count; ++i) {
        const uint8_t *rec =
            image + kHeaderBytes + kEntryBytes * static_cast<size_t>(i);
        const int id = rec[0];
        if (id <= previous_id) {
            return fail(error, "INKA entry ids not strictly increasing");
        }
        previous_id = id;
        if (rec[1] != 0U || rec[2] != 0U || rec[3] != 0U) {
            return fail(error, "non-zero INKA entry reserved field");
        }
        const uint32_t offset = readU32(rec + 4);
        const uint32_t size = readU32(rec + 8);
        const uint32_t expected_crc = readU32(rec + 12);
        if (size == 0U) {
            return fail(error, "INKA entry has zero size");
        }
        if ((offset % kPayloadAlignment) != 0U) {
            return fail(error, "INKA entry offset is not aligned");
        }
        if (static_cast<uint64_t>(offset) < table_end) {
            return fail(error, "INKA entry overlaps header/table");
        }
        if (static_cast<uint64_t>(offset) < cursor) {
            return fail(error, "INKA entries overlap or are out of order");
        }
        const uint64_t end = static_cast<uint64_t>(offset) + static_cast<uint64_t>(size);
        if (end > declared) {
            return fail(error, "INKA entry extends past image size");
        }
        if (crc32(image + offset, size) != expected_crc) {
            return fail(error, "INKA entry CRC32 mismatch");
        }
        candidate.entries[i].id = static_cast<EntryId>(id);
        candidate.entries[i].data = image + offset;
        candidate.entries[i].size = size;
        cursor = end;
    }

    out = candidate;
    return true;
}

const Entry *find(const Image &image, EntryId id)
{
    for (int i = 0; i < image.entry_count && i < kMaxEntries; ++i) {
        if (image.entries[i].id == id) {
            return &image.entries[i];
        }
    }
    return nullptr;
}

}  // namespace assets_image
