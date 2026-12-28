#pragma once

#include <cstdint>

#include "esp_err.h"

class Canvas;

// Embedded RLE frame blob, format (little-endian):
//   magic[4]="INKF", version u8=1, count u8, reserved u16=0,
//   frame_size u32=96000, offsets[count+1] u32, then RLE streams.
// Every frame is 96,000 bytes of 2bpp Canvas data:
//   800x480 landscape (stride 200) or 480x800 portrait (stride 120).
// Each RLE stream is a sequence of (run, value) byte pairs where run is 1..255
// and value is replicated verbatim into the 2bpp framebuffer.
//
// count may be up to 64; offsets has count+1 entries (offsets[0] == 0 and
// offsets[count] == RLE data size).
struct FrameStore {
    static constexpr int kMaxFrames = 64;

    const uint8_t *data = nullptr;
    int count = 0;
    uint32_t offsets[kMaxFrames + 1] = {};
};

// Validates the blob header, reserved field, frame size, count (1..64), offset
// table and RLE stream boundaries. On failure `store` is left untouched (a
// previously initialized store remains usable; a default store stays invalid).
esp_err_t frame_store_init(FrameStore &store, const uint8_t *start, const uint8_t *end,
                           const char *name);

int frame_store_count(const FrameStore &store);

// Decodes frame `index` into the supplied Canvas (96,000 bytes, 2bpp, 800x480 or
// 480x800). Returns an error without completing the frame on malformed RLE;
// callers must not refresh the panel after a failure.
esp_err_t frame_store_render(const FrameStore &store, int index, Canvas &canvas);
