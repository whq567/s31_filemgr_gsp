/*
 * 图书应用：书架、EPUB/UTF-8 TXT 阅读、跨章翻页和进度记忆。
 * 文件解析和 EPUB 解压在低优先级 worker 中完成，LVGL 线程只做排版/显示。
 */
#include "books.h"
#include "book_core.h"
#include "app_router.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lvgl.h"
#include "media_rows.h"

static const char *TAG = "books";

LV_FONT_DECLARE(cjk_font_24);
static bool s_large_font;
static uint32_t s_anchor;
// Page numbers use only 12 bits. Old bookmarks default to 24 px.
#define LARGE_PAGE_FLAG 0x8000u
#define BOOKS_CMD_TOC 4
#define TOC_ROWS 5
#define TITLE_BYTES 128
static lv_obj_t *toc, *toc_range, *toc_rows[TOC_ROWS], *font_btn;
static int toc_first, toc_number;
static void toc_show(lv_event_t *e);
static void toc_build(void);
static void font_change(lv_event_t *e);

#define BOOKS_ROOT "/sdcard"
#define BOOKS_PROGRESS_FILE "/sdcard/config/books_progress.txt"
#define BOOKS_MAX_PAGES 4096
#define BOOKS_PAGE_TEXT_CAP 8192
#define BOOKS_BODY_W 420
#define BOOKS_BODY_H 320
#define BOOKS_BODY_LINE_SPACE 2
#define BOOKS_LARGE_ZOOM 341
#define BOOKS_ZOOM_NONE 256
#define BOOKS_PAGE_STEP 8
#define BOOKS_QUEUE_LEN 4
#define BOOKS_WORKER_STACK 10240
#define BOOKS_PROGRESS_SAVE_DELAY_MS 10000
#define BOOKS_SCAN_DELAY_MS 120
#define BOOKS_TICK_MS 40

#define BOOKS_VIEW_SHELF 0
#define BOOKS_VIEW_READER 1

#define BOOKS_CMD_SCAN 0
#define BOOKS_CMD_OPEN 1
#define BOOKS_CMD_CHAPTER 2
#define BOOKS_CMD_CLOSE 3

#define C_BG        lv_color_hex(0x0d1117)
#define C_BAR       lv_color_hex(0x141a22)
#define C_BTN       lv_color_hex(0x21262d)
#define C_CARD      lv_color_hex(0x161b22)
#define C_ACCENT    lv_color_hex(0x2f81f7)
#define C_TEXT      lv_color_hex(0xe6edf3)
#define C_MUTED     lv_color_hex(0x8b949e)
#define C_BORDER    lv_color_hex(0x30363d)

typedef struct {
    uint8_t type;
    uint32_t gen;
    int chapter;
    char path[BOOK_PATH_MAX];
} books_cmd_t;

typedef struct {
    uint32_t gen;
    uint8_t type;
    book_err_t err;
    int chapter_count;
    int chapter_index;
    char *text;
    size_t text_len;
    book_shelf_t *shelf;
} books_result_t;

static lv_obj_t *s_page;
static lv_obj_t *s_shelf_view;
static lv_obj_t *s_reader_view;
static lv_obj_t *s_error_layer;
static lv_obj_t *s_error_label;
static lv_obj_t *s_shelf_note;
static lv_obj_t *s_shelf_msg;
static lv_obj_t *s_shelf_list;
static lv_obj_t *s_reader_title;
static lv_obj_t *s_page_label;
static lv_obj_t *s_page_info;
static lv_obj_t *s_prev_btn;
static lv_obj_t *s_next_btn;
static lv_timer_t *s_tick;
static media_rows_t s_rows;

static bool s_inited;
static bool s_shown;
static bool s_worker_ok;
static bool s_busy;
static bool s_paginating;
static bool s_scan_pending;
static bool s_shelf_error;
static bool s_progress_dirty;
static uint32_t s_scan_due;
static uint32_t s_progress_dirty_at;
static int s_view;
static int s_lines_per_page;
static int s_pending_target_page;

static char s_current_path[BOOK_PATH_MAX];
static char s_pending_open[BOOK_PATH_MAX];

static book_progress_set_t *s_progress;
static book_shelf_t *s_shelf;
static char *s_chapter_text;
static size_t s_chapter_len;
static int s_chapter_count;
static int s_chapter_idx = -1;
static uint32_t *s_page_offsets;
static char *s_page_text;
static int s_page_count;
static int s_page_idx;
static size_t s_pag_offset;

static QueueHandle_t s_cmd_q;
static SemaphoreHandle_t s_result_mu;
static books_result_t s_result;
static bool s_result_ready;
static atomic_uint s_active_gen;

static void *books_alloc(size_t n)
{
    if (!n) {
        n = 1;
    }
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(n);
}

static uint32_t books_next_gen(void)
{
    return atomic_fetch_add(&s_active_gen, 1) + 1;
}

static void books_result_release(books_result_t *r)
{
    if (!r) {
        return;
    }
    if (r->text) {
        book_text_free(r->text);
        r->text = NULL;
    }
    if (r->shelf) {
        free(r->shelf);
        r->shelf = NULL;
    }
    r->text_len = 0;
}

static void books_worker(void *arg)
{
    (void)arg;
    book_t *book = NULL;
    for (;;) {
        books_cmd_t cmd;
        if (xQueueReceive(s_cmd_q, &cmd, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (cmd.type == BOOKS_CMD_CLOSE) {
            if (book) {
                book_close(book);
                book = NULL;
            }
            continue;
        }
        if (atomic_load(&s_active_gen) != cmd.gen) {
            continue;
        }
        books_result_t r;
        memset(&r, 0, sizeof(r));
        r.gen = cmd.gen;
        r.type = cmd.type;
        r.err = BOOK_OK;

        if (cmd.type == BOOKS_CMD_SCAN) {
            book_shelf_t *shelf = books_alloc(sizeof(*shelf));
            if (!shelf) {
                r.err = BOOK_ERR_NO_MEM;
            } else {
                r.err = book_scan_shelf(BOOKS_ROOT, shelf);
                if (r.err == BOOK_OK) {
                    r.shelf = shelf;
                } else {
                    free(shelf);
                }
            }
        } else if (cmd.type == BOOKS_CMD_OPEN) {
            if (book) {
                book_close(book);
                book = NULL;
            }
            book_t *opened = NULL;
            r.err = book_open(cmd.path, &opened);
            if (r.err == BOOK_OK) {
                int count = book_chapter_count(opened);
                if (count <= 0) {
                    r.err = BOOK_ERR_NO_CHAPTERS;
                    book_close(opened);
                } else {
                    int ch = cmd.chapter;
                    if (ch < 0) {
                        ch = 0;
                    } else if (ch >= count) {
                        ch = count - 1;
                    }
                    char *text = NULL;
                    size_t len = 0;
                    r.err = book_read_chapter(opened, ch, &text, &len);
                    if (r.err == BOOK_OK) {
                        r.chapter_count = count;
                        r.chapter_index = ch;
                        r.text = text;
                        r.text_len = len;
                        book = opened;
                    } else {
                        book_close(opened);
                    }
                }
            } else if (opened) {
                book_close(opened);
            }
        } else if (cmd.type == BOOKS_CMD_TOC) {
            r.chapter_index = cmd.chapter;
            r.text = books_alloc(TOC_ROWS * TITLE_BYTES);
            if (r.text) {
                memset(r.text, 0, TOC_ROWS * TITLE_BYTES);
                for (int i = 0; book && i < TOC_ROWS && cmd.chapter+i < book_chapter_count(book); ++i)
                    book_chapter_label(book, cmd.chapter+i, r.text+i*TITLE_BYTES, TITLE_BYTES);
            }
        } else if (cmd.type == BOOKS_CMD_CHAPTER) {
            if (!book) {
                r.err = BOOK_ERR_FORMAT;
            } else {
                int count = book_chapter_count(book);
                if (cmd.chapter < 0 || cmd.chapter >= count) {
                    r.err = BOOK_ERR_ARG;
                } else {
                    char *text = NULL;
                    size_t len = 0;
                    r.err = book_read_chapter(book, cmd.chapter, &text, &len);
                    if (r.err == BOOK_OK) {
                        r.chapter_count = count;
                        r.chapter_index = cmd.chapter;
                        r.text = text;
                        r.text_len = len;
                    }
                }
            }
            if (r.err != BOOK_OK && book) {
                book_close(book);
                book = NULL;
            }
        } else {
            r.err = BOOK_ERR_ARG;
        }

        if (atomic_load(&s_active_gen) != cmd.gen) {
            books_result_release(&r);
            if ((cmd.type == BOOKS_CMD_OPEN || cmd.type == BOOKS_CMD_CHAPTER) && book) {
                book_close(book);
                book = NULL;
            }
            continue;
        }

        xSemaphoreTake(s_result_mu, portMAX_DELAY);
        books_result_t old = {0};
        bool have_old = s_result_ready;
        if (have_old) {
            old = s_result;
        }
        s_result = r;
        s_result_ready = true;
        xSemaphoreGive(s_result_mu);
        if (have_old) {
            books_result_release(&old);
        }
    }
}

static bool books_worker_start(void)
{
    atomic_init(&s_active_gen, 0);
    s_cmd_q = xQueueCreate(BOOKS_QUEUE_LEN, sizeof(books_cmd_t));
    s_result_mu = xSemaphoreCreateMutex();
    if (!s_cmd_q || !s_result_mu) {
        if (s_cmd_q) {
            vQueueDelete(s_cmd_q);
            s_cmd_q = NULL;
        }
        if (s_result_mu) {
            vSemaphoreDelete(s_result_mu);
            s_result_mu = NULL;
        }
        return false;
    }
    if (xTaskCreate(books_worker, "books", BOOKS_WORKER_STACK, NULL, 1, NULL) != pdPASS) {
        vQueueDelete(s_cmd_q);
        s_cmd_q = NULL;
        vSemaphoreDelete(s_result_mu);
        s_result_mu = NULL;
        return false;
    }
    return true;
}

static void books_tick(lv_timer_t *t);
static void books_shelf_home_cb(lv_event_t *e);
static void books_shelf_refresh_cb(lv_event_t *e);
static void books_shelf_row_cb(lv_event_t *e);
static void books_reader_shelf_cb(lv_event_t *e);
static void books_reader_home_cb(lv_event_t *e);
static void books_prev_cb(lv_event_t *e);
static void books_next_cb(lv_event_t *e);
static void books_error_back_cb(lv_event_t *e);

static void books_set_label(lv_obj_t *label, const char *text)
{
    if (!label || !text) {
        return;
    }
    if (strcmp(lv_label_get_text(label), text) != 0) {
        lv_label_set_text(label, text);
    }
}

static bool books_suffix_ci(const char *s, const char *suffix)
{
    size_t sl = strlen(s);
    size_t xl = strlen(suffix);
    if (sl < xl) {
        return false;
    }
    for (size_t i = 0; i < xl; i++) {
        char a = s[sl - xl + i];
        char b = suffix[i];
        if (a >= 'A' && a <= 'Z') {
            a = (char)(a + ('a' - 'A'));
        }
        if (b >= 'A' && b <= 'Z') {
            b = (char)(b + ('a' - 'A'));
        }
        if (a != b) {
            return false;
        }
    }
    return true;
}

static void books_display_name(const char *path, char *out, size_t out_sz)
{
    if (!out || !out_sz) {
        return;
    }
    out[0] = 0;
    if (!path) {
        return;
    }
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    size_t n = strlen(base);
    if (n > 5 && books_suffix_ci(base, ".epub")) {
        n -= 5;
    } else if (n > 4 && books_suffix_ci(base, ".txt")) {
        n -= 4;
    }
    if (n >= out_sz) {
        n = out_sz - 1;
    }
    memcpy(out, base, n);
    out[n] = 0;
}

static lv_obj_t *books_label(lv_obj_t *parent, const char *text, const lv_font_t *font,
                             int x, int y, int w, int h, lv_color_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, text ? text : "");
    lv_obj_set_pos(l, x, y);
    lv_obj_set_size(l, w, h);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    lv_obj_set_style_pad_all(l, 0, 0);
    lv_obj_clear_flag(l, LV_OBJ_FLAG_SCROLLABLE);
    return l;
}

static lv_obj_t *books_button(lv_obj_t *parent, const char *text, int x, int y,
                              int w, int h, lv_event_cb_t cb, void *user)
{
    lv_obj_t *b = lv_btn_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_bg_color(b, C_BTN, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(b, C_ACCENT, LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_radius(b, 10, 0);
    lv_obj_set_style_opa(b, LV_OPA_40, LV_STATE_DISABLED);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, &cjk_font_24, 0);
    lv_obj_set_style_text_color(l, C_TEXT, 0);
    lv_obj_center(l);
    if (cb) {
        lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, user);
    }
    return b;
}

static void books_bind_shelf_row(lv_obj_t *label, int index)
{
    if (!s_shelf || index < 0 || index >= s_shelf->count) {
        lv_label_set_text(label, "");
        return;
    }
    char name[BOOK_PATH_MAX];
    books_display_name(s_shelf->paths[index], name, sizeof(name));
    lv_label_set_text(label, name);
}

static bool books_ui_build(void)
{
    s_page = lv_obj_create(lv_scr_act());
    if (!s_page) {
        return false;
    }
    lv_obj_remove_style_all(s_page);
    lv_obj_set_pos(s_page, 0, 0);
    lv_obj_set_size(s_page, 460, 460);
    lv_obj_set_style_bg_color(s_page, C_BG, 0);
    lv_obj_set_style_bg_opa(s_page, LV_OPA_COVER, 0);
    lv_obj_clear_flag(s_page, LV_OBJ_FLAG_SCROLLABLE);

    s_shelf_view = lv_obj_create(s_page);
    lv_obj_remove_style_all(s_shelf_view);
    lv_obj_set_pos(s_shelf_view, 0, 0);
    lv_obj_set_size(s_shelf_view, 460, 460);
    lv_obj_clear_flag(s_shelf_view, LV_OBJ_FLAG_SCROLLABLE);

    books_button(s_shelf_view, "主页", 12, 8, 84, 40, books_shelf_home_cb, NULL);
    books_label(s_shelf_view, "图书", &cjk_font_24, 112, 8, 160, 40, C_TEXT);
    books_button(s_shelf_view, "刷新", 364, 8, 84, 40, books_shelf_refresh_cb, NULL);
    s_shelf_note = books_label(s_shelf_view, "", &cjk_font_24, 16, 54, 428, 30, C_MUTED);

    s_shelf_list = lv_obj_create(s_shelf_view);
    lv_obj_remove_style_all(s_shelf_list);
    lv_obj_set_pos(s_shelf_list, 4, 88);
    lv_obj_set_size(s_shelf_list, 452, 360);
    lv_obj_set_style_bg_color(s_shelf_list, C_BG, 0);
    lv_obj_set_style_bg_opa(s_shelf_list, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_shelf_list, 4, 0);
    lv_obj_set_scroll_dir(s_shelf_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_shelf_list, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(s_shelf_list, LV_OBJ_FLAG_SCROLL_ELASTIC | LV_OBJ_FLAG_SCROLL_CHAIN);
    media_rows_init(&s_rows, s_shelf_list, books_bind_shelf_row, books_shelf_row_cb, NULL,
                    C_BTN, C_ACCENT, C_TEXT, &cjk_font_24);

    s_shelf_msg = books_label(s_shelf_view, "", &cjk_font_24, 30, 150, 400, 220, C_MUTED);
    lv_obj_set_style_text_align(s_shelf_msg, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_shelf_msg, LV_LABEL_LONG_WRAP);
    lv_obj_add_flag(s_shelf_msg, LV_OBJ_FLAG_HIDDEN);

    s_reader_view = lv_obj_create(s_page);
    lv_obj_remove_style_all(s_reader_view);
    lv_obj_set_pos(s_reader_view, 0, 0);
    lv_obj_set_size(s_reader_view, 460, 460);
    lv_obj_clear_flag(s_reader_view, LV_OBJ_FLAG_SCROLLABLE);
    books_button(s_reader_view, "书架", 12, 8, 84, 40, books_reader_shelf_cb, NULL);
    s_reader_title = books_label(s_reader_view, "图书", &cjk_font_24, 100, 10, 260, 36, C_TEXT);
    lv_obj_set_style_text_align(s_reader_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_reader_title, LV_LABEL_LONG_DOT);
    books_button(s_reader_view, "主页", 364, 8, 84, 40, books_reader_home_cb, NULL);

    s_page_label = books_label(s_reader_view, "", &cjk_font_24, 20, 56, BOOKS_BODY_W,
                               BOOKS_BODY_H, C_TEXT);
    lv_label_set_long_mode(s_page_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_line_space(s_page_label, BOOKS_BODY_LINE_SPACE, 0);
    lv_obj_set_style_transform_pivot_x(s_page_label, 0, 0);
    lv_obj_set_style_transform_pivot_y(s_page_label, 0, 0);
    lv_obj_set_style_transform_zoom(s_page_label, BOOKS_ZOOM_NONE, 0);
    s_page_info = books_label(s_reader_view, "", &cjk_font_24, 20, 380, 420, 28, C_MUTED);
    lv_obj_set_style_text_align(s_page_info, LV_TEXT_ALIGN_CENTER, 0);
    s_prev_btn = books_button(s_reader_view, "上一页", 12, 410, 110, 44, books_prev_cb, NULL);
    books_button(s_reader_view, "目录", 130, 410, 96, 44, toc_show, NULL);
    font_btn = books_button(s_reader_view, "字号+", 234, 410, 96, 44, font_change, NULL);
    s_next_btn = books_button(s_reader_view, "下一页", 338, 410, 110, 44, books_next_cb, NULL);
    toc_build();

    s_error_layer = lv_obj_create(s_page);
    lv_obj_remove_style_all(s_error_layer);
    lv_obj_set_pos(s_error_layer, 0, 0);
    lv_obj_set_size(s_error_layer, 460, 460);
    lv_obj_set_style_bg_color(s_error_layer, C_BG, 0);
    lv_obj_set_style_bg_opa(s_error_layer, LV_OPA_COVER, 0);
    lv_obj_clear_flag(s_error_layer, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_error_layer, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *card = lv_obj_create(s_error_layer);
    lv_obj_remove_style_all(card);
    lv_obj_set_pos(card, 40, 105);
    lv_obj_set_size(card, 380, 250);
    lv_obj_set_style_bg_color(card, C_CARD, 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(card, C_BORDER, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_radius(card, 16, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    s_error_label = books_label(card, "", &cjk_font_24, 20, 22, 340, 150, C_TEXT);
    lv_obj_set_style_text_align(s_error_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_error_label, LV_LABEL_LONG_WRAP);
    lv_obj_t *back = books_button(card, "返回书架", 84, 190, 212, 44,
                                  books_error_back_cb, NULL);
    lv_obj_align(back, LV_ALIGN_BOTTOM_MID, 0, -14);

    lv_obj_add_flag(s_reader_view, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_error_layer, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_page, LV_OBJ_FLAG_HIDDEN);
    return true;
}

/* ---------------- worker 结果和命令 ---------------- */

static bool books_take_result(books_result_t *out)
{
    if (!s_worker_ok || !s_result_mu) {
        return false;
    }
    bool got = false;
    xSemaphoreTake(s_result_mu, portMAX_DELAY);
    if (s_result_ready) {
        *out = s_result;
        memset(&s_result, 0, sizeof(s_result));
        s_result_ready = false;
        got = true;
    }
    xSemaphoreGive(s_result_mu);
    return got;
}

static void books_discard_results(void)
{
    books_result_t r;
    while (books_take_result(&r)) {
        books_result_release(&r);
    }
}

static bool books_send_cmd(uint8_t type, const char *path, int chapter)
{
    if (!s_worker_ok || !s_cmd_q) {
        return false;
    }
    books_cmd_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = type;
    cmd.chapter = chapter;
    cmd.gen = books_next_gen();
    if (path) {
        snprintf(cmd.path, sizeof(cmd.path), "%s", path);
    }
    if (xQueueSend(s_cmd_q, &cmd, 0) != pdTRUE) {
        ESP_LOGW(TAG, "图书命令队列已满");
        return false;
    }
    return true;
}

static void books_close_worker_book(void)
{
    if (!s_worker_ok || !s_cmd_q) {
        return;
    }
    books_cmd_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = BOOKS_CMD_CLOSE;
    cmd.gen = books_next_gen();
    (void)xQueueSend(s_cmd_q, &cmd, 0);
}

/* ---------------- 进度、错误和阅读状态 ---------------- */

static void books_progress_flush(void)
{
    if (!s_progress || !s_progress_dirty) {
        return;
    }
    if (book_progress_save(BOOKS_PROGRESS_FILE, s_progress) == BOOK_OK) {
        s_progress_dirty = false;
    } else {
        s_progress_dirty_at = lv_tick_get();
        ESP_LOGW(TAG, "保存阅读进度失败");
    }
}

static void books_progress_commit(void)
{
    if (!s_progress || !s_current_path[0] || s_chapter_idx < 0 || s_page_count <= 0) {
        return;
    }
    book_progress_update(s_progress, s_current_path, (unsigned)s_chapter_idx,
                         (unsigned)s_page_idx | (s_large_font ? LARGE_PAGE_FLAG : 0));
    s_progress_dirty = true;
    s_progress_dirty_at = lv_tick_get();
}

static void books_error_show(const char *title, book_err_t err)
{
    if (!s_error_layer || !s_error_label) {
        return;
    }
    char msg[256];
    snprintf(msg, sizeof(msg), "%s\n%s", title, book_strerror(err));
    lv_label_set_text(s_error_label, msg);
    lv_obj_clear_flag(s_error_layer, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_error_layer);
}

static void books_error_hide(void)
{
    if (s_error_layer) {
        lv_obj_add_flag(s_error_layer, LV_OBJ_FLAG_HIDDEN);
    }
}

static void books_view_set(int view)
{
    s_view = view;
    if (view == BOOKS_VIEW_READER) {
        lv_obj_add_flag(s_shelf_view, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_reader_view, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_reader_view, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_shelf_view, LV_OBJ_FLAG_HIDDEN);
    }
}

static void books_shelf_message(const char *text)
{
    if (!s_shelf_msg) {
        return;
    }
    if (text && text[0]) {
        books_set_label(s_shelf_msg, text);
        lv_obj_clear_flag(s_shelf_msg, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_shelf_msg, LV_OBJ_FLAG_HIDDEN);
    }
}

static void books_update_shelf_view(void)
{
    if (!s_inited || s_view != BOOKS_VIEW_SHELF) {
        return;
    }
    if (!s_worker_ok) {
        books_set_label(s_shelf_note, "");
        books_shelf_message("阅读器初始化失败");
        return;
    }
    if (s_busy || s_scan_pending) {
        books_set_label(s_shelf_note, "正在扫描书架…");
        if (!s_shelf) {
            books_shelf_message("正在扫描书架…");
        } else {
            books_shelf_message(NULL);
        }
        return;
    }
    if (s_shelf_error) {
        if (s_shelf) {
            char note[64];
            snprintf(note, sizeof(note), "刷新失败，显示上次结果（%d 本）", s_shelf->count);
            books_set_label(s_shelf_note, note);
            books_shelf_message(s_shelf->count ? NULL : "书架为空");
        } else {
            books_set_label(s_shelf_note, "读取存储卡失败");
            books_shelf_message("无法读取 TF 卡\n请检查存储卡");
        }
        return;
    }
    if (!s_shelf) {
        books_set_label(s_shelf_note, "");
        books_shelf_message("正在准备书架…");
        return;
    }
    char note[64];
    snprintf(note, sizeof(note), "共 %d 本%s", s_shelf->count,
             s_shelf->incomplete ? " · 部分未显示" : "");
    books_set_label(s_shelf_note, note);
    if (!s_shelf->count) {
        books_shelf_message("书架为空\n将 EPUB 或 UTF-8 TXT 放到 TF 卡根目录或 Books 目录");
    } else {
        books_shelf_message(NULL);
    }
}

static void books_shelf_refresh_rows(void)
{
    int count = s_shelf ? s_shelf->count : 0;
    media_rows_refresh(&s_rows, count, true);
}

static void books_clear_chapter_state(void)
{
    s_anchor = 0;
    lv_obj_add_flag(toc, LV_OBJ_FLAG_HIDDEN);
    if (s_chapter_text) {
        book_text_free(s_chapter_text);
        s_chapter_text = NULL;
    }
    s_chapter_len = 0;
    s_page_count = 0;
    s_page_idx = 0;
    s_pag_offset = 0;
    s_paginating = false;
}

static void books_release_reader_memory(void)
{
    books_clear_chapter_state();
    s_chapter_count = 0;
    s_chapter_idx = -1;
    if (s_page_offsets) {
        free(s_page_offsets);
        s_page_offsets = NULL;
    }
    if (s_page_text) {
        free(s_page_text);
        s_page_text = NULL;
    }
}

static void books_set_page_message(const char *text)
{
    books_set_label(s_page_label, text ? text : "");
}

/* ---------------- 分页和渲染 ---------------- */

static lv_coord_t books_body_width(void)
{
    return s_large_font ? (lv_coord_t)((BOOKS_BODY_W * BOOKS_ZOOM_NONE) / BOOKS_LARGE_ZOOM)
                        : BOOKS_BODY_W;
}

static lv_coord_t books_body_height(void)
{
    return s_large_font ? (lv_coord_t)((BOOKS_BODY_H * BOOKS_ZOOM_NONE) / BOOKS_LARGE_ZOOM)
                        : BOOKS_BODY_H;
}

static lv_coord_t books_line_space(void)
{
    return s_large_font ? 1 : BOOKS_BODY_LINE_SPACE;
}

static int books_max_lines(void)
{
    int lines = books_body_height() / (cjk_font_24.line_height + books_line_space());
    return lines > 0 ? lines : 1;
}

static void books_render_page(void)
{
    if (!s_page_label) {
        return;
    }
    if (!s_chapter_text || s_chapter_count <= 0 || s_chapter_idx < 0 ||
        s_page_count <= 0 || s_page_idx < 0 || s_page_idx >= s_page_count) {
        books_set_page_message("");
        return;
    }
    if (!s_chapter_len) {
        books_set_page_message("（本章无正文）");
        return;
    }
    if (!s_page_text) {
        return;
    }
    const char *lp = s_chapter_text + s_page_offsets[s_page_idx];
    int limit = s_lines_per_page;
    int lines = 0;
    size_t out = 0;
    while (*lp && lines < limit) {
        lv_coord_t width = 0;
        uint32_t n = _lv_txt_get_next_line(lp, &cjk_font_24, 0, books_body_width(),
                                           &width, LV_TEXT_FLAG_NONE);
        if (!n) {
            break;
        }
        size_t copy = n;
        while (copy && (lp[copy - 1] == '\n' || lp[copy - 1] == '\r')) {
            copy--;
        }
        if (lines) {
            if (out + 1 >= BOOKS_PAGE_TEXT_CAP) {
                break;
            }
            s_page_text[out++] = '\n';
        }
        if (out + copy >= BOOKS_PAGE_TEXT_CAP) {
            copy = BOOKS_PAGE_TEXT_CAP - 1 - out;
            memcpy(s_page_text + out, lp, copy);
            out += copy;
            break;
        }
        memcpy(s_page_text + out, lp, copy);
        out += copy;
        lp += n;
        lines++;
    }
    s_page_text[out] = 0;
    books_set_page_message(s_page_text);
}

static void books_update_reader_ui(void)
{
    char info[80];
    if (s_busy) {
        snprintf(info, sizeof(info), "正在加载…");
    } else if (s_paginating) {
        snprintf(info, sizeof(info), "正在排版…");
    } else if (s_chapter_count > 0 && s_page_count > 0 && s_chapter_idx >= 0) {
        snprintf(info, sizeof(info), "第 %d/%d 章  %d/%d 页", s_chapter_idx + 1,
                 s_chapter_count, s_page_idx + 1, s_page_count);
    } else {
        info[0] = 0;
    }
    books_set_label(s_page_info, info);
    bool idle = !s_busy && !s_paginating && s_page_count > 0;
    bool can_prev = idle && (s_page_idx > 0 || s_chapter_idx > 0);
    bool can_next = idle && (s_page_idx + 1 < s_page_count ||
                            s_chapter_idx + 1 < s_chapter_count);
    if (can_prev) {
        lv_obj_clear_state(s_prev_btn, LV_STATE_DISABLED);
    } else {
        lv_obj_add_state(s_prev_btn, LV_STATE_DISABLED);
    }
    if (can_next) {
        lv_obj_clear_state(s_next_btn, LV_STATE_DISABLED);
    } else {
        lv_obj_add_state(s_next_btn, LV_STATE_DISABLED);
    }
}

static void books_finish_pagination(void)
{
    s_paginating = false;
    if (s_page_count <= 0) {
        books_error_show("章节排版失败", BOOK_ERR_FORMAT);
        return;
    }
    if (s_anchor) {
        s_page_idx = 0;
        while (s_page_idx+1 < s_page_count && s_page_offsets[s_page_idx+1] <= s_anchor)
            ++s_page_idx;
        s_anchor = 0;
    } else if (s_pending_target_page < 0 || s_pending_target_page >= s_page_count) {
        s_page_idx = s_page_count - 1;
    } else {
        s_page_idx = s_pending_target_page;
    }
    s_pending_target_page = 0;
    books_render_page();
    books_update_reader_ui();
    books_progress_commit();
}

static void books_begin_pagination(int target_page)
{
    s_pending_target_page = target_page;
    s_page_count = 0;
    s_pag_offset = 0;
    s_paginating = true;
    if (!s_page_offsets) {
        s_page_offsets = books_alloc((size_t)BOOKS_MAX_PAGES * sizeof(uint32_t));
    }
    if (!s_page_text) {
        s_page_text = books_alloc(BOOKS_PAGE_TEXT_CAP);
    }
    if (!s_page_offsets || !s_page_text) {
        s_paginating = false;
        books_error_show("无法打开章节", BOOK_ERR_NO_MEM);
        books_update_reader_ui();
        return;
    }
    if (!s_chapter_len) {
        s_page_offsets[0] = 0;
        s_page_count = 1;
        books_finish_pagination();
        return;
    }
    books_set_page_message("正在排版…");
    books_update_reader_ui();
}

static void books_paginate_step(void)
{
    if (!s_paginating || !s_chapter_text || !s_page_offsets) {
        return;
    }
    int limit = s_lines_per_page;
    for (int step = 0; step < BOOKS_PAGE_STEP && s_paginating; step++) {
        if (s_page_count >= BOOKS_MAX_PAGES) {
            s_paginating = false;
            books_error_show("章节过长", BOOK_ERR_TOO_LARGE);
            books_update_reader_ui();
            return;
        }
        if (s_pag_offset >= s_chapter_len) {
            books_finish_pagination();
            return;
        }
        s_page_offsets[s_page_count++] = (uint32_t)s_pag_offset;
        const char *lp = s_chapter_text + s_pag_offset;
        int lines = 0;
        while (*lp && lines < limit) {
            lv_coord_t width = 0;
            uint32_t n = _lv_txt_get_next_line(lp, &cjk_font_24, 0, books_body_width(),
                                               &width, LV_TEXT_FLAG_NONE);
            if (!n) {
                break;
            }
            lp += n;
            lines++;
        }
        size_t next = (size_t)(lp - s_chapter_text);
        if (next <= s_pag_offset || next > s_chapter_len) {
            s_paginating = false;
            books_error_show("章节排版失败", BOOK_ERR_FORMAT);
            books_update_reader_ui();
            return;
        }
        s_pag_offset = next;
        if (s_pag_offset >= s_chapter_len) {
            books_finish_pagination();
            return;
        }
    }
}

/* ---------------- 命令与结果 ---------------- */

static void books_handle_result(books_result_t *r)
{
    if (r->type == BOOKS_CMD_TOC) {
        if (r->text && toc_first == r->chapter_index) {
            for (int i = 0; i < TOC_ROWS && toc_first+i < s_chapter_count; ++i) {
                char *name = r->text+i*TITLE_BYTES;
                if (*name) lv_label_set_text_fmt(lv_obj_get_child(toc_rows[i], 0),
                                                "%d   %s", toc_first+i+1, name);
            }
        }
        return;
    }
    if (r->type == BOOKS_CMD_SCAN) {
        s_busy = false;
        if (r->err == BOOK_OK && r->shelf) {
            if (s_shelf) {
                free(s_shelf);
            }
            s_shelf = r->shelf;
            r->shelf = NULL;
            s_shelf_error = false;
            books_shelf_refresh_rows();
            lv_obj_scroll_to_y(s_shelf_list, 0, LV_ANIM_OFF);
        } else {
            s_shelf_error = true;
            if (r->err != BOOK_OK) {
                ESP_LOGW(TAG, "书架扫描失败: %s", book_strerror(r->err));
            }
        }
        if (s_view == BOOKS_VIEW_SHELF) {
            books_update_shelf_view();
        }
        return;
    }
    if (r->type != BOOKS_CMD_OPEN && r->type != BOOKS_CMD_CHAPTER) {
        return;
    }
    s_busy = false;
    if (r->err != BOOK_OK || !r->text) {
        s_paginating = false;
        books_update_reader_ui();
        books_error_show(r->type == BOOKS_CMD_OPEN ? "无法打开图书" : "无法读取章节",
                         r->err == BOOK_OK ? BOOK_ERR_FORMAT : r->err);
        return;
    }
    if (s_chapter_text) {
        book_text_free(s_chapter_text);
    }
    s_chapter_text = r->text;
    r->text = NULL;
    s_chapter_len = r->text_len;
    s_chapter_count = r->chapter_count;
    s_chapter_idx = r->chapter_index;
    s_page_count = 0;
    s_page_idx = 0;
    s_pag_offset = 0;
    s_paginating = false;
    books_error_hide();
    books_view_set(BOOKS_VIEW_READER);
    books_begin_pagination(s_pending_target_page);
}

static void books_tick(lv_timer_t *t)
{
    (void)t;
    if (!s_shown) {
        return;
    }
    books_result_t r;
    while (books_take_result(&r)) {
        if (r.gen != atomic_load(&s_active_gen)) {
            books_result_release(&r);
            continue;
        }
        books_handle_result(&r);
        books_result_release(&r);
    }
    if (s_scan_pending && !s_busy && s_view == BOOKS_VIEW_SHELF &&
        (int32_t)(lv_tick_get() - s_scan_due) >= 0) {
        s_scan_pending = false;
        s_shelf_error = false;
        s_busy = true;
        books_update_shelf_view();
        if (!books_send_cmd(BOOKS_CMD_SCAN, NULL, 0)) {
            s_busy = false;
            s_shelf_error = true;
            books_update_shelf_view();
        }
    }
    if (s_paginating) {
        books_paginate_step();
    }
    if (s_progress_dirty &&
        (uint32_t)(lv_tick_get() - s_progress_dirty_at) >= BOOKS_PROGRESS_SAVE_DELAY_MS) {
        books_progress_flush();
    }
}

static void books_start_chapter(int chapter, int target_page)
{
    if (s_busy || s_paginating || !s_worker_ok) {
        return;
    }
    books_clear_chapter_state();
    s_pending_target_page = target_page;
    s_busy = true;
    s_paginating = false;
    books_set_page_message("正在加载章节…");
    books_update_reader_ui();
    if (!books_send_cmd(BOOKS_CMD_CHAPTER, NULL, chapter)) {
        s_busy = false;
        books_update_reader_ui();
        books_error_show("无法读取章节", BOOK_ERR_IO);
    }
}

static void books_set_font(bool large)
{
    s_large_font = large;
    s_lines_per_page = books_max_lines();
    lv_obj_set_style_text_font(s_page_label, &cjk_font_24, 0);
    lv_obj_set_style_text_line_space(s_page_label, books_line_space(), 0);
    lv_obj_set_style_transform_pivot_x(s_page_label, 0, 0);
    lv_obj_set_style_transform_pivot_y(s_page_label, 0, 0);
    lv_obj_set_size(s_page_label, books_body_width(), books_body_height());
    lv_obj_set_style_transform_zoom(s_page_label,
                                    large ? BOOKS_LARGE_ZOOM : BOOKS_ZOOM_NONE, 0);
    books_set_label(lv_obj_get_child(font_btn, 0), large ? "字号-" : "字号+");
}

static void font_change(lv_event_t *e)
{
    (void)e;
    if (s_busy || s_paginating || !s_page_count) return;
    s_anchor = s_page_offsets[s_page_idx];
    books_set_font(!s_large_font);
    books_begin_pagination(0);
}

static void toc_refresh(int first)
{
    toc_first = first;
    toc_number = 0;
    int end = first + TOC_ROWS;
    if (end > s_chapter_count) end = s_chapter_count;
    lv_label_set_text_fmt(toc_range, "目录  %d-%d / %d", first+1, end, s_chapter_count);
    for (int i = 0; i < TOC_ROWS; ++i) {
        lv_obj_t *row = toc_rows[i];
        if (first+i >= end) {
            lv_obj_add_flag(row, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_clear_flag(row, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_color(row, first+i == s_chapter_idx ? C_ACCENT : C_CARD, 0);
        lv_label_set_text_fmt(lv_obj_get_child(row, 0), "第 %d 章", first+i+1);
    }
    books_send_cmd(BOOKS_CMD_TOC, NULL, first);
}

static void toc_show(lv_event_t *e)
{
    (void)e;
    if (s_busy || s_paginating || !s_page_count || s_chapter_count < 1) return;
    toc_refresh(s_chapter_idx / TOC_ROWS * TOC_ROWS);
    lv_obj_clear_flag(toc, LV_OBJ_FLAG_HIDDEN);
}

enum { TOC_BACK = 10, TOC_PREV, TOC_NEXT, TOC_CLEAR, TOC_GO, TOC_ROW };
static void toc_press(lv_event_t *e)
{
    int key = (intptr_t)lv_event_get_user_data(e);
    if (key < 10) {
        int n = toc_number * 10 + key;
        if (n > s_chapter_count) {
            toc_number = 0;
            lv_label_set_text_fmt(toc_range, "请输入 1-%d", s_chapter_count);
        } else {
            toc_number = n;
            lv_label_set_text_fmt(toc_range, "跳到第 %d 章", n);
        }
    } else if (key == TOC_BACK) {
        lv_obj_add_flag(toc, LV_OBJ_FLAG_HIDDEN);
    } else if (key == TOC_PREV || key == TOC_NEXT || key == TOC_CLEAR) {
        int start = toc_first;
        if (key == TOC_PREV && start >= TOC_ROWS) start -= TOC_ROWS;
        if (key == TOC_NEXT && start+TOC_ROWS < s_chapter_count) start += TOC_ROWS;
        toc_refresh(start);
    } else {
        int chapter = key == TOC_GO ? toc_number-1 : toc_first+key-TOC_ROW;
        if (chapter < 0 || chapter >= s_chapter_count) return;
        lv_obj_add_flag(toc, LV_OBJ_FLAG_HIDDEN);
        books_start_chapter(chapter, 0);
    }
}

static void toc_build(void)
{
    toc = lv_obj_create(s_reader_view);
    lv_obj_remove_style_all(toc);
    lv_obj_set_size(toc, 460, 460);
    lv_obj_set_style_bg_color(toc, C_BG, 0);
    lv_obj_set_style_bg_opa(toc, LV_OPA_COVER, 0);
    lv_obj_clear_flag(toc, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(toc, LV_OBJ_FLAG_HIDDEN);
    toc_range = books_label(toc, "", &cjk_font_24, 16, 12, 340, 36, C_TEXT);
    books_button(toc, "返回", 360, 6, 88, 42, toc_press, (void *)TOC_BACK);
    for (int i = 0; i < TOC_ROWS; ++i) {
        toc_rows[i] = books_button(toc, "", 12, 54+i*46, 436, 42, toc_press,
                                   (void *)(intptr_t)(TOC_ROW+i));
        lv_obj_t *label = lv_obj_get_child(toc_rows[i], 0);
        lv_obj_set_width(label, 412);
        lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    }
    for (int i = 0; i < 10; ++i) {
        char number[] = {(char)('0'+(i+1)%10), 0};
        books_button(toc, number, 12+(i%5)*88, 290+(i/5)*52, 84, 46,
                     toc_press, (void *)(intptr_t)((i+1)%10));
    }
    books_button(toc, "上页", 12, 400, 104, 48, toc_press, (void *)TOC_PREV);
    books_button(toc, "下页", 122, 400, 104, 48, toc_press, (void *)TOC_NEXT);
    books_button(toc, "清空", 232, 400, 104, 48, toc_press, (void *)TOC_CLEAR);
    lv_obj_t *go = books_button(toc, "跳转", 342, 400, 106, 48, toc_press, (void *)TOC_GO);
    lv_obj_set_style_bg_color(go, C_ACCENT, 0);
}

static void books_begin_open(const char *path)
{
    if (!path || !path[0]) {
        return;
    }
    if (!s_worker_ok) {
        books_error_show("无法打开图书", BOOK_ERR_IO);
        return;
    }
    books_progress_flush();
    books_release_reader_memory();
    books_error_hide();
    snprintf(s_current_path, sizeof(s_current_path), "%s", path);
    s_scan_pending = false;
    s_paginating = false;
    s_pending_target_page = 0;
    int chapter = 0;
    int page = 0;
    if (s_progress) {
        const book_progress_entry_t *e = book_progress_find(s_progress, path);
        if (e) {
            chapter = e->chapter;
            page = e->page & ~LARGE_PAGE_FLAG;
            books_set_font((e->page & LARGE_PAGE_FLAG) != 0);
        }
    }
    s_pending_target_page = page;
    s_busy = true;
    char title[BOOK_PATH_MAX];
    books_display_name(path, title, sizeof(title));
    books_set_label(s_reader_title, title[0] ? title : "图书");
    books_set_page_message("正在打开图书…");
    books_view_set(BOOKS_VIEW_READER);
    books_update_reader_ui();
    if (!books_send_cmd(BOOKS_CMD_OPEN, path, chapter)) {
        s_busy = false;
        books_update_reader_ui();
        books_error_show("无法打开图书", BOOK_ERR_IO);
    }
}

static void books_show_shelf_now(void)
{
    if (!s_inited) {
        return;
    }
    books_progress_flush();
    books_release_reader_memory();
    s_current_path[0] = 0;
    s_busy = false;
    s_paginating = false;
    s_pending_target_page = 0;
    s_scan_pending = false;
    books_close_worker_book();
    books_error_hide();
    books_view_set(BOOKS_VIEW_SHELF);
    books_shelf_refresh_rows();
    books_update_shelf_view();
    if (!s_shelf && s_worker_ok) {
        s_scan_pending = true;
        s_scan_due = lv_tick_get() + BOOKS_SCAN_DELAY_MS;
        books_update_shelf_view();
    }
}

/* ---------------- 回调 ---------------- */

static void books_shelf_home_cb(lv_event_t *e)
{
    (void)e;
    app_open(APP_HOME);
}

static void books_reader_home_cb(lv_event_t *e)
{
    (void)e;
    app_open(APP_HOME);
}

static void books_shelf_refresh_cb(lv_event_t *e)
{
    (void)e;
    if (!s_shown || s_busy || !s_worker_ok) {
        return;
    }
    s_scan_pending = false;
    s_shelf_error = false;
    s_busy = true;
    books_update_shelf_view();
    if (!books_send_cmd(BOOKS_CMD_SCAN, NULL, 0)) {
        s_busy = false;
        s_shelf_error = true;
        books_update_shelf_view();
    }
}

static void books_shelf_row_cb(lv_event_t *e)
{
    if (s_busy || !s_shelf) {
        return;
    }
    lv_obj_t *row = lv_event_get_target(e);
    int index = (int)(intptr_t)lv_obj_get_user_data(row);
    if (index < 0 || index >= s_shelf->count) {
        return;
    }
    char path[BOOK_PATH_MAX];
    snprintf(path, sizeof(path), "%s", s_shelf->paths[index]);
    books_begin_open(path);
}

static void books_reader_shelf_cb(lv_event_t *e)
{
    (void)e;
    books_show_shelf_now();
}

static void books_prev_cb(lv_event_t *e)
{
    (void)e;
    if (!s_shown || s_view != BOOKS_VIEW_READER || s_busy || s_paginating ||
        s_page_count <= 0) {
        return;
    }
    if (s_page_idx > 0) {
        s_page_idx--;
        books_render_page();
        books_update_reader_ui();
        books_progress_commit();
    } else if (s_chapter_idx > 0) {
        books_start_chapter(s_chapter_idx - 1, -1);
    }
}

static void books_next_cb(lv_event_t *e)
{
    (void)e;
    if (!s_shown || s_view != BOOKS_VIEW_READER || s_busy || s_paginating ||
        s_page_count <= 0) {
        return;
    }
    if (s_page_idx + 1 < s_page_count) {
        s_page_idx++;
        books_render_page();
        books_update_reader_ui();
        books_progress_commit();
    } else if (s_chapter_idx + 1 < s_chapter_count) {
        books_start_chapter(s_chapter_idx + 1, 0);
    }
}

static void books_error_back_cb(lv_event_t *e)
{
    (void)e;
    books_error_hide();
    books_show_shelf_now();
}

/* ---------------- 对外接口 ---------------- */

static bool books_ui_init(void)
{
    if (!books_ui_build()) {
        return false;
    }
    s_lines_per_page = books_max_lines();
    s_worker_ok = books_worker_start();
    if (!s_worker_ok) {
        ESP_LOGE(TAG, "图书后台任务创建失败");
    }
    s_tick = lv_timer_create(books_tick, BOOKS_TICK_MS, NULL);
    if (!s_tick) {
        s_worker_ok = false;
        ESP_LOGE(TAG, "图书定时器创建失败");
    } else {
        lv_timer_pause(s_tick);
    }
    (void)mkdir("/sdcard/config", 0777);
    s_progress = books_alloc(sizeof(*s_progress));
    if (s_progress) {
        book_progress_clear(s_progress);
        (void)book_progress_load(BOOKS_PROGRESS_FILE, s_progress);
    } else {
        ESP_LOGW(TAG, "阅读进度缓冲分配失败");
    }
    s_view = BOOKS_VIEW_SHELF;
    s_inited = true;
    return true;
}

void books_show(void)
{
    if (!s_inited) {
        if (!books_ui_init()) {
            return;
        }
    }
    books_discard_results();
    s_shown = true;
    s_busy = false;
    s_paginating = false;
    s_scan_pending = false;
    s_shelf_error = false;
    books_error_hide();
    lv_obj_clear_flag(s_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_page);
    books_view_set(BOOKS_VIEW_SHELF);
    if (s_tick) {
        lv_timer_resume(s_tick);
    }
    if (!s_progress) {
        s_progress = books_alloc(sizeof(*s_progress));
        if (s_progress) {
            book_progress_clear(s_progress);
            (void)book_progress_load(BOOKS_PROGRESS_FILE, s_progress);
        }
    }
    if (s_pending_open[0]) {
        char path[BOOK_PATH_MAX];
        snprintf(path, sizeof(path), "%s", s_pending_open);
        s_pending_open[0] = 0;
        books_begin_open(path);
        return;
    }
    books_shelf_refresh_rows();
    books_update_shelf_view();
    if (!s_shelf && s_worker_ok) {
        s_scan_pending = true;
        s_scan_due = lv_tick_get() + BOOKS_SCAN_DELAY_MS;
        books_update_shelf_view();
    }
}

void books_hide(void)
{
    if (!s_inited) {
        return;
    }
    books_progress_flush();
    s_shown = false;
    s_busy = false;
    s_paginating = false;
    s_scan_pending = false;
    s_shelf_error = false;
    books_close_worker_book();
    books_result_t r;
    while (books_take_result(&r)) {
        books_result_release(&r);
    }
    books_release_reader_memory();
    if (s_shelf) {
        free(s_shelf);
        s_shelf = NULL;
    }
    books_shelf_refresh_rows();
    s_current_path[0] = 0;
    s_pending_open[0] = 0;
    s_pending_target_page = 0;
    books_error_hide();
    if (s_tick) {
        lv_timer_pause(s_tick);
    }
    if (s_page) {
        lv_obj_add_flag(s_page, LV_OBJ_FLAG_HIDDEN);
    }
}

bool books_open_path(const char *path)
{
    if (!path || !path[0]) {
        return false;
    }
    size_t n = strlen(path);
    if (n >= sizeof(s_pending_open)) {
        return false;
    }
    if (!s_shown) {
        memcpy(s_pending_open, path, n + 1);
        return true;
    }
    if (!s_worker_ok) {
        return false;
    }
    books_begin_open(path);
    return true;
}
