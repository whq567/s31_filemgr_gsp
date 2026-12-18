#pragma once
#include "lvgl.h"

// Ten physical rows cover a 400px viewport plus overscan. Rebind only
// entering rows, preserving the scroll offset and pressed object identity.
#define MEDIA_ROWS 10
#define MEDIA_PITCH 62
typedef void (*media_bind_fn)(lv_obj_t *, int);
typedef struct {
    lv_obj_t *list;
    lv_obj_t *rows[MEDIA_ROWS];
    int count, start;
    media_bind_fn bind;
} media_rows_t;

static void media_rows_refresh(media_rows_t *v, int count, bool force)
{
    int start = lv_obj_get_scroll_y(v->list) / MEDIA_PITCH - 1;
    if (start > count - MEDIA_ROWS) start = count - MEDIA_ROWS;
    if (start < 0) start = 0;
    if (!force && start == v->start && count == v->count) return;
    v->count = count;
    v->start = start;
    for (int i=start; i<start+MEDIA_ROWS; ++i) {
        lv_obj_t *row = v->rows[i % MEDIA_ROWS];
        if (i >= count) {
            lv_obj_add_flag(row, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        if (!force && !lv_obj_has_flag(row, LV_OBJ_FLAG_HIDDEN) &&
            (intptr_t)lv_obj_get_user_data(row) == i) continue;
        lv_obj_set_user_data(row, (void *)(intptr_t)i);
        lv_obj_set_pos(row, 2, i * MEDIA_PITCH);
        v->bind(lv_obj_get_child(row, 0), i);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_HIDDEN);
    }
}

static void media_rows_event(lv_event_t *e)
{
    media_rows_t *v = lv_event_get_user_data(e);
    if (lv_event_get_code(e) == LV_EVENT_GET_SELF_SIZE) {
        lv_point_t *size = lv_event_get_param(e);
        if (size->y != LV_COORD_MIN) size->y = v->count * MEDIA_PITCH;
    } else media_rows_refresh(v, v->count, false);
}

static void media_rows_init(media_rows_t *v, lv_obj_t *list, media_bind_fn bind,
                            lv_event_cb_t click, lv_event_cb_t hold,
                            lv_color_t bg, lv_color_t pressed, lv_color_t text,
                            const lv_font_t *font)
{
    v->list = list;
    v->bind = bind;
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_clear_flag(list, LV_OBJ_FLAG_SCROLL_ELASTIC | LV_OBJ_FLAG_SCROLL_CHAIN);
    for (int i=0; i<MEDIA_ROWS; ++i) {
        lv_obj_t *row = v->rows[i] = lv_btn_create(list);
        lv_obj_remove_style_all(row);
        lv_obj_add_flag(row, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_size(row, 440, 56);
        lv_obj_set_style_bg_color(row, bg, 0);
        lv_obj_set_style_bg_color(row, pressed, LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(row, 12, 0);
        lv_obj_add_event_cb(row, click, LV_EVENT_SHORT_CLICKED, NULL);
        if (hold) lv_obj_add_event_cb(row, hold, LV_EVENT_LONG_PRESSED, NULL);
        lv_obj_t *label = lv_label_create(row);
        lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
        lv_obj_set_size(label, 404, font->line_height);
        lv_obj_set_style_text_font(label, font, 0);
        lv_obj_set_style_text_color(label, text, 0);
        lv_obj_align(label, LV_ALIGN_LEFT_MID, 16, 0);
    }
    lv_obj_add_event_cb(list, media_rows_event, LV_EVENT_GET_SELF_SIZE, v);
    lv_obj_add_event_cb(list, media_rows_event, LV_EVENT_SCROLL, v);
}
