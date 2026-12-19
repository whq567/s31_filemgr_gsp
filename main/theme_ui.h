#pragma once

#include "theme.h"
#include "lvgl.h"

bool theme_decode_button_png(const theme_png_t *png, lv_img_dsc_t *out);
void theme_button_apply(lv_obj_t *button, const theme_button_style_t *style, int brightness);
void theme_brightness(lv_obj_t *obj, int percent);
lv_color_t theme_tone(lv_color_t color, int percent);
lv_obj_t *theme_menu_create(theme_menu_id_t id, lv_event_cb_t close);
lv_obj_t *theme_menu_item(lv_obj_t *root, const char *key);
lv_obj_t *theme_menu_bind(lv_obj_t *root, const char *key, lv_event_cb_t click, int index);
lv_obj_t *theme_button_label(lv_obj_t *button);
void theme_menu_select(lv_obj_t *button, bool selected);

void theme_menu_populate(lv_obj_t *root, theme_menu_id_t id, lv_event_cb_t close);
