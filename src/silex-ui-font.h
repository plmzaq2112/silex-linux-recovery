/* Anti-aliased UI glyphs. The terminal keeps its fixed-width bitmap font. */
#include "font_inter.h"

static int ui_text_width(const struct ui_font *font, const char *text) {
    int width = 0;
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        unsigned char code = *p >= 32 && *p <= 126 ? *p : '?';
        width += font->glyphs[code - 32].advance;
    }
    return width;
}

static void ui_text(int x, int y, const char *text, const struct ui_font *font, uint32_t color) {
    uint32_t foreground = fb_px(color);
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        unsigned char code = *p >= 32 && *p <= 126 ? *p : '?';
        const struct ui_glyph *glyph = &font->glyphs[code - 32];
        const uint8_t *pixels = font->pixels + glyph->offset;
        for (int row = 0; row < font->height; row++) {
            if (y + row < 0 || y + row >= g_fb.h) continue;
            uint32_t *destination = (uint32_t *)(g_fb.back + (size_t)(y + row) * g_fb.f.line_length);
            for (int col = 0; col < glyph->width; col++) {
                if (x + col < 0 || x + col >= g_fb.w) continue;
                unsigned alpha = pixels[row * glyph->width + col];
                if (!alpha) continue;
                uint32_t background = destination[x + col];
                uint32_t blended = 0;
                for (int shift = 0; shift < 32; shift += 8) {
                    unsigned value = (((foreground >> shift) & 255) * alpha +
                                      ((background >> shift) & 255) * (255 - alpha) + 127) / 255;
                    blended |= value << shift;
                }
                destination[x + col] = blended;
            }
        }
        x += glyph->advance;
    }
}

static void ui_round_rect(int x, int y, int width, int height, int radius, uint32_t color) {
    fill_rect(x + radius, y, width - 2 * radius, height, color);
    fill_rect(x, y + radius, width, height - 2 * radius, color);
    for (int row = 0; row < radius; row++) {
        int inset = radius;
        int distance = radius - row - 1;
        while (inset > 0 && (radius - inset) * (radius - inset) + distance * distance <= radius * radius)
            inset--;
        inset++;
        fill_rect(x + inset, y + row, width - 2 * inset, 1, color);
        fill_rect(x + inset, y + height - row - 1, width - 2 * inset, 1, color);
    }
}
