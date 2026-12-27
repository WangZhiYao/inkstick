#pragma once

#include <cstdint>

struct FontGlyph {
    // One 16-bit bitmap per glyph column; bit N = row N (bit 0 = top row).
    uint16_t columns[5];
};

// 5x9 cell: rows 0..6 hold the glyph body (baseline on row 6), rows 7..8 are
// reserved for descenders (g j p q y and , ;) so they hang below the
// baseline with a visible two-row tail instead of being squeezed flat.
constexpr uint8_t kFontWidth = 5;
constexpr uint8_t kFontHeight = 9;
constexpr uint8_t kFontSpacing = 1;

// Returns a compact 5x9 glyph. Unsupported characters use the '?' glyph.
const FontGlyph &font_get_glyph(char character);
