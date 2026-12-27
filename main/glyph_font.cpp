#include "glyph_font.h"

#include <cstdint>
#include <cstring>
#include <vector>

#include "esp_log.h"

namespace {

constexpr char kTag[] = "ink.glyphs";

constexpr uint8_t kVersion = 1;
constexpr size_t kHeaderBytes = 8;
constexpr size_t kFontHeaderBytes = 4;
constexpr size_t kGlyphRecordBytes = 20;
constexpr int kMaxGlyphsPerFont = 160;

extern "C" {
extern const uint8_t dashboard_glyphs_bin_start[] asm("_binary_dashboard_glyphs_bin_start");
extern const uint8_t dashboard_glyphs_bin_end[] asm("_binary_dashboard_glyphs_bin_end");
}

struct Glyph {
    uint32_t codepoint = 0;
    int16_t xoff = 0;
    int16_t yoff = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    uint16_t advance16 = 0;
    const uint8_t *bitmap = nullptr;
};

struct FontSet {
    bool loaded = false;
    std::vector<Glyph> glyphs;
};

FontSet s_fonts[static_cast<size_t>(GlyphFont::Count)];
bool s_ready = false;

uint16_t readLe16(const uint8_t *p)
{
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) |
                                 (static_cast<uint16_t>(p[1]) << 8));
}

int16_t readLeI16(const uint8_t *p)
{
    return static_cast<int16_t>(readLe16(p));
}

uint32_t readLe32(const uint8_t *p)
{
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

size_t glyphBytes(const Glyph &g)
{
    const size_t stride = (static_cast<size_t>(g.width) + 3U) / 4U;
    return stride * static_cast<size_t>(g.height);
}

const Glyph *findGlyph(const FontSet &set, uint32_t codepoint)
{
    for (const Glyph &glyph : set.glyphs) {
        if (glyph.codepoint == codepoint) return &glyph;
    }
    return nullptr;
}

const Glyph *resolveGlyph(const FontSet &set, uint32_t codepoint)
{
    const Glyph *glyph = findGlyph(set, codepoint);
    if (glyph != nullptr) return glyph;
    return findGlyph(set, static_cast<uint32_t>('?'));
}

// Minimal UTF-8 decoder for the small character set used here (ASCII plus
// U+00B0 degree sign and U+00B7 middle dot).
uint32_t nextCodepoint(const char *text, size_t &index)
{
    const unsigned char c0 = static_cast<unsigned char>(text[index]);
    if (c0 < 0x80) {
        ++index;
        return c0;
    }
    if ((c0 & 0xE0U) == 0xC0U) {
        const unsigned char c1 = static_cast<unsigned char>(text[index + 1]);
        if (c1 == 0) {
            ++index;
            return 0xFFFDU;
        }
        const uint32_t cp = ((c0 & 0x1FU) << 6) | (c1 & 0x3FU);
        index += 2;
        return cp;
    }
    // Unsupported longer sequences: consume one byte and return replacement.
    ++index;
    return 0xFFFDU;
}

bool parseAtlas()
{
    const uint8_t *start = dashboard_glyphs_bin_start;
    const uint8_t *end = dashboard_glyphs_bin_end;
    if (start == nullptr || end == nullptr || end <= start) {
        ESP_LOGE(kTag, "glyph blob unavailable");
        return false;
    }
    const size_t total = static_cast<size_t>(end - start);
    if (total < kHeaderBytes || std::memcmp(start, "INKG", 4) != 0 ||
        start[4] != kVersion) {
        ESP_LOGE(kTag, "bad glyph header (size=%u)", static_cast<unsigned>(total));
        return false;
    }
    const int font_count = start[5];
    if (font_count != static_cast<int>(GlyphFont::Count)) {
        ESP_LOGE(kTag, "glyph font count %d (want %d)", font_count,
                 static_cast<int>(GlyphFont::Count));
        return false;
    }

    size_t offset = kHeaderBytes;
    for (int f = 0; f < font_count; ++f) {
        if (offset + kFontHeaderBytes > total) {
            ESP_LOGE(kTag, "truncated glyph font header");
            return false;
        }
        const uint8_t id = start[offset];
        const int glyph_count = start[offset + 1];
        offset += kFontHeaderBytes;
        if (id >= static_cast<uint8_t>(GlyphFont::Count) || glyph_count < 0 ||
            glyph_count > kMaxGlyphsPerFont) {
            ESP_LOGE(kTag, "invalid glyph font id=%u count=%d", id, glyph_count);
            return false;
        }
        if (s_fonts[id].loaded) {
            ESP_LOGE(kTag, "duplicate glyph font id=%u", id);
            return false;
        }
        if (offset + static_cast<size_t>(glyph_count) * kGlyphRecordBytes > total) {
            ESP_LOGE(kTag, "truncated glyph table for font %u", id);
            return false;
        }
        FontSet &set = s_fonts[id];
        set.glyphs.clear();
        set.glyphs.reserve(static_cast<size_t>(glyph_count));
        for (int i = 0; i < glyph_count; ++i) {
            const uint8_t *rec = start + offset;
            Glyph glyph;
            glyph.codepoint = readLe32(rec);
            glyph.xoff = readLeI16(rec + 4);
            glyph.yoff = readLeI16(rec + 6);
            glyph.width = readLe16(rec + 8);
            glyph.height = readLe16(rec + 10);
            glyph.advance16 = readLe16(rec + 12);
            const uint32_t bitmap_offset = readLe32(rec + 16);
            offset += kGlyphRecordBytes;
            if (glyph.width > 512 || glyph.height > 512) {
                ESP_LOGE(kTag, "glyph %u too large (%ux%u)", glyph.codepoint,
                         static_cast<unsigned>(glyph.width),
                         static_cast<unsigned>(glyph.height));
                return false;
            }
            const size_t bytes = glyphBytes(glyph);
            if (bytes > 0) {
                if (bitmap_offset > total || bytes > total - bitmap_offset) {
                    ESP_LOGE(kTag, "glyph %u bitmap out of bounds", glyph.codepoint);
                    return false;
                }
                glyph.bitmap = start + bitmap_offset;
            }
            set.glyphs.push_back(glyph);
        }
        set.loaded = true;
    }
    return true;
}

}  // namespace

bool glyph_font_init()
{
    if (s_ready) return true;
    for (FontSet &set : s_fonts) {
        set = FontSet{};
    }
    if (!parseAtlas()) {
        for (FontSet &set : s_fonts) {
            set = FontSet{};
        }
        s_ready = false;
        return false;
    }
    s_ready = true;
    return true;
}

bool glyph_font_ready()
{
    return s_ready;
}

int glyph_text_width(GlyphFont font, const char *text)
{
    if (!s_ready || text == nullptr) return 0;
    const size_t font_id = static_cast<size_t>(font);
    if (font_id >= static_cast<size_t>(GlyphFont::Count) || !s_fonts[font_id].loaded) {
        return 0;
    }
    const FontSet &set = s_fonts[font_id];
    size_t index = 0;
    int pen16 = 0;
    while (text[index] != '\0') {
        const uint32_t cp = nextCodepoint(text, index);
        const Glyph *glyph = resolveGlyph(set, cp);
        if (glyph != nullptr) pen16 += glyph->advance16;
    }
    return (pen16 + 8) / 16;
}

bool glyph_draw_text(Canvas &canvas, GlyphFont font, int x, int y, const char *text,
                     GrayLevel color)
{
    if (!s_ready || text == nullptr) return false;
    const size_t font_id = static_cast<size_t>(font);
    if (font_id >= static_cast<size_t>(GlyphFont::Count) || !s_fonts[font_id].loaded) {
        return false;
    }
    const FontSet &set = s_fonts[font_id];
    const int target = static_cast<int>(color);
    size_t index = 0;
    int pen16 = 0;
    while (text[index] != '\0') {
        const uint32_t cp = nextCodepoint(text, index);
        const Glyph *glyph = resolveGlyph(set, cp);
        if (glyph == nullptr) continue;
        if (glyph->width > 0 && glyph->height > 0 && glyph->bitmap != nullptr) {
            const int pen_x = x + (pen16 + 8) / 16;
            const int gx = pen_x + glyph->xoff;
            const int gy = y + glyph->yoff;
            const size_t stride = (static_cast<size_t>(glyph->width) + 3U) / 4U;
            for (int row = 0; row < glyph->height; ++row) {
                for (int col = 0; col < glyph->width; ++col) {
                    const uint8_t byte = glyph->bitmap[static_cast<size_t>(row) * stride +
                                                       static_cast<size_t>(col >> 2)];
                    const int mask =
                        (byte >> ((3 - (col & 3)) * 2)) & 0x03;
                    if (mask == 0) continue;
                    const int value = mask < target ? mask : target;
                    canvas.draw_pixel(gx + col, gy + row,
                                      static_cast<GrayLevel>(value));
                }
            }
        }
        pen16 += glyph->advance16;
    }
    return true;
}
