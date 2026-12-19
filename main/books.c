/*
 * 图书应用：书架、EPUB/UTF-8 TXT 阅读、跨章翻页和进度记忆。
 * 文件解析和 EPUB 解压在低优先级 worker 中完成，LVGL 线程只做排版/显示。
 */
#include "books.h"
#include "book_core.h"
#include "books_ui.h"
#include "app_router.h"
#include "desk_clock.h"
#include "sensors.h"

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

static const char *TAG = "books";

LV_FONT_DECLARE(cjk_font_24);
static bool s_large_font;
static bool s_anchor_valid;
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

static void books_touch_cb(lv_event_t *e);
static void books_menu_mask_cb(lv_event_t *e);
static void books_menu_close_cb(lv_event_t *e);
static void books_appearance_open_cb(lv_event_t *e);
static void books_appearance_back_cb(lv_event_t *e);
static void books_preset_cb(lv_event_t *e);
static void books_bg_swatch_cb(lv_event_t *e);
static void books_fg_swatch_cb(lv_event_t *e);
static void books_line_dec_cb(lv_event_t *e);
static void books_line_inc_cb(lv_event_t *e);
static void books_margin_dec_cb(lv_event_t *e);
static void books_margin_inc_cb(lv_event_t *e);
static void books_status_toggle_cb(lv_event_t *e);
static void books_style_apply_msg(const char *text, bool error);
static void books_refresh_clock_battery(void);
static void books_update_reader_ui(void);
static void books_menu_set(bool open);
static void books_hide_reader_overlays(void);
static void books_apply_reader_style(void);
static void books_font_set(bool large);
static void books_turn_prev(void);
static void books_turn_next(void);
static bool books_style_set(const books_ui_style_t *next);
static bool books_style_save(void);
static void books_style_load(void);
static void books_appearance_build(void);
static void books_appearance_refresh(void);

#define BOOKS_ROOT "/sdcard"
#define BOOKS_PROGRESS_FILE "/sdcard/config/books_progress.txt"
#define BOOKS_STYLE_FILE "/sdcard/config/books_reader.cfg"
#define BOOKS_MAX_PAGES 4096
#define BOOKS_PAGE_TEXT_CAP 8192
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
#define C_WARN      lv_color_hex(0xf85149)

typedef struct {
    uint8_t type;
    uint32_t gen;
    int chapter;
    uint32_t offset;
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
static lv_obj_t *s_touch_layer;
static lv_obj_t *s_status_bar;
static lv_obj_t *s_status_time;
static lv_obj_t *s_status_progress;
static lv_obj_t *s_status_battery;
static lv_obj_t *s_menu_layer;
static lv_obj_t *s_menu_time;
static lv_obj_t *s_menu_battery;
static lv_obj_t *s_menu_progress;
static lv_obj_t *s_menu_pages;
static lv_obj_t *s_appearance_layer;
static lv_obj_t *s_preset_btn[BOOKS_UI_PRESET_COUNT];
static lv_obj_t *s_bg_swatch[BOOKS_UI_BG_COUNT];
static lv_obj_t *s_fg_swatch[BOOKS_UI_FG_COUNT];
static lv_obj_t *s_line_dec_btn;
static lv_obj_t *s_line_inc_btn;
static lv_obj_t *s_line_value;
static lv_obj_t *s_margin_dec_btn;
static lv_obj_t *s_margin_inc_btn;
static lv_obj_t *s_margin_value;
static lv_obj_t *s_status_toggle_btn;
static lv_obj_t *s_appearance_msg;
static lv_obj_t *s_prev_btn;
static lv_obj_t *s_next_btn;
static lv_timer_t *s_tick;
static void library_build(void);
static void library_refresh(void);
static void library_result(books_result_t *r);
static void library_tools(lv_event_t *e);
static void library_close(void);
static uint32_t find_offset;
static atomic_int find_chapter;
static void library_status(void);

static books_ui_style_t s_style;
static books_ui_touch_t s_touch;
static uint32_t s_info_next_ms;
static bool s_style_dirty;

static bool s_inited;
static bool s_shown;
static bool s_menu_open;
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

#include "book_find.h"
#include "books_art.inc"
#define CMD_ART 5
#define CMD_TEXT 6
#define CMD_TITLE 7
#define CMD_PLATE 8
static lv_obj_t *plate_obj,*auto_btn;
static lv_img_dsc_t plate;
static int plate_index=-1;
static uint32_t plate_gen,auto_since;
static bool plate_wait;
static unsigned auto_mode;
static const unsigned auto_seconds[]={0,10,20,30,60};
static bool library_visible(void);
static void auto_change(lv_event_t *e);
static void plate_clear(void)
{
    if(plate_obj) lv_obj_add_flag(plate_obj,LV_OBJ_FLAG_HIDDEN);
    if(plate.data) {
        lv_img_cache_invalidate_src(&plate);
        free((void*)plate.data);
        plate.data=NULL;
    }
    plate_index=-1;
    plate_wait=false;
    plate_gen=0;
    auto_since=lv_tick_get();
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

        if (cmd.type == CMD_PLATE) {
            r.chapter_index=cmd.chapter;
            r.text=books_picture(NULL,book,cmd.chapter);
        } else if (cmd.type == CMD_ART) {
            r.chapter_index=cmd.chapter;
            r.text=books_picture(cmd.path,NULL,0);
        } else if (cmd.type == CMD_TEXT || cmd.type == CMD_TITLE) {
            book_batch_t *batch=books_alloc(sizeof(*batch));
            if(batch && book) {
                *batch=(book_batch_t){.chapter=cmd.chapter,.offset=cmd.offset};
                book_find_batch(book,batch,cmd.path,cmd.type==CMD_TITLE,find_cancel,cmd.gen,&find_chapter);
                r.text=(char*)batch;
            } else free(batch);
        } else if (cmd.type == BOOKS_CMD_SCAN) {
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
static void books_start_chapter(int chapter, int target_page);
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

static void books_style_load(void)
{
    books_ui_style_defaults(&s_style);
    s_style_dirty = false;

    FILE *fp = fopen(BOOKS_STYLE_FILE, "rb");
    if (!fp) {
        return;
    }
    char buf[BOOKS_UI_CONFIG_TEXT_MAX + 1];
    size_t n = fread(buf, 1, sizeof(buf), fp);
    fclose(fp);
    if (n > BOOKS_UI_CONFIG_TEXT_MAX) {
        ESP_LOGW(TAG, "阅读外观配置过大，使用默认值");
        return;
    }
    books_ui_style_t loaded;
    if (!books_ui_style_parse(buf, n, &loaded)) {
        ESP_LOGW(TAG, "阅读外观配置无效，使用默认值");
        return;
    }
    s_style = loaded;
}

static bool books_style_save(void)
{
    char text[BOOKS_UI_CONFIG_TEXT_MAX];
    size_t len = books_ui_style_format(&s_style, text, sizeof(text));
    if (!len) {
        return false;
    }

    char tmp[sizeof(BOOKS_STYLE_FILE) + 8];
    int tn = snprintf(tmp, sizeof(tmp), "%s.tmp", BOOKS_STYLE_FILE);
    if (tn < 0 || (size_t)tn >= sizeof(tmp)) {
        return false;
    }
    FILE *fp = fopen(tmp, "wb");
    if (!fp) {
        s_style_dirty = true;
        return false;
    }
    bool ok = fwrite(text, 1, len, fp) == len;
    if (fclose(fp) != 0) {
        ok = false;
    }
    if (!ok) {
        remove(tmp);
        s_style_dirty = true;
        return false;
    }
    remove(BOOKS_STYLE_FILE);
    if (rename(tmp, BOOKS_STYLE_FILE) != 0) {
        remove(tmp);
        s_style_dirty = true;
        return false;
    }
    s_style_dirty = false;
    return true;
}

static void books_apply_reader_style(void)
{
    books_ui_layout_t layout = books_ui_layout_compute(&s_style, s_large_font);
    s_lines_per_page = layout.max_lines;

    if (s_reader_view) {
        lv_obj_set_style_bg_color(s_reader_view, lv_color_hex(s_style.bg), 0);
        lv_obj_set_style_bg_opa(s_reader_view, LV_OPA_COVER, 0);
    }
    if (s_page_label) {
        lv_obj_set_pos(s_page_label, layout.body_x, layout.body_y);
        lv_obj_set_size(s_page_label, layout.logical_w, layout.logical_h);
        lv_obj_set_style_text_color(s_page_label, lv_color_hex(s_style.fg), 0);
        lv_obj_set_style_text_line_space(s_page_label, s_style.line_space, 0);
        lv_obj_set_style_transform_pivot_x(s_page_label, 0, 0);
        lv_obj_set_style_transform_pivot_y(s_page_label, 0, 0);
        lv_obj_set_style_transform_zoom(s_page_label, layout.zoom, 0);
    }
    if (s_status_bar) {
        if (s_style.status_bar) {
            lv_obj_clear_flag(s_status_bar, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_status_bar, LV_OBJ_FLAG_HIDDEN);
        }
        int margin = (int)s_style.margin;
        int progress_w = BOOKS_UI_WIDTH - margin * 2 - 140;
        if (progress_w < 80) {
            progress_w = 80;
        }
        if (s_status_time) {
            lv_obj_set_pos(s_status_time, margin, 1);
            lv_obj_set_size(s_status_time, 64, 26);
            lv_obj_set_style_text_color(s_status_time, lv_color_hex(s_style.fg), 0);
        }
        if (s_status_progress) {
            lv_obj_set_pos(s_status_progress, margin + 70, 1);
            lv_obj_set_size(s_status_progress, progress_w, 26);
            lv_obj_set_style_text_color(s_status_progress, lv_color_hex(s_style.fg), 0);
        }
        if (s_status_battery) {
            lv_obj_set_pos(s_status_battery, BOOKS_UI_WIDTH - margin - 70, 1);
            lv_obj_set_size(s_status_battery, 70, 26);
            lv_obj_set_style_text_color(s_status_battery, lv_color_hex(s_style.fg), 0);
        }
    }
    if (font_btn) {
        lv_obj_t *label = lv_obj_get_child(font_btn, 0);
        if (label) {
            books_set_label(label, s_large_font ? "字号-" : "字号+");
        }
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
    lv_obj_clear_flag(l, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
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
    lv_obj_clear_flag(l, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_center(l);
    if (cb) {
        lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, user);
    }
    return b;
}

static lv_obj_t *books_swatch(lv_obj_t *parent, int x, int y, int size, uint32_t color,
                              lv_event_cb_t cb, int index)
{
    lv_obj_t *sw = lv_btn_create(parent);
    if (!sw) {
        return NULL;
    }
    lv_obj_remove_style_all(sw);
    lv_obj_set_pos(sw, x, y);
    lv_obj_set_size(sw, size, size);
    lv_obj_set_style_bg_color(sw, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(sw, 8, 0);
    lv_obj_set_style_border_width(sw, 1, 0);
    lv_obj_set_style_border_color(sw, C_BORDER, 0);
    if (cb) {
        lv_obj_add_event_cb(sw, cb, LV_EVENT_CLICKED, (void *)(intptr_t)index);
    }
    return sw;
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
    library_build();

    s_shelf_msg = books_label(s_shelf_view, "", &cjk_font_24, 30, 150, 400, 220, C_MUTED);
    lv_obj_set_style_text_align(s_shelf_msg, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_shelf_msg, LV_LABEL_LONG_WRAP);
    lv_obj_add_flag(s_shelf_msg, LV_OBJ_FLAG_HIDDEN);

    s_reader_view = lv_obj_create(s_page);
    lv_obj_remove_style_all(s_reader_view);
    lv_obj_set_pos(s_reader_view, 0, 0);
    lv_obj_set_size(s_reader_view, 460, 460);
    lv_obj_clear_flag(s_reader_view, LV_OBJ_FLAG_SCROLLABLE);
    s_page_label = books_label(s_reader_view, "", &cjk_font_24, 20, 20, 420, 420, C_TEXT);
    lv_label_set_long_mode(s_page_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_line_space(s_page_label, BOOKS_UI_DEFAULT_LINE_SPACE, 0);
    lv_obj_set_style_transform_pivot_x(s_page_label, 0, 0);
    lv_obj_set_style_transform_pivot_y(s_page_label, 0, 0);
    lv_obj_set_style_transform_zoom(s_page_label, BOOKS_UI_ZOOM_NONE, 0);

    s_status_bar = lv_obj_create(s_reader_view);
    lv_obj_remove_style_all(s_status_bar);
    lv_obj_set_pos(s_status_bar, 0, 0);
    lv_obj_set_size(s_status_bar, BOOKS_UI_WIDTH, BOOKS_UI_STATUS_H);
    lv_obj_clear_flag(s_status_bar, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    s_status_time = books_label(s_status_bar, "", &cjk_font_24, 20, 1, 64, 26, C_TEXT);
    s_status_progress = books_label(s_status_bar, "", &cjk_font_24, 90, 1, 280, 26, C_TEXT);
    lv_obj_set_style_text_align(s_status_progress, LV_TEXT_ALIGN_CENTER, 0);
    s_status_battery = books_label(s_status_bar, "", &cjk_font_24, 370, 1, 70, 26, C_TEXT);
    lv_obj_set_style_text_align(s_status_battery, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_add_flag(s_status_bar, LV_OBJ_FLAG_HIDDEN);

    plate_obj=lv_img_create(s_reader_view);
    lv_obj_add_flag(plate_obj,LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(plate_obj,LV_OBJ_FLAG_CLICKABLE);
    s_touch_layer = lv_obj_create(s_reader_view);
    lv_obj_remove_style_all(s_touch_layer);
    lv_obj_set_pos(s_touch_layer, 0, 0);
    lv_obj_set_size(s_touch_layer, BOOKS_UI_WIDTH, BOOKS_UI_HEIGHT);
    lv_obj_clear_flag(s_touch_layer, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_touch_layer, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_touch_layer, books_touch_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_touch_layer, books_touch_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_touch_layer, books_touch_cb, LV_EVENT_PRESS_LOST, NULL);

    s_menu_layer = lv_obj_create(s_reader_view);
    lv_obj_remove_style_all(s_menu_layer);
    lv_obj_set_pos(s_menu_layer, 0, 0);
    lv_obj_set_size(s_menu_layer, BOOKS_UI_WIDTH, BOOKS_UI_HEIGHT);
    lv_obj_set_style_bg_color(s_menu_layer, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_menu_layer, LV_OPA_50, 0);
    lv_obj_clear_flag(s_menu_layer, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_menu_layer, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_menu_layer, books_menu_mask_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_flag(s_menu_layer, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *menu_top = lv_obj_create(s_menu_layer);
    lv_obj_remove_style_all(menu_top);
    lv_obj_set_pos(menu_top, 10, 8);
    lv_obj_set_size(menu_top, 440, 108);
    lv_obj_set_style_bg_color(menu_top, C_CARD, 0);
    lv_obj_set_style_bg_opa(menu_top, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(menu_top, C_BORDER, 0);
    lv_obj_set_style_border_width(menu_top, 1, 0);
    lv_obj_set_style_radius(menu_top, 14, 0);
    lv_obj_clear_flag(menu_top, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(menu_top, LV_OBJ_FLAG_CLICKABLE);
    s_menu_time = books_label(menu_top, "", &cjk_font_24, 14, 6, 64, 30, C_TEXT);
    s_reader_title = books_label(menu_top, "图书", &cjk_font_24, 82, 8, 218, 30, C_TEXT);
    lv_obj_set_style_text_align(s_reader_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_reader_title, LV_LABEL_LONG_DOT);
    s_menu_battery = books_label(menu_top, "", &cjk_font_24, 304, 6, 122, 30, C_TEXT);
    lv_obj_set_style_text_align(s_menu_battery, LV_TEXT_ALIGN_RIGHT, 0);
    s_menu_progress = books_label(menu_top, "", &cjk_font_24, 14, 38, 412, 30, C_TEXT);
    s_menu_pages = books_label(menu_top, "", &cjk_font_24, 14, 70, 412, 30, C_TEXT);
    lv_label_set_long_mode(s_menu_pages, LV_LABEL_LONG_DOT);

    lv_obj_t *menu_bottom = lv_obj_create(s_menu_layer);
    lv_obj_remove_style_all(menu_bottom);
    lv_obj_set_pos(menu_bottom, 10, 246);
    lv_obj_set_size(menu_bottom, 440, 206);
    lv_obj_set_style_bg_color(menu_bottom, C_CARD, 0);
    lv_obj_set_style_bg_opa(menu_bottom, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(menu_bottom, C_BORDER, 0);
    lv_obj_set_style_border_width(menu_bottom, 1, 0);
    lv_obj_set_style_radius(menu_bottom, 14, 0);
    lv_obj_clear_flag(menu_bottom, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(menu_bottom, LV_OBJ_FLAG_CLICKABLE);
    s_prev_btn = books_button(menu_bottom, "上一页", 8, 8, 100, 40, books_prev_cb, NULL);
    books_button(menu_bottom, "目录", 116, 8, 100, 40, toc_show, NULL);
    font_btn = books_button(menu_bottom, "字号+", 224, 8, 100, 40, font_change, NULL);
    s_next_btn = books_button(menu_bottom, "下一页", 332, 8, 100, 40, books_next_cb, NULL);
    books_button(menu_bottom, "书架", 8, 56, 100, 40, books_reader_shelf_cb, NULL);
    books_button(menu_bottom, "主页", 116, 56, 100, 40, books_reader_home_cb, NULL);
    books_button(menu_bottom, "外观", 224, 56, 100, 40, books_appearance_open_cb, NULL);
    books_button(menu_bottom, "关闭", 332, 56, 100, 40, books_menu_close_cb, NULL);
    books_button(menu_bottom, "书签", 8, 104, 132, 42, library_tools, NULL);
    books_button(menu_bottom, "章节搜索", 148, 104, 140, 42, library_tools, (void*)1);
    books_button(menu_bottom, "全文搜索", 296, 104, 136, 42, library_tools, (void*)2);
    auto_btn=books_button(menu_bottom,"自动翻页 · 关",8,154,424,44,auto_change,NULL);

    books_appearance_build();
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

static void books_appearance_build(void)
{
    s_appearance_layer = lv_obj_create(s_reader_view);
    lv_obj_remove_style_all(s_appearance_layer);
    lv_obj_set_pos(s_appearance_layer, 0, 0);
    lv_obj_set_size(s_appearance_layer, BOOKS_UI_WIDTH, BOOKS_UI_HEIGHT);
    lv_obj_set_style_bg_color(s_appearance_layer, C_BG, 0);
    lv_obj_set_style_bg_opa(s_appearance_layer, LV_OPA_COVER, 0);
    lv_obj_clear_flag(s_appearance_layer, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_appearance_layer, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_appearance_layer, LV_OBJ_FLAG_HIDDEN);

    books_label(s_appearance_layer, "阅读外观", &cjk_font_24, 16, 8, 280, 36, C_TEXT);
    books_button(s_appearance_layer, "返回", 364, 6, 84, 40,
                 books_appearance_back_cb, NULL);

    books_label(s_appearance_layer, "预设", &cjk_font_24, 14, 54, 64, 36, C_TEXT);
    static const char *const preset_names[BOOKS_UI_PRESET_COUNT] = {
        "默认", "护眼", "夜间", "纸张",
    };
    for (int i = 0; i < BOOKS_UI_PRESET_COUNT; i++) {
        s_preset_btn[i] = books_button(s_appearance_layer, preset_names[i],
                                       84 + i * 92, 54, 86, 38,
                                       books_preset_cb, (void *)(intptr_t)i);
    }

    books_label(s_appearance_layer, "背景", &cjk_font_24, 14, 102, 64, 36, C_TEXT);
    for (size_t i = 0; i < BOOKS_UI_BG_COUNT; i++) {
        s_bg_swatch[i] = books_swatch(s_appearance_layer, 84 + (int)i * 44, 102, 36,
                                      books_ui_bg_palette(i), books_bg_swatch_cb, (int)i);
    }

    books_label(s_appearance_layer, "文字", &cjk_font_24, 14, 146, 64, 36, C_TEXT);
    for (size_t i = 0; i < BOOKS_UI_FG_COUNT; i++) {
        s_fg_swatch[i] = books_swatch(s_appearance_layer, 84 + (int)i * 44, 146, 36,
                                      books_ui_fg_palette(i), books_fg_swatch_cb, (int)i);
    }

    books_label(s_appearance_layer, "行距", &cjk_font_24, 14, 194, 64, 36, C_TEXT);
    s_line_dec_btn = books_button(s_appearance_layer, "-", 120, 190, 44, 40,
                                  books_line_dec_cb, NULL);
    s_line_value = books_label(s_appearance_layer, "2", &cjk_font_24, 170, 194, 60, 36, C_TEXT);
    lv_obj_set_style_text_align(s_line_value, LV_TEXT_ALIGN_CENTER, 0);
    s_line_inc_btn = books_button(s_appearance_layer, "+", 236, 190, 44, 40,
                                  books_line_inc_cb, NULL);

    books_label(s_appearance_layer, "页边距", &cjk_font_24, 14, 238, 88, 36, C_TEXT);
    s_margin_dec_btn = books_button(s_appearance_layer, "-", 120, 234, 44, 40,
                                    books_margin_dec_cb, NULL);
    s_margin_value = books_label(s_appearance_layer, "20", &cjk_font_24, 170, 238, 60, 36, C_TEXT);
    lv_obj_set_style_text_align(s_margin_value, LV_TEXT_ALIGN_CENTER, 0);
    s_margin_inc_btn = books_button(s_appearance_layer, "+", 236, 234, 44, 40,
                                    books_margin_inc_cb, NULL);

    books_label(s_appearance_layer, "状态栏", &cjk_font_24, 14, 284, 88, 36, C_TEXT);
    s_status_toggle_btn = books_button(s_appearance_layer, "已关闭", 120, 280, 120, 40,
                                       books_status_toggle_cb, NULL);

    s_appearance_msg = books_label(s_appearance_layer, "", &cjk_font_24, 14, 330, 432, 36,
                                   C_MUTED);
    books_label(s_appearance_layer, "对比度不足不会应用，可先选预设", &cjk_font_24,
                14, 378, 432, 36, C_MUTED);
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
    cmd.offset = find_offset;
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
    uint32_t anchor = BOOK_PROGRESS_NO_ANCHOR;
    if (s_page_offsets && s_page_idx >= 0 && s_page_idx < s_page_count) {
        anchor = s_page_offsets[s_page_idx];
    }
    book_progress_update_anchor(s_progress, s_current_path, (unsigned)s_chapter_idx,
                                (unsigned)s_page_idx | (s_large_font ? LARGE_PAGE_FLAG : 0),
                                anchor);
    s_progress_dirty = true;
    s_progress_dirty_at = lv_tick_get();
}

static void books_error_show(const char *title, book_err_t err)
{
    if (!s_error_layer || !s_error_label) {
        return;
    }
    books_hide_reader_overlays();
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
    library_refresh();
}

static void books_clear_chapter_state(void)
{
    plate_clear();
    s_anchor = 0;
    s_anchor_valid = false;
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
    auto_mode=0;
    if(auto_btn) books_set_label(lv_obj_get_child(auto_btn,0),"自动翻页 · 关");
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
    books_ui_layout_t layout = books_ui_layout_compute(&s_style, s_large_font);
    return (lv_coord_t)layout.logical_w;
}

static void books_render_page(void)
{
    plate_clear();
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
    plate_index=book_image_index(lp);
    if(plate_index>=0) {
        books_set_page_message("正在加载插图…");
        plate_wait=true;
        return;
    }
    int limit = s_lines_per_page;
    int lines = 0;
    size_t out = 0;
    while (*lp && lines < limit) {
        if(book_image_index(lp)>=0) break;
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
    bool ready = !s_busy && !s_paginating && s_chapter_count > 0 && s_page_count > 0 &&
                 s_chapter_idx >= 0 && s_chapter_idx < s_chapter_count &&
                 s_page_idx >= 0 && s_page_idx < s_page_count;

    if (s_menu_pages) {
        char info[96];
        if (s_busy) {
            books_set_label(s_menu_pages, "正在加载…");
        } else if (s_paginating) {
            books_set_label(s_menu_pages, "正在排版…");
        } else if (ready) {
            snprintf(info, sizeof(info), "章 %d/%d · 页 %d/%d",
                     s_chapter_idx + 1, s_chapter_count,
                     s_page_idx + 1, s_page_count);
            books_set_label(s_menu_pages, info);
        } else {
            books_set_label(s_menu_pages, "");
        }
    }
    if (s_menu_progress) {
        char info[40];
        if (ready) {
            unsigned pct = books_ui_book_percent(s_chapter_idx, s_chapter_count,
                                                 s_page_idx, s_page_count);
            snprintf(info, sizeof(info), "全书约 %u%%", pct);
        } else {
            snprintf(info, sizeof(info), "全书约 --%%");
        }
        books_set_label(s_menu_progress, info);
    }
    if (s_status_progress) {
        char info[32];
        if (ready) {
            unsigned pct = books_ui_book_percent(s_chapter_idx, s_chapter_count,
                                                 s_page_idx, s_page_count);
            snprintf(info, sizeof(info), "全书 %u%%", pct);
        } else {
            snprintf(info, sizeof(info), "全书 --%%");
        }
        books_set_label(s_status_progress, info);
    }

    bool idle = ready;
    bool can_prev = idle && (s_page_idx > 0 || s_chapter_idx > 0);
    bool can_next = idle && (s_page_idx + 1 < s_page_count ||
                            s_chapter_idx + 1 < s_chapter_count);
    if (s_prev_btn) {
        if (can_prev) {
            lv_obj_clear_state(s_prev_btn, LV_STATE_DISABLED);
        } else {
            lv_obj_add_state(s_prev_btn, LV_STATE_DISABLED);
        }
    }
    if (s_next_btn) {
        if (can_next) {
            lv_obj_clear_state(s_next_btn, LV_STATE_DISABLED);
        } else {
            lv_obj_add_state(s_next_btn, LV_STATE_DISABLED);
        }
    }
    books_refresh_clock_battery();
}

static void books_finish_pagination(void)
{
    s_paginating = false;
    if (s_page_count <= 0) {
        books_error_show("章节排版失败", BOOK_ERR_FORMAT);
        return;
    }
    if (s_anchor_valid) {
        s_page_idx = books_ui_page_for_anchor(s_page_offsets, s_page_count, s_anchor);
        s_anchor = 0;
        s_anchor_valid = false;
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
    plate_clear();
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
            if(book_image_index(lp)>=0) {
                if(!lines) lp+=4+(lp[4]=='\n');
                break;
            }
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

static void books_capture_anchor_if_stable(void)
{
    if (!s_paginating && s_chapter_text && s_page_count > 0 && s_page_offsets &&
        s_page_idx >= 0 && s_page_idx < s_page_count) {
        s_anchor = s_page_offsets[s_page_idx];
        s_anchor_valid = true;
    }
}

static void books_restart_layout_pagination(void)
{
    if (s_view != BOOKS_VIEW_READER || s_busy || !s_chapter_text) {
        return;
    }
    books_begin_pagination(0);
}

static void books_style_apply_msg(const char *text, bool error)
{
    if (!s_appearance_msg) {
        return;
    }
    books_set_label(s_appearance_msg, text ? text : "");
    lv_obj_set_style_text_color(s_appearance_msg, error ? C_WARN : C_MUTED, 0);
}

static void books_appearance_refresh(void)
{
    if (!s_appearance_layer) {
        return;
    }
    if (s_line_value) {
        lv_label_set_text_fmt(s_line_value, "%u", (unsigned)s_style.line_space);
    }
    if (s_margin_value) {
        lv_label_set_text_fmt(s_margin_value, "%u", (unsigned)s_style.margin);
    }
    if (s_status_toggle_btn) {
        lv_obj_t *label = lv_obj_get_child(s_status_toggle_btn, 0);
        if (label) {
            books_set_label(label, s_style.status_bar ? "已开启" : "已关闭");
        }
    }

    int active = books_ui_style_preset_match(&s_style);
    for (int i = 0; i < BOOKS_UI_PRESET_COUNT; i++) {
        if (s_preset_btn[i]) {
            lv_obj_set_style_bg_color(s_preset_btn[i], active == i ? C_ACCENT : C_BTN, 0);
        }
    }

    int bg_index = books_ui_palette_find(s_style.bg, true);
    for (int i = 0; i < BOOKS_UI_BG_COUNT; i++) {
        if (s_bg_swatch[i]) {
            bool selected = i == bg_index;
            lv_obj_set_style_border_width(s_bg_swatch[i], selected ? 2 : 1, 0);
            lv_obj_set_style_border_color(s_bg_swatch[i], selected ? C_ACCENT : C_BORDER, 0);
        }
    }
    int fg_index = books_ui_palette_find(s_style.fg, false);
    for (int i = 0; i < BOOKS_UI_FG_COUNT; i++) {
        if (s_fg_swatch[i]) {
            bool selected = i == fg_index;
            lv_obj_set_style_border_width(s_fg_swatch[i], selected ? 2 : 1, 0);
            lv_obj_set_style_border_color(s_fg_swatch[i], selected ? C_ACCENT : C_BORDER, 0);
        }
    }

    if (s_line_dec_btn) {
        if (s_style.line_space <= BOOKS_UI_LINE_SPACE_MIN) {
            lv_obj_add_state(s_line_dec_btn, LV_STATE_DISABLED);
        } else {
            lv_obj_clear_state(s_line_dec_btn, LV_STATE_DISABLED);
        }
    }
    if (s_line_inc_btn) {
        if (s_style.line_space >= BOOKS_UI_LINE_SPACE_MAX) {
            lv_obj_add_state(s_line_inc_btn, LV_STATE_DISABLED);
        } else {
            lv_obj_clear_state(s_line_inc_btn, LV_STATE_DISABLED);
        }
    }
    if (s_margin_dec_btn) {
        if (s_style.margin <= BOOKS_UI_MARGIN_MIN) {
            lv_obj_add_state(s_margin_dec_btn, LV_STATE_DISABLED);
        } else {
            lv_obj_clear_state(s_margin_dec_btn, LV_STATE_DISABLED);
        }
    }
    if (s_margin_inc_btn) {
        if (s_style.margin >= BOOKS_UI_MARGIN_MAX) {
            lv_obj_add_state(s_margin_inc_btn, LV_STATE_DISABLED);
        } else {
            lv_obj_clear_state(s_margin_inc_btn, LV_STATE_DISABLED);
        }
    }
}

static bool books_style_set(const books_ui_style_t *next)
{
    if (!next || !books_ui_style_valid(next)) {
        return false;
    }
    bool changed = s_style.bg != next->bg || s_style.fg != next->fg ||
                   s_style.line_space != next->line_space ||
                   s_style.margin != next->margin ||
                   s_style.status_bar != next->status_bar;
    if (!changed) {
        return true;
    }
    bool layout_changed = s_style.line_space != next->line_space ||
                          s_style.margin != next->margin ||
                          s_style.status_bar != next->status_bar;
    if (layout_changed) {
        books_capture_anchor_if_stable();
    }
    s_style = *next;
    books_apply_reader_style();
    if (layout_changed) {
        books_restart_layout_pagination();
    }
    s_style_dirty = true;
    bool saved = books_style_save();
    books_update_reader_ui();
    books_appearance_refresh();
    return saved;
}

static void books_font_set(bool large)
{
    if (s_large_font == large) {
        return;
    }
    books_capture_anchor_if_stable();
    s_large_font = large;
    books_apply_reader_style();
    books_restart_layout_pagination();
    books_update_reader_ui();
}

static void books_refresh_clock_battery(void)
{
    char time_text[6];
    desk_clock_text(time_text);
    if (s_menu_time) {
        books_set_label(s_menu_time, time_text);
    }
    if (s_status_time) {
        books_set_label(s_status_time, time_text);
    }

    sensor_sample_t sample = sensors_read();
    char menu_battery[24];
    char status_battery[16];
    if (sample.battery_ok) {
        snprintf(menu_battery, sizeof(menu_battery), "电量 %u%%", (unsigned)sample.percent);
        snprintf(status_battery, sizeof(status_battery), "%u%%", (unsigned)sample.percent);
    } else {
        snprintf(menu_battery, sizeof(menu_battery), "电量 --");
        snprintf(status_battery, sizeof(status_battery), "--");
    }
    if (s_menu_battery) {
        books_set_label(s_menu_battery, menu_battery);
    }
    if (s_status_battery) {
        books_set_label(s_status_battery, status_battery);
    }
}

static void books_style_try_commit(const books_ui_style_t *next)
{
    if (!next || !books_ui_style_valid(next)) {
        books_style_apply_msg("对比度不足，未应用", true);
        return;
    }
    bool saved = books_style_set(next);
    books_style_apply_msg(saved ? "已保存" : "保存失败", !saved);
    books_appearance_refresh();
}

static void books_preset_cb(lv_event_t *e)
{
    int preset = (int)(intptr_t)lv_event_get_user_data(e);
    books_ui_style_t next = s_style;
    if (!books_ui_style_apply_preset(&next, preset)) {
        return;
    }
    books_style_try_commit(&next);
}

static void books_bg_swatch_cb(lv_event_t *e)
{
    int index = (int)(intptr_t)lv_event_get_user_data(e);
    if (index < 0 || index >= BOOKS_UI_BG_COUNT) {
        return;
    }
    books_ui_style_t next = s_style;
    next.bg = books_ui_bg_palette((size_t)index);
    books_style_try_commit(&next);
}

static void books_fg_swatch_cb(lv_event_t *e)
{
    int index = (int)(intptr_t)lv_event_get_user_data(e);
    if (index < 0 || index >= BOOKS_UI_FG_COUNT) {
        return;
    }
    books_ui_style_t next = s_style;
    next.fg = books_ui_fg_palette((size_t)index);
    books_style_try_commit(&next);
}

static void books_line_dec_cb(lv_event_t *e)
{
    (void)e;
    if (s_style.line_space <= BOOKS_UI_LINE_SPACE_MIN) {
        return;
    }
    books_ui_style_t next = s_style;
    next.line_space--;
    books_style_try_commit(&next);
}

static void books_line_inc_cb(lv_event_t *e)
{
    (void)e;
    if (s_style.line_space >= BOOKS_UI_LINE_SPACE_MAX) {
        return;
    }
    books_ui_style_t next = s_style;
    next.line_space++;
    books_style_try_commit(&next);
}

static void books_margin_dec_cb(lv_event_t *e)
{
    (void)e;
    if (s_style.margin <= BOOKS_UI_MARGIN_MIN) {
        return;
    }
    books_ui_style_t next = s_style;
    next.margin--;
    books_style_try_commit(&next);
}

static void books_margin_inc_cb(lv_event_t *e)
{
    (void)e;
    if (s_style.margin >= BOOKS_UI_MARGIN_MAX) {
        return;
    }
    books_ui_style_t next = s_style;
    next.margin++;
    books_style_try_commit(&next);
}

static void books_status_toggle_cb(lv_event_t *e)
{
    (void)e;
    books_ui_style_t next = s_style;
    next.status_bar = s_style.status_bar ? 0 : 1;
    books_style_try_commit(&next);
}

static void books_appearance_open_cb(lv_event_t *e)
{
    (void)e;
    if (!s_appearance_layer) {
        return;
    }
    books_hide_reader_overlays();
    books_style_apply_msg("", false);
    lv_obj_clear_flag(s_appearance_layer, LV_OBJ_FLAG_HIDDEN);
    books_appearance_refresh();
}

static void books_appearance_back_cb(lv_event_t *e)
{
    (void)e;
    books_style_apply_msg("", false);
    if (s_appearance_layer) {
        lv_obj_add_flag(s_appearance_layer, LV_OBJ_FLAG_HIDDEN);
    }
    books_update_reader_ui();
}

static void books_turn_prev(void)
{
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

static void books_turn_next(void)
{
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

static void auto_change(lv_event_t *e)
{
    auto_mode=e?(auto_mode+1)%(sizeof(auto_seconds)/sizeof(auto_seconds[0])):0;
    auto_since=lv_tick_get();
    lv_obj_t *label=lv_obj_get_child(auto_btn,0);
    if(auto_mode) lv_label_set_text_fmt(label,"自动翻页 · %u 秒",auto_seconds[auto_mode]);
    else books_set_label(label,"自动翻页 · 关");
}

static void books_menu_set(bool open)
{
    auto_since=lv_tick_get();
    if (!s_menu_layer) {
        return;
    }
    s_menu_open = open;
    if (open) {
        if (s_appearance_layer) {
            lv_obj_add_flag(s_appearance_layer, LV_OBJ_FLAG_HIDDEN);
        }
        if (toc) {
            lv_obj_add_flag(toc, LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_clear_flag(s_menu_layer, LV_OBJ_FLAG_HIDDEN);
        books_update_reader_ui();
    } else {
        lv_obj_add_flag(s_menu_layer, LV_OBJ_FLAG_HIDDEN);
        books_ui_touch_cancel(&s_touch);
    }
}

static void books_hide_reader_overlays(void)
{
    library_close();
    books_menu_set(false);
    if (toc) {
        lv_obj_add_flag(toc, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_appearance_layer) {
        lv_obj_add_flag(s_appearance_layer, LV_OBJ_FLAG_HIDDEN);
    }
    books_ui_touch_cancel(&s_touch);
}

static void books_menu_mask_cb(lv_event_t *e)
{
    lv_obj_t *target = lv_event_get_target(e);
    if (target == s_menu_layer) {
        books_menu_set(false);
    }
}

static void books_menu_close_cb(lv_event_t *e)
{
    (void)e;
    books_menu_set(false);
}

static bool books_touch_blocked(void)
{
    if(library_visible()) return true;
    if (s_menu_open) {
        return true;
    }
    if (s_appearance_layer && !lv_obj_has_flag(s_appearance_layer, LV_OBJ_FLAG_HIDDEN)) {
        return true;
    }
    if (toc && !lv_obj_has_flag(toc, LV_OBJ_FLAG_HIDDEN)) {
        return true;
    }
    if (s_error_layer && !lv_obj_has_flag(s_error_layer, LV_OBJ_FLAG_HIDDEN)) {
        return true;
    }
    return false;
}

static void books_touch_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (!s_shown || s_view != BOOKS_VIEW_READER) {
        books_ui_touch_cancel(&s_touch);
        return;
    }
    lv_indev_t *indev = lv_indev_get_act();
    lv_point_t p;
    memset(&p, 0, sizeof(p));
    if (indev) {
        lv_indev_get_point(indev, &p);
    }

    if (code == LV_EVENT_PRESSED) {
        if (!indev || books_touch_blocked()) {
            books_ui_touch_cancel(&s_touch);
            return;
        }
        books_ui_touch_begin(&s_touch, p.x, p.y, lv_tick_get());
        lv_event_stop_bubbling(e);
    } else if (code == LV_EVENT_RELEASED) {
        if (!indev || books_touch_blocked()) {
            books_ui_touch_cancel(&s_touch);
            return;
        }
        books_ui_action_t action = books_ui_touch_end(&s_touch, p.x, p.y,
                                                      lv_tick_get(), BOOKS_UI_WIDTH);
        lv_event_stop_bubbling(e);
        if (action == BOOKS_UI_ACTION_PREV) {
            books_turn_prev();
        } else if (action == BOOKS_UI_ACTION_NEXT) {
            books_turn_next();
        } else if (action == BOOKS_UI_ACTION_MENU) {
            books_menu_set(!s_menu_open);
        }
    } else if (code == LV_EVENT_PRESS_LOST) {
        books_ui_touch_cancel(&s_touch);
        lv_event_stop_bubbling(e);
    }
}

/* ---------------- 命令与结果 ---------------- */

static void books_handle_result(books_result_t *r)
{
    if(r->type==CMD_PLATE) {
        if(!plate_wait || plate_index!=r->chapter_index || plate_gen!=r->gen) return;
        plate_wait=false;
        auto_since=lv_tick_get();
        if(!r->text) {
            books_set_page_message("插图不可用，请翻页继续");
            return;
        }
        plate=(lv_img_dsc_t){.header.cf=LV_IMG_CF_TRUE_COLOR,.header.w=PLATE_W,
            .header.h=PLATE_H,.data_size=PLATE_W*PLATE_H*sizeof(lv_color_t),.data=(uint8_t*)r->text};
        r->text=NULL;
        books_set_page_message("");
        lv_img_set_src(plate_obj,&plate);
        lv_obj_align(plate_obj,LV_ALIGN_BOTTOM_MID,0,-8);
        lv_obj_clear_flag(plate_obj,LV_OBJ_FLAG_HIDDEN);
        return;
    }
    if (r->type >= CMD_ART) {
        library_result(r);
        return;
    }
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
    uint32_t now = lv_tick_get();
    if (s_view == BOOKS_VIEW_READER && (int32_t)(now - s_info_next_ms) >= 0) {
        library_status();
        s_info_next_ms = now + 1000;
        books_refresh_clock_battery();
    }
    bool ready=s_view==BOOKS_VIEW_READER && !s_busy && !s_paginating && s_page_count>0 &&
               !s_touch.tracking && !books_touch_blocked() && !desk_clock_asleep();
    if(ready && plate_wait && (!plate_gen || plate_gen!=atomic_load(&s_active_gen))) {
        if(books_send_cmd(CMD_PLATE,NULL,plate_index)) plate_gen=atomic_load(&s_active_gen);
    }
    bool last=s_page_idx+1>=s_page_count && s_chapter_idx+1>=s_chapter_count;
    books_auto_action_t action=books_auto_step(&auto_since,now,auto_seconds[auto_mode],
                                              ready && !plate_wait,last);
    if(action==AUTO_END) auto_change(NULL);
    else if(action!=AUTO_IDLE) {
        lv_disp_trig_activity(NULL);
        if(action==AUTO_ADVANCE) books_turn_next();
    }
    if (s_progress_dirty &&
        (uint32_t)(now - s_progress_dirty_at) >= BOOKS_PROGRESS_SAVE_DELAY_MS) {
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

static void font_change(lv_event_t *e)
{
    (void)e;
    books_font_set(!s_large_font);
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
    books_menu_set(false);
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
    lv_obj_add_flag(toc, LV_OBJ_FLAG_CLICKABLE);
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
    books_hide_reader_overlays();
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
            s_large_font = (e->page & LARGE_PAGE_FLAG) != 0;
            if (e->anchor != BOOK_PROGRESS_NO_ANCHOR) {
                s_anchor = e->anchor;
                s_anchor_valid = true;
            }
        }
    }
    s_pending_target_page = page;
    books_apply_reader_style();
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
    if (s_style_dirty) {
        (void)books_style_save();
    }
    books_hide_reader_overlays();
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
    books_turn_prev();
}

static void books_next_cb(lv_event_t *e)
{
    (void)e;
    books_turn_next();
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
    (void)mkdir("/sdcard/config", 0777);
    books_style_load();
    if (!books_ui_build()) {
        return false;
    }
    books_apply_reader_style();
    books_appearance_refresh();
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
    s_info_next_ms = 0;
    books_hide_reader_overlays();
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
    if (s_style_dirty) {
        (void)books_style_save();
    }
    books_hide_reader_overlays();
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

bool books_reading(void)
{
    return s_shown && s_view == BOOKS_VIEW_READER;
}

#include "books_library.inc"
