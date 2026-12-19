/*
 * Pure reader UI logic shared by books.c and host tests.
 *
 * This file deliberately has no LVGL or platform dependencies: appearance
 * validation, layout geometry, gesture classification, progress estimation
 * and the persisted appearance format can all be tested on a host.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum { AUTO_IDLE, AUTO_WAIT, AUTO_ADVANCE, AUTO_END } books_auto_action_t;
static inline books_auto_action_t books_auto_step(uint32_t *since, uint32_t now,
                                                 unsigned seconds, bool ready, bool last)
{
    if (!seconds || !ready) {
        *since=now;
        return AUTO_IDLE;
    }
    if (last) return AUTO_END;
    if (now-*since < seconds*1000u) return AUTO_WAIT;
    *since=now;
    return AUTO_ADVANCE;
}

#include <stdio.h>
#include <string.h>

#define BOOKS_UI_WIDTH 460
#define BOOKS_UI_HEIGHT 460
#define BOOKS_UI_STATUS_H 28

#define BOOKS_UI_EDGE_TAP 72
#define BOOKS_UI_SWIPE_MIN 56
#define BOOKS_UI_TAP_MOVE_MAX 18
#define BOOKS_UI_TAP_MS_MAX 700

#define BOOKS_UI_LINE_HEIGHT 25
#define BOOKS_UI_BASE_LINE 4
#define BOOKS_UI_ZOOM_NONE 256
#define BOOKS_UI_ZOOM_LARGE 341

#define BOOKS_UI_MARGIN_MIN 8
#define BOOKS_UI_MARGIN_MAX 40
#define BOOKS_UI_LINE_SPACE_MIN 0
#define BOOKS_UI_LINE_SPACE_MAX 12
#define BOOKS_UI_DEFAULT_MARGIN 20
#define BOOKS_UI_DEFAULT_LINE_SPACE 2

#define BOOKS_UI_PRESET_COUNT 4
#define BOOKS_UI_BG_COUNT 8
#define BOOKS_UI_FG_COUNT 8
#define BOOKS_UI_CONFIG_TEXT_MAX 128

typedef struct {
    uint32_t bg;        /* 0xRRGGBB */
    uint32_t fg;        /* 0xRRGGBB */
    uint8_t line_space; /* logical pixels between lines */
    uint8_t margin;     /* page margin in pixels */
    uint8_t status_bar; /* 0 or 1 */
} books_ui_style_t;

typedef struct {
    int body_x;
    int body_y;
    int body_w;
    int body_h;
    int logical_w;
    int logical_h;
    int zoom;
    int max_lines;
} books_ui_layout_t;

typedef enum {
    BOOKS_UI_ACTION_NONE = 0,
    BOOKS_UI_ACTION_PREV,
    BOOKS_UI_ACTION_NEXT,
    BOOKS_UI_ACTION_MENU,
} books_ui_action_t;

typedef struct {
    bool tracking;
    bool consumed;
    int start_x;
    int start_y;
    uint32_t start_ms;
} books_ui_touch_t;

static inline bool books_ui_style_valid(const books_ui_style_t *style);

static inline void books_ui_style_defaults(books_ui_style_t *style)
{
    if (!style) {
        return;
    }
    style->bg = 0x0D1117u;
    style->fg = 0xE6EDF3u;
    style->line_space = BOOKS_UI_DEFAULT_LINE_SPACE;
    style->margin = BOOKS_UI_DEFAULT_MARGIN;
    style->status_bar = 0;
}

static inline uint32_t books_ui_bg_palette(size_t index)
{
    static const uint32_t colors[BOOKS_UI_BG_COUNT] = {
        0x0D1117u, 0x000000u, 0x101820u, 0x1C1F24u,
        0xF3E8CFu, 0xFAF7EFu, 0xE6EFE6u, 0xE9E4D9u,
    };
    return index < BOOKS_UI_BG_COUNT ? colors[index] : 0;
}

static inline uint32_t books_ui_fg_palette(size_t index)
{
    static const uint32_t colors[BOOKS_UI_FG_COUNT] = {
        0xE6EDF3u, 0xFFFFFFu, 0xB8C2CFu, 0x8B949Eu,
        0x1F2328u, 0x3A3226u, 0x4A3C2Au, 0x0F172Au,
    };
    return index < BOOKS_UI_FG_COUNT ? colors[index] : 0;
}

static inline int books_ui_palette_find(uint32_t color, bool background)
{
    size_t count = background ? BOOKS_UI_BG_COUNT : BOOKS_UI_FG_COUNT;
    for (size_t i = 0; i < count; i++) {
        uint32_t value = background ? books_ui_bg_palette(i) : books_ui_fg_palette(i);
        if (value == color) {
            return (int)i;
        }
    }
    return -1;
}

static inline bool books_ui_preset_colors(int preset, uint32_t *bg, uint32_t *fg)
{
    static const uint32_t bgs[BOOKS_UI_PRESET_COUNT] = {
        0x0D1117u, 0xF3E8CFu, 0x000000u, 0xFAF7EFu,
    };
    static const uint32_t fgs[BOOKS_UI_PRESET_COUNT] = {
        0xE6EDF3u, 0x3A3226u, 0xB8C2CFu, 0x1F2328u,
    };
    if (preset < 0 || preset >= BOOKS_UI_PRESET_COUNT) {
        return false;
    }
    if (bg) {
        *bg = bgs[preset];
    }
    if (fg) {
        *fg = fgs[preset];
    }
    return true;
}

static inline bool books_ui_style_apply_preset(books_ui_style_t *style, int preset)
{
    uint32_t bg = 0;
    uint32_t fg = 0;
    if (!style || !books_ui_preset_colors(preset, &bg, &fg)) {
        return false;
    }
    style->bg = bg;
    style->fg = fg;
    return true;
}

static inline int books_ui_style_preset_match(const books_ui_style_t *style)
{
    if (!style) {
        return -1;
    }
    for (int i = 0; i < BOOKS_UI_PRESET_COUNT; i++) {
        uint32_t bg = 0;
        uint32_t fg = 0;
        (void)books_ui_preset_colors(i, &bg, &fg);
        if (style->bg == bg && style->fg == fg) {
            return i;
        }
    }
    return -1;
}

static inline uint32_t books_ui_crc32(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;
    if (!p && len) {
        return 0;
    }
    for (size_t i = 0; i < len; i++) {
        crc ^= p[i];
        for (int bit = 0; bit < 8; bit++) {
            uint32_t mask = (uint32_t)(-(int32_t)(crc & 1u));
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

static inline uint32_t books_ui_linear_channel(uint8_t value)
{
    static const uint16_t linear[256] = {
        0, 3, 6, 9, 12, 15, 18, 21,
        24, 27, 30, 33, 37, 40, 44, 48,
        52, 56, 60, 65, 70, 75, 80, 86,
        91, 97, 103, 110, 116, 123, 130, 137,
        144, 152, 160, 168, 176, 185, 194, 203,
        212, 222, 232, 242, 252, 262, 273, 284,
        296, 307, 319, 331, 343, 356, 369, 382,
        395, 409, 423, 437, 452, 467, 482, 497,
        513, 529, 545, 561, 578, 595, 612, 630,
        648, 666, 685, 704, 723, 742, 762, 782,
        802, 823, 844, 865, 887, 908, 931, 953,
        976, 999, 1022, 1046, 1070, 1095, 1119, 1144,
        1170, 1195, 1221, 1248, 1274, 1301, 1329, 1356,
        1384, 1413, 1441, 1470, 1500, 1529, 1559, 1590,
        1620, 1651, 1683, 1714, 1746, 1779, 1812, 1845,
        1878, 1912, 1946, 1981, 2016, 2051, 2086, 2122,
        2159, 2195, 2232, 2270, 2307, 2346, 2384, 2423,
        2462, 2502, 2542, 2582, 2623, 2664, 2705, 2747,
        2789, 2831, 2874, 2918, 2961, 3005, 3050, 3095,
        3140, 3185, 3231, 3278, 3325, 3372, 3419, 3467,
        3515, 3564, 3613, 3663, 3712, 3763, 3813, 3864,
        3916, 3968, 4020, 4072, 4125, 4179, 4233, 4287,
        4342, 4397, 4452, 4508, 4564, 4621, 4678, 4735,
        4793, 4851, 4910, 4969, 5029, 5089, 5149, 5210,
        5271, 5333, 5395, 5457, 5520, 5583, 5647, 5711,
        5776, 5841, 5906, 5972, 6038, 6105, 6172, 6240,
        6308, 6376, 6445, 6514, 6584, 6654, 6724, 6795,
        6867, 6939, 7011, 7084, 7157, 7231, 7305, 7379,
        7454, 7529, 7605, 7682, 7758, 7835, 7913, 7991,
        8070, 8148, 8228, 8308, 8388, 8469, 8550, 8632,
        8714, 8796, 8879, 8963, 9047, 9131, 9216, 9301,
        9387, 9473, 9560, 9647, 9734, 9823, 9911, 10000,
    };
    return linear[value];
}

static inline uint32_t books_ui_luminance(uint32_t rgb)
{
    uint32_t r = books_ui_linear_channel((uint8_t)((rgb >> 16) & 0xFFu));
    uint32_t g = books_ui_linear_channel((uint8_t)((rgb >> 8) & 0xFFu));
    uint32_t b = books_ui_linear_channel((uint8_t)(rgb & 0xFFu));
    return (r * 2126u + g * 7152u + b * 722u + 5000u) / 10000u;
}

static inline bool books_ui_contrast_ok(uint32_t fg, uint32_t bg)
{
    uint32_t a = books_ui_luminance(fg & 0xFFFFFFu);
    uint32_t b = books_ui_luminance(bg & 0xFFFFFFu);
    uint32_t hi = a >= b ? a : b;
    uint32_t lo = a >= b ? b : a;
    /* WCAG AA 4.5:1: (hi + 0.05) / (lo + 0.05) >= 4.5 */
    return (uint64_t)(hi + 500u) * 2u >= (uint64_t)(lo + 500u) * 9u;
}

static inline bool books_ui_style_valid(const books_ui_style_t *style)
{
    if (!style) {
        return false;
    }
    if (style->bg > 0xFFFFFFu || style->fg > 0xFFFFFFu) {
        return false;
    }
    if (style->line_space > BOOKS_UI_LINE_SPACE_MAX) {
        return false;
    }
    if (style->margin < BOOKS_UI_MARGIN_MIN || style->margin > BOOKS_UI_MARGIN_MAX) {
        return false;
    }
    if (style->status_bar > 1) {
        return false;
    }
    return books_ui_contrast_ok(style->fg, style->bg);
}

static inline books_ui_layout_t books_ui_layout_compute(const books_ui_style_t *style,
                                                        bool large_font)
{
    books_ui_layout_t out;
    memset(&out, 0, sizeof(out));

    int margin = style ? (int)style->margin : BOOKS_UI_DEFAULT_MARGIN;
    int line_space = style ? (int)style->line_space : BOOKS_UI_DEFAULT_LINE_SPACE;
    bool status = style && style->status_bar;
    if (margin < BOOKS_UI_MARGIN_MIN) {
        margin = BOOKS_UI_MARGIN_MIN;
    } else if (margin > BOOKS_UI_MARGIN_MAX) {
        margin = BOOKS_UI_MARGIN_MAX;
    }
    if (line_space < BOOKS_UI_LINE_SPACE_MIN) {
        line_space = BOOKS_UI_LINE_SPACE_MIN;
    } else if (line_space > BOOKS_UI_LINE_SPACE_MAX) {
        line_space = BOOKS_UI_LINE_SPACE_MAX;
    }

    int top = margin + (status ? BOOKS_UI_STATUS_H : 0);
    out.body_x = margin;
    out.body_y = top;
    out.body_w = BOOKS_UI_WIDTH - margin * 2;
    out.body_h = BOOKS_UI_HEIGHT - margin * 2 - (status ? BOOKS_UI_STATUS_H : 0);
    out.zoom = large_font ? BOOKS_UI_ZOOM_LARGE : BOOKS_UI_ZOOM_NONE;
    out.logical_w = out.body_w * BOOKS_UI_ZOOM_NONE / out.zoom;
    out.logical_h = out.body_h * BOOKS_UI_ZOOM_NONE / out.zoom;
    int lines = out.logical_h / (BOOKS_UI_LINE_HEIGHT + line_space);
    out.max_lines = lines > 0 ? lines : 1;
    return out;
}

static inline unsigned books_ui_book_percent(int chapter_index, int chapter_count,
                                             int page_index, int page_count)
{
    if (chapter_count <= 0 || page_count <= 0 ||
        chapter_index < 0 || chapter_index >= chapter_count ||
        page_index < 0 || page_index >= page_count) {
        return 0;
    }
    uint64_t total = (uint64_t)chapter_count * (uint64_t)page_count;
    uint64_t done = (uint64_t)chapter_index * (uint64_t)page_count +
                    (uint64_t)page_index + 1u;
    return (unsigned)((done * 100u) / total);
}

static inline int books_ui_page_for_anchor(const uint32_t *offsets, int page_count,
                                           uint32_t anchor)
{
    if (!offsets || page_count <= 0) {
        return 0;
    }
    int lo = 0;
    int hi = page_count - 1;
    int answer = 0;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (offsets[mid] <= anchor) {
            answer = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return answer;
}

static inline void books_ui_touch_begin(books_ui_touch_t *touch, int x, int y, uint32_t now_ms)
{
    if (!touch) {
        return;
    }
    touch->tracking = true;
    touch->consumed = false;
    touch->start_x = x;
    touch->start_y = y;
    touch->start_ms = now_ms;
}

static inline void books_ui_touch_cancel(books_ui_touch_t *touch)
{
    if (!touch) {
        return;
    }
    touch->tracking = false;
    touch->consumed = true;
}

static inline int books_ui_abs(int value)
{
    return value < 0 ? -value : value;
}

static inline books_ui_action_t books_ui_touch_end(books_ui_touch_t *touch, int x, int y,
                                                   uint32_t now_ms, int width)
{
    if (!touch || !touch->tracking || touch->consumed) {
        if (touch) {
            touch->tracking = false;
        }
        return BOOKS_UI_ACTION_NONE;
    }
    touch->tracking = false;
    touch->consumed = true;

    int dx = x - touch->start_x;
    int dy = y - touch->start_y;
    int adx = books_ui_abs(dx);
    int ady = books_ui_abs(dy);
    uint32_t duration = now_ms - touch->start_ms;

    if (adx >= BOOKS_UI_SWIPE_MIN && adx > ady) {
        return dx < 0 ? BOOKS_UI_ACTION_NEXT : BOOKS_UI_ACTION_PREV;
    }
    if (adx <= BOOKS_UI_TAP_MOVE_MAX && ady <= BOOKS_UI_TAP_MOVE_MAX &&
        duration <= BOOKS_UI_TAP_MS_MAX) {
        if (x <= BOOKS_UI_EDGE_TAP) {
            return BOOKS_UI_ACTION_PREV;
        }
        if (width <= 0) {
            width = BOOKS_UI_WIDTH;
        }
        if (x >= width - BOOKS_UI_EDGE_TAP) {
            return BOOKS_UI_ACTION_NEXT;
        }
        return BOOKS_UI_ACTION_MENU;
    }
    return BOOKS_UI_ACTION_NONE;
}

static inline int books_ui_hex_digit(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

static inline size_t books_ui_style_format(const books_ui_style_t *style, char *out,
                                           size_t out_size)
{
    if (!style || !out || !out_size || !books_ui_style_valid(style)) {
        return 0;
    }
    char body[96];
    int blen = snprintf(body, sizeof(body),
                        "bg=0x%06X\nfg=0x%06X\nline=%u\nmargin=%u\nstatus=%u\n",
                        (unsigned)style->bg, (unsigned)style->fg,
                        (unsigned)style->line_space, (unsigned)style->margin,
                        (unsigned)style->status_bar);
    if (blen <= 0 || (size_t)blen >= sizeof(body)) {
        return 0;
    }
    uint32_t crc = books_ui_crc32(body, (size_t)blen);
    int n = snprintf(out, out_size, "#BOOKS_READER 1\ncrc=%08X\n%s",
                     (unsigned)crc, body);
    if (n <= 0 || (size_t)n >= out_size) {
        return 0;
    }
    return (size_t)n;
}

static inline bool books_ui_style_parse(const char *buf, size_t len, books_ui_style_t *out)
{
    static const char header[] = "#BOOKS_READER 1\n";
    if (!buf || !out || !len || len > BOOKS_UI_CONFIG_TEXT_MAX) {
        return false;
    }
    char text[BOOKS_UI_CONFIG_TEXT_MAX + 1];
    memcpy(text, buf, len);
    text[len] = 0;

    const size_t hlen = sizeof(header) - 1;
    if (len < hlen + 4u + 8u + 1u || memcmp(text, header, hlen) != 0) {
        return false;
    }
    if (memcmp(text + hlen, "crc=", 4) != 0) {
        return false;
    }
    size_t crc_off = hlen + 4u;
    uint32_t expected = 0;
    for (int i = 0; i < 8; i++) {
        int digit = books_ui_hex_digit(text[crc_off + (size_t)i]);
        if (digit < 0) {
            return false;
        }
        expected = (expected << 4) | (uint32_t)digit;
    }
    if (text[crc_off + 8u] != '\n') {
        return false;
    }
    size_t body_off = crc_off + 9u;
    size_t body_len = len - body_off;
    if (!body_len || books_ui_crc32(text + body_off, body_len) != expected) {
        return false;
    }

    unsigned bg = 0;
    unsigned fg = 0;
    unsigned line = 0;
    unsigned margin = 0;
    unsigned status = 0;
    int consumed = 0;
    int fields = sscanf(text + body_off,
                        "bg=0x%x\nfg=0x%x\nline=%u\nmargin=%u\nstatus=%u\n%n",
                        &bg, &fg, &line, &margin, &status, &consumed);
    if (fields != 5 || consumed <= 0 || (size_t)consumed != body_len) {
        return false;
    }
    if (bg > 0xFFFFFFu || fg > 0xFFFFFFu ||
        line > BOOKS_UI_LINE_SPACE_MAX ||
        margin < BOOKS_UI_MARGIN_MIN || margin > BOOKS_UI_MARGIN_MAX ||
        status > 1u) {
        return false;
    }

    books_ui_style_t parsed;
    memset(&parsed, 0, sizeof(parsed));
    parsed.bg = (uint32_t)bg;
    parsed.fg = (uint32_t)fg;
    parsed.line_space = (uint8_t)line;
    parsed.margin = (uint8_t)margin;
    parsed.status_bar = (uint8_t)status;
    if (!books_ui_style_valid(&parsed)) {
        return false;
    }
    *out = parsed;
    return true;
}
