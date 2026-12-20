#pragma once
#include "lvgl.h"
#include "books_ui.h"
#include <string.h>

LV_FONT_DECLARE(cjk_font_24);
/* The 24 px CJK font is packed MSB-first at 1 bpp. Scale a single glyph
 * in the LVGL thread, without allocating a transformed full-page layer. */
#define READER_GLYPH_SIDE 40
static int reader_scale(int n)
{
    return (4 * n + (n < 0 ? -1 : 1)) / 3;
}

static bool reader_glyph_dsc(const lv_font_t *font, lv_font_glyph_dsc_t *g,
                             uint32_t ch, uint32_t next)
{
    (void)font;
    if (!cjk_font_24.get_glyph_dsc(&cjk_font_24, g, ch, next) || g->bpp != 1 ||
        reader_scale(g->box_w) > READER_GLYPH_SIDE ||
        reader_scale(g->box_h) > READER_GLYPH_SIDE) return false;
    g->adv_w = reader_scale(g->adv_w);
    g->box_w = reader_scale(g->box_w);
    g->box_h = reader_scale(g->box_h);
    g->ofs_x = reader_scale(g->ofs_x);
    g->ofs_y = reader_scale(g->ofs_y);
    return true;
}

static const uint8_t *reader_glyph_bitmap(const lv_font_t *font, uint32_t ch)
{
    (void)font;
    static uint8_t bits[READER_GLYPH_SIDE * READER_GLYPH_SIDE / 8];
    lv_font_glyph_dsc_t g = {0};
    if (!cjk_font_24.get_glyph_dsc(&cjk_font_24, &g, ch, 0) || g.bpp != 1) return NULL;
    int w = reader_scale(g.box_w), h = reader_scale(g.box_h);
    if (!w || !h || w > READER_GLYPH_SIDE || h > READER_GLYPH_SIDE) return NULL;
    const uint8_t *src = cjk_font_24.get_glyph_bitmap(&cjk_font_24, ch);
    if (!src) return NULL;
    memset(bits, 0, (w * h + 7) / 8);
    for (int y = 0; y < h; ++y) {
        int row = ((2 * y + 1) * g.box_h / (2 * h)) * g.box_w;
        for (int x = 0; x < w; ++x) {
            int i = row + (2 * x + 1) * g.box_w / (2 * w);
            int j = y * w + x;
            if (src[i / 8] & (0x80 >> (i % 8))) bits[j / 8] |= 0x80 >> (j % 8);
        }
    }
    return bits;
}

static const lv_font_t reader_large = {
    .get_glyph_dsc = reader_glyph_dsc,
    .get_glyph_bitmap = reader_glyph_bitmap,
    .line_height = BOOKS_UI_LARGE_LINE_HEIGHT,
    .base_line = 5,
    .fallback = &cjk_font_24,
};
