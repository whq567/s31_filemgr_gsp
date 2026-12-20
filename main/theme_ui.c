#include "theme_ui.h"
#include <string.h>
#include <stdlib.h>
#include "src/extra/libs/png/lodepng.h"
#include "esp_log.h"

LV_FONT_DECLARE(cjk_font_24);

static lv_color_t dark(const lv_color_filter_dsc_t *d, lv_color_t c, lv_opa_t k)
{
    (void)d;
    return lv_color_darken(c, k);
}
static lv_color_t light(const lv_color_filter_dsc_t *d, lv_color_t c, lv_opa_t k)
{
    (void)d;
    return lv_color_lighten(c, k);
}

lv_color_t theme_tone(lv_color_t c, int pct)
{
    return pct < 100 ? lv_color_darken(c, (100 - pct) * 255 / 100)
                     : lv_color_lighten(c, (pct - 100) * 255 / 100);
}

/* LVGL 颜色过滤器可继承，但图像的原始像素需要单独着色。
 * 已用全量 recolor 着色的单色图标会由过滤器处理。 */
static void tint_images(lv_obj_t *obj, bool lighter, lv_opa_t amount)
{
    if (lv_obj_check_type(obj, &lv_img_class) && !lv_obj_get_style_img_recolor_opa(obj, 0)) {
        lv_obj_set_style_img_recolor(obj, lighter ? lv_color_white() : lv_color_black(), 0);
        lv_obj_set_style_img_recolor_opa(obj, amount, 0);
    }
    for (uint32_t i = 0; i < lv_obj_get_child_cnt(obj); ++i)
        tint_images(lv_obj_get_child(obj, i), lighter, amount);
}

void theme_brightness(lv_obj_t *obj, int pct)
{
    static const lv_color_filter_dsc_t filters[] = {{.filter_cb=dark}, {.filter_cb=light}};
    if (!obj || pct == 100) return;
    bool lighter = pct > 100;
    lv_opa_t amount = (lighter ? pct - 100 : 100 - pct) * 255 / 100;
    lv_obj_set_style_color_filter_dsc(obj, &filters[lighter], 0);
    lv_obj_set_style_color_filter_opa(obj, amount, 0);
    tint_images(obj, lighter, amount);
}

typedef struct {
    lv_obj_t *button;
    const theme_button_style_t *style;
    int brightness;
    lv_img_dsc_t fill, art;
} button_images_t;

static void button_images_ready(void *data);

static void button_images_delete(lv_event_t *event)
{
    button_images_t *images = lv_event_get_user_data(event);
    lv_async_call_cancel(button_images_ready, images);
    lv_img_cache_invalidate_src(&images->fill);
    lv_img_cache_invalidate_src(&images->art);
    lv_mem_free((void *)images->fill.data);
    lv_mem_free((void *)images->art.data);
    free(images);
}

bool theme_decode_button_png(const theme_png_t *png, lv_img_dsc_t *out)
{
    if (!png->png) return false;
    unsigned w = 0, h = 0;
    LodePNGState state;
    lodepng_state_init(&state);
    unsigned err = lodepng_inspect(&w, &h, &state, png->png, png->len);
    lodepng_state_cleanup(&state);
    if (err || !w || !h || w > 460 || h > 460) return false;
    uint8_t *rgba = NULL;
    if (lodepng_decode32(&rgba, &w, &h, png->png, png->len)) {
        lv_mem_free(rgba);
        return false;
    }
    for (unsigned i = 0; i < w*h; ++i) {
        lv_color_t color = lv_color_make(rgba[4*i], rgba[4*i+1], rgba[4*i+2]);
        uint8_t alpha = rgba[4*i+3];
        memcpy(rgba + 3*i, &color, 2);
        rgba[3*i+2] = alpha;
    }
    uint8_t *compact = lv_mem_realloc(rgba, w*h*3);
    out->header.cf = LV_IMG_CF_TRUE_COLOR_ALPHA;
    out->header.w = w;
    out->header.h = h;
    out->data_size = w*h*3;
    out->data = compact ? compact : rgba;
    return true;
}

static void add_button_image(lv_obj_t *button, const lv_img_dsc_t *image)
{
    lv_obj_t *obj = lv_img_create(button);
    lv_img_set_src(obj, image);
    lv_obj_center(obj);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_move_background(obj);
}

static void button_images_ready(void *data)
{
    button_images_t *images = data;
    lv_obj_t *button = images->button;
    lv_obj_t *content = lv_obj_get_child(button, 0);
    if (theme_decode_button_png(&images->style->art, &images->art)) {
        add_button_image(button, &images->art);
        if (content && (images->style->hide_title || lv_obj_check_type(content, &lv_img_class)))
            lv_obj_add_flag(content, LV_OBJ_FLAG_HIDDEN);
    }
    if (theme_decode_button_png(&images->style->fill, &images->fill))
        lv_obj_set_style_bg_img_src(button, &images->fill, 0);
    theme_brightness(button, images->brightness);
}

void theme_button_apply(lv_obj_t *button, const theme_button_style_t *style, int brightness)
{
    if (style->gradient) {
        lv_obj_set_style_bg_color(button, lv_color_hex(style->start), 0);
        lv_obj_set_style_bg_grad_color(button, lv_color_hex(style->end), 0);
        lv_obj_set_style_bg_grad_dir(button, style->horizontal ? LV_GRAD_DIR_HOR : LV_GRAD_DIR_VER, 0);
        lv_obj_set_style_bg_grad_dir(button, LV_GRAD_DIR_NONE, LV_STATE_CHECKED);
        lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    }
    if (!style->art.png && !style->fill.png) return;
    button_images_t *images = calloc(1, sizeof(*images));
    if (!images) return;
    images->button = button;
    images->style = style;
    images->brightness = brightness;
    lv_obj_set_style_clip_corner(button, true, 0);
    lv_obj_add_event_cb(button, button_images_delete, LV_EVENT_DELETE, images);
    lv_async_call(button_images_ready, images);
}

static lv_obj_t *make_control(lv_obj_t *root, const theme_menu_element_t *item)
{
    const theme_elem_t *e = &item->style;
    lv_obj_t *obj;
    switch (item->kind) {
    case MENU_TEXT:
        obj = lv_label_create(root);
        lv_label_set_long_mode(obj, LV_LABEL_LONG_CLIP);
        lv_label_set_text(obj, item->title);
        lv_obj_set_style_text_font(obj, &cjk_font_24, 0);
        lv_obj_set_style_text_color(obj, lv_color_hex(e->text_color), 0);
        break;
    case MENU_BUTTON: {
        obj = lv_btn_create(root);
        lv_obj_t *label = lv_label_create(obj);
        lv_label_set_text(label, item->title);
        lv_obj_set_style_text_font(label, &cjk_font_24, 0);
        lv_obj_set_style_text_color(label, lv_color_hex(e->text_color), 0);
        lv_obj_center(label);
        lv_obj_set_style_bg_color(obj, lv_color_hex(item->active_color), LV_STATE_CHECKED);
        break;
    }
    case MENU_SLIDER:
        obj = lv_slider_create(root);
        lv_slider_set_range(obj, 0, 100);
        lv_obj_set_style_bg_color(obj, lv_color_hex(e->text_color), LV_PART_INDICATOR);
        lv_obj_set_style_radius(obj, e->radius, LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(obj, lv_color_white(), LV_PART_KNOB);
        lv_obj_set_style_pad_all(obj, 0, LV_PART_KNOB);
        break;
    default:
        obj = lv_obj_create(root);
        lv_obj_clear_flag(obj, LV_OBJ_FLAG_CLICKABLE);
        break;
    }
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(obj, e->w, e->h);
    lv_obj_set_pos(obj, e->x, e->y);
    if (item->kind != MENU_TEXT) {
        lv_obj_set_style_pad_all(obj, 0, 0);
        lv_obj_set_style_border_width(obj, 0, 0);
        lv_obj_set_style_shadow_width(obj, 0, 0);
        lv_obj_set_style_radius(obj, e->radius, 0);
        lv_obj_set_style_bg_color(obj, lv_color_hex(e->fill_color), 0);
        lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    }
    if (!e->opacity) lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    else if (e->opacity != 100) lv_obj_set_style_opa(obj, e->opacity * 255 / 100, 0);
    if (item->kind == MENU_BUTTON) {
        theme_button_apply(obj, &e->button, e->brightness);
        if (e->button.fill.png || e->button.art.png) {
            lv_obj_set_style_border_color(obj, lv_color_hex(item->active_color), LV_STATE_CHECKED);
            lv_obj_set_style_border_width(obj, 3, LV_STATE_CHECKED);
            lv_obj_set_style_border_post(obj, true, LV_STATE_CHECKED);
        }
    }
    theme_brightness(obj, e->brightness);
    return obj;
}

/* 使用固定的内嵌控件表进行绑定，样式排序不改变回调所用的索引。 */
lv_obj_t *theme_menu_create(theme_menu_id_t id, lv_event_cb_t close)
{
    lv_obj_t *root = lv_obj_create(lv_scr_act());
    lv_obj_remove_style_all(root);
    lv_obj_set_size(root, 460, 460);
    lv_obj_set_style_text_font(root, &cjk_font_24, 0);
    lv_obj_set_style_bg_color(root, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_50, 0);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(root, close, LV_EVENT_CLICKED, NULL);
    theme_menu_populate(root, id, close);
    return root;
}

/* Populate an empty app container without changing its lifecycle or parent. */
void theme_menu_populate(lv_obj_t *root, theme_menu_id_t id, lv_event_cb_t close)
{
    const theme_menu_t *menu = theme_menu_get(id);
    for (int i = 0; i < menu->count; i++) {
        const theme_menu_element_t *item = &menu->items[i];
        lv_obj_t *obj = make_control(root, item);
        lv_obj_set_user_data(obj, (void *)item);
        if (close && !strcmp(item->id, "close")) lv_obj_add_event_cb(obj, close, LV_EVENT_CLICKED, NULL);
        int pos = 0;
        for (int j = 0; j < i; j++)
            if (menu->items[j].style.z <= item->style.z) ++pos;
        if (pos < i) lv_obj_move_to_index(obj, pos);
    }
}

lv_obj_t *theme_menu_item(lv_obj_t *root, const char *key)
{
    for (uint32_t i = 0; i < lv_obj_get_child_cnt(root); i++) {
        lv_obj_t *obj = lv_obj_get_child(root, i);
        const theme_menu_element_t *item = lv_obj_get_user_data(obj);
        if (item && !strcmp(item->id, key)) return obj;
    }
    ESP_LOGW("theme", "Missing menu item %s", key);
    return NULL;
}

lv_obj_t *theme_menu_bind(lv_obj_t *root, const char *key, lv_event_cb_t click, int index)
{
    lv_obj_t *obj = theme_menu_item(root, key);
    if (obj) lv_obj_add_event_cb(obj, click, LV_EVENT_CLICKED, (void *)(intptr_t)index);
    return obj;
}

lv_obj_t *theme_button_label(lv_obj_t *button)
{
    for (uint32_t i = 0; i < lv_obj_get_child_cnt(button); i++) {
        lv_obj_t *child = lv_obj_get_child(button, i);
        if (lv_obj_check_type(child, &lv_label_class)) return child;
    }
    return NULL;
}

void theme_menu_select(lv_obj_t *button, bool selected)
{
    if (!button) return;
    if (selected) lv_obj_add_state(button, LV_STATE_CHECKED);
    else lv_obj_clear_state(button, LV_STATE_CHECKED);
}
