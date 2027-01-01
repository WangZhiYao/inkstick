// Host tests for the pre-rendered Bebas/Oswald glyph atlas used by the DASHBOARD
// page (modules/assets/glyph_font.cpp + modules/assets/dashboard_glyphs.bin).

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "canvas.h"
#include "glyph_font.h"

extern "C" {
extern const uint8_t dashboard_glyphs_bin_start[]
    asm("_binary_dashboard_glyphs_bin_start");
extern const uint8_t dashboard_glyphs_bin_end[] asm("_binary_dashboard_glyphs_bin_end");
}

namespace {

int g_failures = 0;

#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) {                                                            \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                                         \
        }                                                                         \
    } while (0)

int countNonBlack(const std::vector<uint8_t> &frame, int width, int height)
{
    int count = 0;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const uint8_t byte =
                frame[static_cast<size_t>(y) * static_cast<size_t>((width + 3) / 4) +
                      static_cast<size_t>(x >> 2)];
            const int value = (byte >> ((3 - (x & 3)) * 2)) & 0x03;
            if (value != 0) ++count;
        }
    }
    return count;
}

int maxPixel(const std::vector<uint8_t> &frame, int width, int height, int x0, int y0,
             int x1, int y1)
{
    (void)height;
    int max_value = 0;
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            const uint8_t byte =
                frame[static_cast<size_t>(y) * static_cast<size_t>((width + 3) / 4) +
                      static_cast<size_t>(x >> 2)];
            const int value = (byte >> ((3 - (x & 3)) * 2)) & 0x03;
            if (value > max_value) max_value = value;
        }
    }
    return max_value;
}

void testAtlasLoads()
{
    const auto atlasStart = dashboard_glyphs_bin_start;
    const size_t atlasSize = static_cast<size_t>(dashboard_glyphs_bin_end - atlasStart);
    CHECK(glyph_font_init_from_atlas(atlasStart, atlasSize));
    CHECK(glyph_font_ready());
    CHECK(glyph_font_init_from_atlas(atlasStart, atlasSize));  // idempotent re-init

    CHECK(glyph_text_width(GlyphFont::BebasTimeLand, "20:03") > 200);
    CHECK(glyph_text_width(GlyphFont::BebasTimePort, "20:03") > 200);
    CHECK(glyph_text_width(GlyphFont::BebasTimePort, "20:03") <
          glyph_text_width(GlyphFont::BebasTimeLand, "20:03"));
    CHECK(glyph_text_width(GlyphFont::BebasTimeLand, "--:--") > 100);
    CHECK(glyph_text_width(GlyphFont::BebasValueLand, "22.4°C") > 80);
    CHECK(glyph_text_width(GlyphFont::BebasValuePort, "46 %RH") > 80);
    CHECK(glyph_text_width(GlyphFont::Oswald16, "SATURDAY  ·  2026-12-26") > 100);
    CHECK(glyph_text_width(GlyphFont::Oswald16, "WEEK 52  ·  DAY 360") > 80);
    CHECK(glyph_text_width(GlyphFont::Oswald18, "SATURDAY  ·  2026-12-26") > 100);
    CHECK(glyph_text_width(GlyphFont::Oswald12, "REFRESH 5 MIN  ·  NTP SYNCED") > 100);
    CHECK(glyph_text_width(GlyphFont::Oswald12, "USB") > 0);
    // Unknown characters fall back to '?' instead of making width zero.
    CHECK(glyph_text_width(GlyphFont::Oswald12, "é") > 0);
    CHECK(glyph_text_width(GlyphFont::Count, "20:03") == 0);
}

void testDrawing()
{
    std::vector<uint8_t> frame(800 * 480 / 4, 0);
    Canvas canvas(800, 480, frame.data(), frame.size());

    CHECK(glyph_draw_text(canvas, GlyphFont::BebasTimeLand, 32, 46, "20:03",
                          GrayLevel::White));
    const int time_pixels = countNonBlack(frame, 800, 480);
    CHECK(time_pixels > 2000);
    CHECK(maxPixel(frame, 800, 480, 0, 0, 800, 480) == 3);

    // Different time text must change the frame.
    std::vector<uint8_t> other(800 * 480 / 4, 0);
    Canvas other_canvas(800, 480, other.data(), other.size());
    CHECK(glyph_draw_text(other_canvas, GlyphFont::BebasTimeLand, 32, 46, "21:03",
                          GrayLevel::White));
    CHECK(std::memcmp(frame.data(), other.data(), frame.size()) != 0);

    // LightGray text is capped at GrayLevel::LightGray (2), never white.
    std::vector<uint8_t> gray(800 * 480 / 4, 0);
    Canvas gray_canvas(800, 480, gray.data(), gray.size());
    CHECK(glyph_draw_text(gray_canvas, GlyphFont::Oswald16, 38, 264,
                          "SATURDAY  ·  2026-12-26", GrayLevel::LightGray));
    CHECK(countNonBlack(gray, 800, 480) > 100);
    CHECK(maxPixel(gray, 800, 480, 0, 0, 800, 480) <= 2);

    CHECK(!glyph_draw_text(canvas, GlyphFont::Count, 0, 0, "x", GrayLevel::White));
    CHECK(!glyph_draw_text(canvas, GlyphFont::BebasTimeLand, 0, 0, nullptr,
                           GrayLevel::White));
}

void testInvalidAtlasKeepsPriorState()
{
    CHECK(!glyph_font_init_from_atlas(nullptr, 0));
    std::vector<uint8_t> bad(dashboard_glyphs_bin_start, dashboard_glyphs_bin_end);
    bad[0] = 'X';
    CHECK(!glyph_font_init_from_atlas(bad.data(), bad.size()));
    CHECK(glyph_font_ready());
    CHECK(glyph_text_width(GlyphFont::BebasTimeLand, "20:03") > 200);
}

}  // namespace

int main()
{
    testAtlasLoads();
    testDrawing();
    testInvalidAtlasKeepsPriorState();
    if (g_failures != 0) {
        std::fprintf(stderr, "test_glyph_font: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("test_glyph_font: all checks passed\n");
    return 0;
}
