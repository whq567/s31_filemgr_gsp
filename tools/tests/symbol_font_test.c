#include "lvgl.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "books_font.h"
LV_FONT_DECLARE(symbol_font_24);
LV_FONT_DECLARE(lv_font_montserrat_16);

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

static int failures;
static unsigned checked_glyphs;

static void fail(const char *category, uint32_t cp, const char *reason)
{
    failures++;
    printf("FAIL %s U+%04X: %s\n", category, (unsigned)cp, reason);
}

static void fail_message(const char *message)
{
    failures++;
    printf("FAIL: %s\n", message);
}

static void check_glyph(const lv_font_t *font, const char *category, const lv_font_t *expected,
                        uint32_t cp)
{
    lv_font_glyph_dsc_t g;
    memset(&g, 0, sizeof(g));

    if (!lv_font_get_glyph_dsc(font, &g, cp, 0)) {
        fail(category, cp, "glyph descriptor not found");
        return;
    }
    if (g.is_placeholder) {
        fail(category, cp, "resolved to placeholder");
        return;
    }
    if (expected != NULL && g.resolved_font != expected) {
        fail(category, cp, "unexpected fallback font");
        return;
    }
    if (g.bpp == 0 || g.adv_w == 0 || g.box_w == 0 || g.box_h == 0) {
        fail(category, cp, "empty glyph descriptor");
        return;
    }

    const uint8_t *bitmap = lv_font_get_glyph_bitmap(g.resolved_font, cp);
    if (bitmap == NULL) {
        fail(category, cp, "glyph bitmap missing");
        return;
    }

    size_t bits = (size_t)g.box_w * (size_t)g.box_h * (size_t)g.bpp;
    size_t bytes = (bits + 7u) / 8u;
    bool has_ink = false;
    for (size_t i = 0; i < bytes; ++i) {
        if (bitmap[i] != 0) {
            has_ink = true;
            break;
        }
    }
    if (!has_ink) {
        fail(category, cp, "glyph bitmap has no ink");
        return;
    }
    checked_glyphs++;
}

static void check_group(const char *label, const lv_font_t *font, const lv_font_t *expected,
                        const uint32_t *codepoints, size_t count)
{
    int before = failures;
    for (size_t i = 0; i < count; ++i) {
        check_glyph(font, label, expected, codepoints[i]);
    }
    printf("%-31s %3u glyphs  %s\n", label, (unsigned)count,
           failures == before ? "OK" : "failed");
}

static const uint32_t punctuation[] = {
    0x00B7, 0x2014, 0x2018, 0x2019, 0x201C, 0x201D,
    0x2022, 0x2026, 0x2030, 0x2032, 0x2033, 0x203B,
};

static const uint32_t latin1_symbols[] = {
    0x00A2, 0x00A3, 0x00A5, 0x00B0, 0x00B1, 0x00B5, 0x00D7, 0x00F7,
};

static const uint32_t greek[] = {
    0x0394, 0x03A3, 0x03A6, 0x03A9,
    0x03B1, 0x03B2, 0x03B3, 0x03B8, 0x03BB, 0x03BC, 0x03C0, 0x03C3, 0x03C9,
};

static const uint32_t units[] = {
    0x2103, 0x2109, 0x2116, 0x2126, 0x212A, 0x212B,
};

static const uint32_t math_operators[] = {
    0x2202, 0x2205, 0x2206, 0x2207, 0x2208, 0x2209, 0x220F,
    0x2211, 0x2212, 0x221A, 0x221E, 0x2229, 0x222A, 0x222B,
    0x2245, 0x2248, 0x2260, 0x2261, 0x2264, 0x2265, 0x2282,
    0x2283, 0x2286, 0x2295, 0x2297,
};

static const uint32_t arrows[] = {
    0x2190, 0x2191, 0x2192, 0x2193, 0x2194, 0x2195,
    0x2196, 0x2197, 0x2198, 0x2199, 0x21A9, 0x21AA,
    0x21D0, 0x21D2, 0x21D4, 0x21E6, 0x21E7, 0x21E8, 0x21E9,
};

static const uint32_t geometric[] = {
    0x25A0, 0x25A1, 0x25B2, 0x25B3, 0x25B6, 0x25BC,
    0x25C0, 0x25C6, 0x25C7, 0x25CB, 0x25CE, 0x25CF,
};

static const uint32_t symbols[] = {
    0x2600, 0x2601, 0x2602, 0x2603, 0x2604, 0x2605, 0x2606,
    0x2614, 0x263D, 0x263E, 0x2661, 0x2665, 0x2669, 0x266A,
    0x266B, 0x266C, 0x266D, 0x266E, 0x266F, 0x26A1, 0x2744, 0x2764,
};

static const uint32_t circled_numbers[] = {
    0x2460, 0x2461, 0x2462, 0x2463, 0x2464,
    0x2465, 0x2466, 0x2467, 0x2468, 0x2469,
    0x2776, 0x2777, 0x2778, 0x2779, 0x277A,
    0x277B, 0x277C, 0x277D, 0x277E, 0x277F,
    0x2780, 0x2781, 0x2782, 0x2783, 0x2784,
    0x2785, 0x2786, 0x2787, 0x2788, 0x2789,
};

static const uint32_t currency[] = {
    0x20A6, 0x20A9, 0x20AA, 0x20AB, 0x20AC, 0x20B1,
    0x20B4, 0x20B8, 0x20B9, 0x20BA, 0x20BD,
};

static const uint32_t cjk_chars[] = {
    0x4E2D, 0x6587, 0x56FE, 0x4E66,
};

static const uint32_t cjk_punctuation[] = {
    0x3001, 0x3002, 0x300A, 0x300B, 0x3010, 0x3011, 0xFF01, 0xFF0C, 0xFF1F,
};

static const uint32_t lv_symbols[] = {
    0xF001, 0xF008, 0xF00B, 0xF00C, 0xF00D, 0xF011, 0xF013,
    0xF015, 0xF03E, 0xF04B, 0xF053, 0xF054, 0xF1EB, 0xF240,
};

int main(void)
{
    check_glyph(&reader_large, "reader", &reader_large, 0x4e2d);
    check_glyph(&reader_large, "reader", &reader_large, 0x6587);
    check_glyph(&reader_large, "reader", &reader_large, 'A');
    if (lv_font_get_glyph_width(&reader_large, 0x4e2d, 0) != 32)
        fail_message("reader CJK advance is not 32");
    if (cjk_font_24.fallback != &symbol_font_24) {
        fail_message("cjk_font_24.fallback is not symbol_font_24");
    }
    if (symbol_font_24.fallback != &lv_font_montserrat_16) {
        fail_message("symbol_font_24.fallback is not lv_font_montserrat_16");
    }
    if (cjk_font_24.line_height != 25 || symbol_font_24.line_height != 25) {
        fail_message("font line_height is not 25");
    }
    if (cjk_font_24.base_line != 4 || symbol_font_24.base_line != 4) {
        fail_message("font base_line is not 4");
    }

    printf("Fallback chain: cjk_font_24 -> symbol_font_24 -> lv_font_montserrat_16\n");

    check_group("punctuation (symbol font)", &symbol_font_24, &symbol_font_24,
                punctuation, ARRAY_LEN(punctuation));
    check_group("latin1 symbols (symbol font)", &symbol_font_24, &symbol_font_24,
                latin1_symbols, ARRAY_LEN(latin1_symbols));
    check_group("latin1 symbols (chain)", &cjk_font_24, NULL,
                latin1_symbols, ARRAY_LEN(latin1_symbols));
    check_group("Greek (chain)", &cjk_font_24, &symbol_font_24,
                greek, ARRAY_LEN(greek));
    check_group("units (chain)", &cjk_font_24, &symbol_font_24,
                units, ARRAY_LEN(units));
    check_group("math (chain)", &cjk_font_24, &symbol_font_24,
                math_operators, ARRAY_LEN(math_operators));
    check_group("arrows (chain)", &cjk_font_24, &symbol_font_24,
                arrows, ARRAY_LEN(arrows));
    check_group("geometric (chain)", &cjk_font_24, &symbol_font_24,
                geometric, ARRAY_LEN(geometric));
    check_group("stars/hearts/music/weather", &cjk_font_24, &symbol_font_24,
                symbols, ARRAY_LEN(symbols));
    check_group("circled numbers (chain)", &cjk_font_24, &symbol_font_24,
                circled_numbers, ARRAY_LEN(circled_numbers));
    check_group("currency (chain)", &cjk_font_24, &symbol_font_24,
                currency, ARRAY_LEN(currency));
    check_group("Chinese glyphs (chain)", &cjk_font_24, &cjk_font_24,
                cjk_chars, ARRAY_LEN(cjk_chars));
    check_group("CJK punctuation (chain)", &cjk_font_24, &cjk_font_24,
                cjk_punctuation, ARRAY_LEN(cjk_punctuation));
    check_group("LV_SYMBOL PUA (chain)", &cjk_font_24, &lv_font_montserrat_16,
                lv_symbols, ARRAY_LEN(lv_symbols));

    const char fallback_sample[] = "\xCE\xB1 \xE2\x86\x92 \xE2\x99\xA5 \xE2\x98\x85";
    lv_point_t size;
    memset(&size, 0, sizeof(size));
    lv_txt_get_size(&size, fallback_sample, &cjk_font_24, 0, 0,
                    LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    if (size.x <= 0 || size.y != 25) {
        fail_message("fallback text line height is not 25");
    } else {
        printf("Fallback text metrics: width=%d height=%d  OK\n", (int)size.x, (int)size.y);
    }

    if (failures != 0) {
        printf("symbol font test FAILED: %d failure(s)\n", failures);
        return 1;
    }
    printf("symbol font test OK: %u glyphs verified\n", checked_glyphs);
    return 0;
}
