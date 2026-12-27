#pragma once

// Lightweight shared helpers for the UI host tests (geometry, frame store,
// assets, renderer). Header-only and free of Canvas/UiDisplay so every test can
// include it independently; see tests/host/run_tests.sh for compile commands.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

inline int g_failures = 0;

#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) {                                                            \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                                         \
        }                                                                         \
    } while (0)

#define CHECK_EQ(actual, expected)                                                \
    do {                                                                          \
        const auto a_ = (actual);                                                 \
        const auto e_ = (expected);                                               \
        if (!(a_ == e_)) {                                                        \
            std::fprintf(stderr, "FAIL %s:%d: %s == %s\n", __FILE__, __LINE__,   \
                         #actual, #expected);                                     \
            ++g_failures;                                                         \
        }                                                                         \
    } while (0)

#define CHECK_NE(actual, expected)                                                \
    do {                                                                          \
        const auto a_ = (actual);                                                 \
        const auto e_ = (expected);                                               \
        if (a_ == e_) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s != %s\n", __FILE__, __LINE__,   \
                         #actual, #expected);                                     \
            ++g_failures;                                                         \
        }                                                                         \
    } while (0)

#define CHECK_STR_EQ(actual, expected)                                            \
    do {                                                                          \
        const char *a_ = (actual);                                                \
        const char *e_ = (expected);                                              \
        const bool same_ = (a_ == nullptr && e_ == nullptr) ||                    \
                           (a_ != nullptr && e_ != nullptr &&                     \
                            std::strcmp(a_, e_) == 0);                            \
        if (!same_) {                                                             \
            std::fprintf(stderr, "FAIL %s:%d: %s == %s (got %s, want %s)\n",      \
                         __FILE__, __LINE__, #actual, #expected,                  \
                         a_ != nullptr ? a_ : "(null)",                           \
                         e_ != nullptr ? e_ : "(null)");                          \
            ++g_failures;                                                         \
        }                                                                         \
    } while (0)

inline int frameStride(int width)
{
    return (width + 3) / 4;
}

// 2bpp Canvas packing: MSB-first, two bits per pixel; 0=Black, 3=White.
inline uint8_t pixelAtRaw(const uint8_t *frame, int width, int x, int y)
{
    const uint8_t byte =
        frame[static_cast<size_t>(y) * static_cast<size_t>(frameStride(width)) +
              static_cast<size_t>(x >> 2)];
    return static_cast<uint8_t>((byte >> ((3 - (x & 3)) * 2)) & 0x03U);
}

inline uint8_t pixelAt(const uint8_t *frame, int width, int height, int x, int y)
{
    if (frame == nullptr || x < 0 || y < 0 || x >= width || y >= height) {
        return 0xFFU;  // sentinel: out of bounds
    }
    return pixelAtRaw(frame, width, x, y);
}

inline void setPixelAt(uint8_t *frame, int width, int height, int x, int y, uint8_t value)
{
    if (frame == nullptr || x < 0 || y < 0 || x >= width || y >= height) {
        return;
    }
    uint8_t *ptr = frame + static_cast<size_t>(y) * static_cast<size_t>(frameStride(width)) +
                   static_cast<size_t>(x >> 2);
    const uint8_t shift = static_cast<uint8_t>((3 - (x & 3)) * 2);
    *ptr = static_cast<uint8_t>((*ptr & ~(0x03U << shift)) | ((value & 0x03U) << shift));
}

inline int countRegion(const uint8_t *frame, int width, int height, int x0, int y0,
                       int x1, int y1, int counts[4])
{
    counts[0] = 0;
    counts[1] = 0;
    counts[2] = 0;
    counts[3] = 0;
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            const uint8_t value = pixelAt(frame, width, height, x, y);
            if (value < 4) {
                ++counts[value];
            }
        }
    }
    return counts[0] + counts[1] + counts[2] + counts[3];
}

inline double blackFraction(const uint8_t *frame, int width, int height, int x0, int y0,
                            int x1, int y1)
{
    int counts[4] = {0, 0, 0, 0};
    const int total = countRegion(frame, width, height, x0, y0, x1, y1, counts);
    return total > 0 ? static_cast<double>(counts[0]) / static_cast<double>(total) : 0.0;
}

inline double whiteFraction(const uint8_t *frame, int width, int height, int x0, int y0,
                            int x1, int y1)
{
    int counts[4] = {0, 0, 0, 0};
    const int total = countRegion(frame, width, height, x0, y0, x1, y1, counts);
    return total > 0 ? static_cast<double>(counts[3]) / static_cast<double>(total) : 0.0;
}

inline bool frameEqual(const uint8_t *a, const uint8_t *b, size_t bytes)
{
    return a != nullptr && b != nullptr && std::memcmp(a, b, bytes) == 0;
}

inline bool regionsEqual(const uint8_t *a, int a_width, int ax, int ay, const uint8_t *b,
                         int b_width, int bx, int by, int width, int height)
{
    if (a == nullptr || b == nullptr || width <= 0 || height <= 0 || ax < 0 || ay < 0 ||
        bx < 0 || by < 0) {
        return false;
    }
    for (int dy = 0; dy < height; ++dy) {
        for (int dx = 0; dx < width; ++dx) {
            if (pixelAtRaw(a, a_width, ax + dx, ay + dy) !=
                pixelAtRaw(b, b_width, bx + dx, by + dy)) {
                return false;
            }
        }
    }
    return true;
}

// Independent parser/decoder for the real .rle blobs (used to cross-check
// assets.cpp / ui_renderer.cpp against the frame layout in assets_manifest.h).
struct RawFrameBlob {
    const uint8_t *start = nullptr;
    const uint8_t *end = nullptr;
    const uint8_t *data = nullptr;
    int count = 0;
    uint32_t frame_size = 0;
    std::vector<uint32_t> offsets;
};

inline uint32_t readLe32(const uint8_t *p)
{
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

inline bool parseRawBlob(const uint8_t *start, const uint8_t *end, RawFrameBlob &blob)
{
    blob = RawFrameBlob{};
    if (start == nullptr || end == nullptr || end <= start) {
        return false;
    }
    const size_t total = static_cast<size_t>(end - start);
    if (total < 12 || std::memcmp(start, "INKF", 4) != 0 || start[4] != 1U ||
        start[6] != 0U || start[7] != 0U) {
        return false;
    }
    const int count = start[5];
    const uint32_t frame_size = readLe32(start + 8);
    if (count <= 0 || count > 64 || frame_size != 96000U) {
        return false;
    }
    const size_t header = 12U + 4U * static_cast<size_t>(count + 1);
    if (total < header) {
        return false;
    }
    blob.start = start;
    blob.end = end;
    blob.count = count;
    blob.frame_size = frame_size;
    blob.data = start + header;
    blob.offsets.resize(static_cast<size_t>(count + 1));
    for (int i = 0; i <= count; ++i) {
        blob.offsets[static_cast<size_t>(i)] = readLe32(start + 12U + 4U * static_cast<size_t>(i));
    }
    const uint32_t data_bytes = static_cast<uint32_t>(total - header);
    if (blob.offsets[0] != 0U || blob.offsets[static_cast<size_t>(count)] != data_bytes) {
        return false;
    }
    for (int i = 1; i <= count; ++i) {
        if (blob.offsets[static_cast<size_t>(i)] <= blob.offsets[static_cast<size_t>(i - 1)]) {
            return false;
        }
    }
    return true;
}

inline bool decodeRawFrame(const RawFrameBlob &blob, int index, std::vector<uint8_t> &out)
{
    if (blob.data == nullptr || index < 0 || index >= blob.count) {
        return false;
    }
    const uint8_t *p = blob.data + blob.offsets[static_cast<size_t>(index)];
    const uint8_t *end = blob.data + blob.offsets[static_cast<size_t>(index + 1)];
    out.assign(96000U, 0U);
    size_t pos = 0;
    while (p < end) {
        if (static_cast<size_t>(end - p) < 2U) {
            return false;
        }
        const uint8_t run = p[0];
        const uint8_t value = p[1];
        p += 2;
        if (run == 0 || pos + run > out.size()) {
            return false;
        }
        std::memset(out.data() + pos, value, run);
        pos += run;
    }
    return pos == out.size();
}

inline int finishTest(const char *name)
{
    if (g_failures != 0) {
        std::fprintf(stderr, "%s: %d failure(s)\n", name, g_failures);
        return 1;
    }
    std::printf("%s: all checks passed\n", name);
    return 0;
}
