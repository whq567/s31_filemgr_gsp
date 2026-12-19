#include "books_ui.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static bool style_equal(const books_ui_style_t *a, const books_ui_style_t *b)
{
    return a->bg == b->bg && a->fg == b->fg &&
           a->line_space == b->line_space &&
           a->margin == b->margin &&
           a->status_bar == b->status_bar;
}

static void test_colors_and_presets(void)
{
    books_ui_style_t style;
    books_ui_style_defaults(&style);
    assert(books_ui_style_valid(&style));
    assert(books_ui_linear_channel(0) == 0);
    assert(books_ui_linear_channel(255) == 10000);
    assert(books_ui_luminance(0x000000u) == 0);
    assert(books_ui_luminance(0xFFFFFFu) == 10000);
    assert(books_ui_contrast_ok(0xFFFFFFu, 0x000000u));
    assert(!books_ui_contrast_ok(0x777777u, 0x888888u));

    for (int i = 0; i < BOOKS_UI_PRESET_COUNT; i++) {
        uint32_t bg = 0;
        uint32_t fg = 0;
        assert(books_ui_preset_colors(i, &bg, &fg));
        books_ui_style_t preset;
        books_ui_style_defaults(&preset);
        assert(books_ui_style_apply_preset(&preset, i));
        assert(preset.bg == bg && preset.fg == fg);
        assert(books_ui_style_valid(&preset));
        assert(books_ui_style_preset_match(&preset) == i);
    }

    assert(books_ui_bg_palette(0) == 0x0D1117u);
    assert(books_ui_fg_palette(0) == 0xE6EDF3u);
    assert(books_ui_palette_find(0xF3E8CFu, true) == 4);
    assert(books_ui_palette_find(0x1F2328u, false) == 4);
    assert(books_ui_palette_find(0x123456u, true) == -1);

    for (size_t bg_i = 0; bg_i < BOOKS_UI_BG_COUNT; bg_i++) {
        bool any_fg = false;
        for (size_t fg_i = 0; fg_i < BOOKS_UI_FG_COUNT; fg_i++) {
            if (books_ui_contrast_ok(books_ui_fg_palette(fg_i), books_ui_bg_palette(bg_i))) {
                any_fg = true;
                break;
            }
        }
        assert(any_fg);
    }
    for (size_t fg_i = 0; fg_i < BOOKS_UI_FG_COUNT; fg_i++) {
        bool any_bg = false;
        for (size_t bg_i = 0; bg_i < BOOKS_UI_BG_COUNT; bg_i++) {
            if (books_ui_contrast_ok(books_ui_fg_palette(fg_i), books_ui_bg_palette(bg_i))) {
                any_bg = true;
                break;
            }
        }
        assert(any_bg);
    }

    books_ui_style_defaults(&style);
    style.margin = BOOKS_UI_MARGIN_MIN - 1;
    assert(!books_ui_style_valid(&style));
    books_ui_style_defaults(&style);
    style.margin = BOOKS_UI_MARGIN_MAX + 1;
    assert(!books_ui_style_valid(&style));
    books_ui_style_defaults(&style);
    style.line_space = BOOKS_UI_LINE_SPACE_MIN - 1;
    assert(!books_ui_style_valid(&style));
    books_ui_style_defaults(&style);
    style.line_space = BOOKS_UI_LINE_SPACE_MAX + 1;
    assert(!books_ui_style_valid(&style));
    books_ui_style_defaults(&style);
    style.status_bar = 2;
    assert(!books_ui_style_valid(&style));
    books_ui_style_defaults(&style);
    style.bg = 0x1000000u;
    assert(!books_ui_style_valid(&style));
    books_ui_style_defaults(&style);
    style.bg = 0x777777u;
    style.fg = 0x888888u;
    assert(!books_ui_style_valid(&style));
    assert(!books_ui_style_valid(NULL));
}

static void test_layout(void)
{
    books_ui_style_t style;
    books_ui_style_defaults(&style);

    books_ui_layout_t normal = books_ui_layout_compute(&style, false);
    assert(normal.body_x == 20 && normal.body_y == 20);
    assert(normal.body_w == 420 && normal.body_h == 420);
    assert(normal.logical_w == 420 && normal.logical_h == 420);
    assert(normal.zoom == BOOKS_UI_ZOOM_NONE);
    assert(normal.max_lines == 15);

    style.status_bar = 1;
    books_ui_layout_t status = books_ui_layout_compute(&style, false);
    assert(status.body_y == 20 + BOOKS_UI_STATUS_H);
    assert(status.body_h == 420 - BOOKS_UI_STATUS_H);
    assert(status.max_lines == 14);

    style.status_bar = 0;
    books_ui_layout_t large = books_ui_layout_compute(&style, true);
    assert(large.zoom == BOOKS_UI_ZOOM_LARGE);
    assert(large.logical_w == 420 * BOOKS_UI_ZOOM_NONE / BOOKS_UI_ZOOM_LARGE);
    assert(large.logical_w * BOOKS_UI_ZOOM_LARGE / BOOKS_UI_ZOOM_NONE <= large.body_w);
    assert(large.logical_h * BOOKS_UI_ZOOM_LARGE / BOOKS_UI_ZOOM_NONE <= large.body_h);
    assert(large.max_lines >= 1);

    const uint8_t margins[] = {
        BOOKS_UI_MARGIN_MIN, BOOKS_UI_DEFAULT_MARGIN, BOOKS_UI_MARGIN_MAX,
    };
    const uint8_t spaces[] = {
        BOOKS_UI_LINE_SPACE_MIN, BOOKS_UI_LINE_SPACE_MAX,
    };
    for (size_t i = 0; i < sizeof(margins); i++) {
        for (size_t j = 0; j < sizeof(spaces); j++) {
            for (int status_on = 0; status_on <= 1; status_on++) {
                for (int large_on = 0; large_on <= 1; large_on++) {
                    books_ui_style_defaults(&style);
                    style.margin = margins[i];
                    style.line_space = spaces[j];
                    style.status_bar = (uint8_t)status_on;
                    books_ui_layout_t l = books_ui_layout_compute(&style, large_on != 0);
                    assert(l.body_x > 0 && l.body_y > 0);
                    assert(l.body_x + l.body_w <= BOOKS_UI_WIDTH);
                    assert(l.body_y + l.body_h <= BOOKS_UI_HEIGHT);
                    assert(l.logical_w > 0 && l.logical_h > 0);
                    assert(l.max_lines >= 1);
                    assert(l.logical_w * l.zoom / BOOKS_UI_ZOOM_NONE <= l.body_w);
                    assert(l.logical_h * l.zoom / BOOKS_UI_ZOOM_NONE <= l.body_h);
                }
            }
        }
    }
}

static void test_progress_and_anchor(void)
{
    assert(books_ui_book_percent(0, 0, 0, 0) == 0);
    assert(books_ui_book_percent(-1, 10, 0, 10) == 0);
    assert(books_ui_book_percent(0, 10, -1, 10) == 0);
    assert(books_ui_book_percent(0, 10, 0, 10) == 1);
    assert(books_ui_book_percent(0, 100, 0, 10) == 0);
    assert(books_ui_book_percent(4, 10, 4, 10) == 45);
    assert(books_ui_book_percent(9, 10, 9, 10) == 100);

    const uint32_t offsets[] = {0, 15, 30, 45, 90};
    assert(books_ui_page_for_anchor(offsets, 0, 0) == 0);
    assert(books_ui_page_for_anchor(NULL, 5, 0) == 0);
    assert(books_ui_page_for_anchor(offsets, 5, 0) == 0);
    assert(books_ui_page_for_anchor(offsets, 5, 14) == 0);
    assert(books_ui_page_for_anchor(offsets, 5, 15) == 1);
    assert(books_ui_page_for_anchor(offsets, 5, 29) == 1);
    assert(books_ui_page_for_anchor(offsets, 5, 30) == 2);
    assert(books_ui_page_for_anchor(offsets, 5, 89) == 3);
    assert(books_ui_page_for_anchor(offsets, 5, 90) == 4);
    assert(books_ui_page_for_anchor(offsets, 5, 1000) == 4);
}

static void test_gestures(void)
{
    books_ui_touch_t touch;
    memset(&touch, 0, sizeof(touch));

    books_ui_touch_begin(&touch, 230, 230, 1000);
    assert(books_ui_touch_end(&touch, 130, 230, 1200, BOOKS_UI_WIDTH) ==
           BOOKS_UI_ACTION_NEXT);
    assert(books_ui_touch_end(&touch, 130, 230, 1300, BOOKS_UI_WIDTH) ==
           BOOKS_UI_ACTION_NONE);

    books_ui_touch_begin(&touch, 230, 230, 1000);
    assert(books_ui_touch_end(&touch, 330, 230, 1200, BOOKS_UI_WIDTH) ==
           BOOKS_UI_ACTION_PREV);

    books_ui_touch_begin(&touch, 20, 230, 1000);
    assert(books_ui_touch_end(&touch, 20, 230, 1100, BOOKS_UI_WIDTH) ==
           BOOKS_UI_ACTION_PREV);
    books_ui_touch_begin(&touch, 440, 230, 1000);
    assert(books_ui_touch_end(&touch, 440, 230, 1100, BOOKS_UI_WIDTH) ==
           BOOKS_UI_ACTION_NEXT);
    books_ui_touch_begin(&touch, 230, 230, 1000);
    assert(books_ui_touch_end(&touch, 230, 230, 1100, BOOKS_UI_WIDTH) ==
           BOOKS_UI_ACTION_MENU);

    books_ui_touch_begin(&touch, 72, 230, 1000);
    assert(books_ui_touch_end(&touch, 72, 230, 1100, BOOKS_UI_WIDTH) ==
           BOOKS_UI_ACTION_PREV);
    books_ui_touch_begin(&touch, 73, 230, 1000);
    assert(books_ui_touch_end(&touch, 73, 230, 1100, BOOKS_UI_WIDTH) ==
           BOOKS_UI_ACTION_MENU);
    books_ui_touch_begin(&touch, 387, 230, 1000);
    assert(books_ui_touch_end(&touch, 387, 230, 1100, BOOKS_UI_WIDTH) ==
           BOOKS_UI_ACTION_MENU);
    books_ui_touch_begin(&touch, 388, 230, 1000);
    assert(books_ui_touch_end(&touch, 388, 230, 1100, BOOKS_UI_WIDTH) ==
           BOOKS_UI_ACTION_NEXT);

    books_ui_touch_begin(&touch, 230, 230, 1000);
    assert(books_ui_touch_end(&touch, 230, 100, 1200, BOOKS_UI_WIDTH) ==
           BOOKS_UI_ACTION_NONE);
    assert(books_ui_touch_end(&touch, 230, 100, 1300, BOOKS_UI_WIDTH) ==
           BOOKS_UI_ACTION_NONE);

    books_ui_touch_begin(&touch, 230, 230, 1000);
    assert(books_ui_touch_end(&touch, 230, 230, 1800, BOOKS_UI_WIDTH) ==
           BOOKS_UI_ACTION_NONE);

    books_ui_touch_begin(&touch, 230, 230, 1000);
    assert(books_ui_touch_end(&touch, 220, 235, 1100, BOOKS_UI_WIDTH) ==
           BOOKS_UI_ACTION_MENU);

    books_ui_touch_begin(&touch, 230, 230, 1000);
    assert(books_ui_touch_end(&touch, 174, 230, 1200, BOOKS_UI_WIDTH) ==
           BOOKS_UI_ACTION_NEXT);
    books_ui_touch_begin(&touch, 230, 230, 1000);
    assert(books_ui_touch_end(&touch, 175, 230, 1200, BOOKS_UI_WIDTH) ==
           BOOKS_UI_ACTION_NONE);

    books_ui_touch_begin(&touch, 230, 230, 1000);
    assert(books_ui_touch_end(&touch, 130, 330, 1200, BOOKS_UI_WIDTH) ==
           BOOKS_UI_ACTION_NONE);
    books_ui_touch_begin(&touch, 230, 230, 1000);
    assert(books_ui_touch_end(&touch, 130, 329, 1200, BOOKS_UI_WIDTH) ==
           BOOKS_UI_ACTION_NEXT);

    books_ui_touch_begin(&touch, 230, 230, 1000);
    books_ui_touch_cancel(&touch);
    assert(books_ui_touch_end(&touch, 230, 230, 1100, BOOKS_UI_WIDTH) ==
           BOOKS_UI_ACTION_NONE);

    books_ui_touch_begin(&touch, 230, 230, 1000);
    assert(books_ui_touch_end(&touch, 300, 230, 2000, BOOKS_UI_WIDTH) ==
           BOOKS_UI_ACTION_PREV);
}

static void test_config(void)
{
    char buf[BOOKS_UI_CONFIG_TEXT_MAX];
    books_ui_style_t style;
    books_ui_style_defaults(&style);
    size_t n = books_ui_style_format(&style, buf, sizeof(buf));
    assert(n > 20 && n < sizeof(buf));
    assert(strncmp(buf, "#BOOKS_READER 1\ncrc=", 20) == 0);
    assert(books_ui_crc32("123456789", 9) == 0xCBF43926u);

    books_ui_style_t parsed;
    memset(&parsed, 0, sizeof(parsed));
    assert(books_ui_style_parse(buf, n, &parsed));
    assert(style_equal(&style, &parsed));

    books_ui_style_t custom;
    books_ui_style_defaults(&custom);
    custom.bg = 0x000000u;
    custom.fg = 0xFFFFFFu;
    custom.line_space = BOOKS_UI_LINE_SPACE_MAX;
    custom.margin = BOOKS_UI_MARGIN_MAX;
    custom.status_bar = 1;
    n = books_ui_style_format(&custom, buf, sizeof(buf));
    assert(n > 0);
    memset(&parsed, 0, sizeof(parsed));
    assert(books_ui_style_parse(buf, n, &parsed));
    assert(style_equal(&custom, &parsed));

    books_ui_style_t preset;
    books_ui_style_defaults(&preset);
    assert(books_ui_style_apply_preset(&preset, 1));
    n = books_ui_style_format(&preset, buf, sizeof(buf));
    assert(n > 0);
    memset(&parsed, 0, sizeof(parsed));
    assert(books_ui_style_parse(buf, n, &parsed));
    assert(style_equal(&preset, &parsed));

    char bad[BOOKS_UI_CONFIG_TEXT_MAX];
    memcpy(bad, buf, n);
    bad[n - 2] ^= 0x01;
    assert(!books_ui_style_parse(bad, n, &parsed));
    memcpy(bad, buf, n);
    char *crc_pos = strstr(bad, "crc=");
    assert(crc_pos);
    crc_pos[4] = crc_pos[4] == '0' ? '1' : '0';
    assert(!books_ui_style_parse(bad, n, &parsed));
    assert(!books_ui_style_parse(buf, n - 1, &parsed));
    memcpy(bad, buf, n);
    bad[0] = 'X';
    assert(!books_ui_style_parse(bad, n, &parsed));
    memcpy(bad, buf, n);
    bad[14] = '2';
    assert(!books_ui_style_parse(bad, n, &parsed));
    assert(!books_ui_style_parse(NULL, n, &parsed));
    assert(!books_ui_style_parse(buf, 0, &parsed));
    assert(!books_ui_style_parse(buf, BOOKS_UI_CONFIG_TEXT_MAX + 1, &parsed));
    assert(books_ui_style_format(&style, buf, 20) == 0);

    static const char low_contrast[] =
        "bg=0x777777\nfg=0x888888\nline=2\nmargin=20\nstatus=0\n";
    char body_crc[BOOKS_UI_CONFIG_TEXT_MAX];
    uint32_t crc = books_ui_crc32(low_contrast, strlen(low_contrast));
    int len = snprintf(body_crc, sizeof(body_crc), "#BOOKS_READER 1\ncrc=%08X\n%s",
                       (unsigned)crc, low_contrast);
    assert(len > 0 && (size_t)len < sizeof(body_crc));
    assert(!books_ui_style_parse(body_crc, (size_t)len, &parsed));

    static const char bad_range[] =
        "bg=0x000000\nfg=0xFFFFFF\nline=13\nmargin=20\nstatus=0\n";
    crc = books_ui_crc32(bad_range, strlen(bad_range));
    len = snprintf(body_crc, sizeof(body_crc), "#BOOKS_READER 1\ncrc=%08X\n%s",
                   (unsigned)crc, bad_range);
    assert(len > 0 && (size_t)len < sizeof(body_crc));
    assert(!books_ui_style_parse(body_crc, (size_t)len, &parsed));

    books_ui_style_t invalid = style;
    invalid.bg = 0x777777u;
    invalid.fg = 0x888888u;
    assert(books_ui_style_format(&invalid, buf, sizeof(buf)) == 0);
    assert(books_ui_style_format(NULL, buf, sizeof(buf)) == 0);
    assert(books_ui_style_format(&style, NULL, sizeof(buf)) == 0);
    (void)n;
}

int main(void)
{
    uint32_t t=0;
    assert(books_auto_step(&t,20000,0,true,false)==AUTO_IDLE);
    assert(books_auto_step(&t,40000,10,false,false)==AUTO_IDLE);
    assert(books_auto_step(&t,49999,10,true,false)==AUTO_WAIT);
    assert(books_auto_step(&t,50000,10,true,false)==AUTO_ADVANCE);
    assert(books_auto_step(&t,50001,10,true,false)==AUTO_WAIT);
    assert(books_auto_step(&t,50002,10,true,true)==AUTO_END);
    t=UINT32_MAX-9999;
    assert(books_auto_step(&t,0,10,true,false)==AUTO_ADVANCE);
    test_colors_and_presets();
    test_layout();
    test_progress_and_anchor();
    test_gestures();
    test_config();
    printf("books UI logic test OK\n");
    return 0;
}
