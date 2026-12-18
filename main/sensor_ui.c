#include "sensor_ui.h"
#include "sensor_math.h"
#include "sensors.h"
#include "appcfg.h"
#include "theme_ui.h"
#include <stdio.h>
#include <string.h>

extern void app_set_brightness(int percent);
extern int app_get_brightness(void);
LV_FONT_DECLARE(cjk_font_24);

static lv_obj_t *percent, *fill, *battery_text, *light_text, *motion_text;
static lv_obj_t *toggle, *quick_slider, *quick_value;
static light_filter_t filter;
static bool automatic;

static lv_obj_t *box(lv_obj_t *parent, int x, int y, int w, int h, uint32_t color)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(obj, 3, 0);
    return obj;
}

static lv_obj_t *label(lv_obj_t *parent, int x, int y)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_obj_set_style_text_font(obj, &cjk_font_24, 0);
    lv_obj_set_style_text_color(obj, lv_color_hex(0xe5efff), 0);
    lv_label_set_text(obj, "");
    lv_obj_set_pos(obj, x, y);
    return obj;
}

static void update(lv_obj_t *obj, const char *s)
{
    if (strcmp(lv_label_get_text(obj), s)) lv_label_set_text(obj, s);
}

void battery_icon_create(lv_obj_t *bar)
{
    percent = label(bar, 0, 0);
    lv_obj_align(percent, LV_ALIGN_RIGHT_MID, -52, 0);
    lv_obj_t *body = box(bar, 410, 10, 36, 20, 0x141a22);
    lv_obj_set_style_border_width(body, 2, 0);
    lv_obj_set_style_border_color(body, lv_color_hex(0xb2bfd3), 0);
    box(bar, 447, 16, 4, 8, 0xb2bfd3);
    fill = box(body, 2, 2, 28, 12, 0x62dfa8);
    battery_icon_update();
}

void battery_icon_update(void)
{
    if (!percent) return;
    sensor_sample_t s = sensors_read();
    if (!s.battery_ok) {
        update(percent, "--%");
        lv_obj_add_flag(fill, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    char value[12];
    snprintf(value, sizeof(value), "%u%%", s.percent);
    update(percent, value);
    if (!s.percent) lv_obj_add_flag(fill, LV_OBJ_FLAG_HIDDEN);
    else {
        lv_obj_set_width(fill, (s.percent * 28 + 99) / 100);
        lv_obj_set_style_bg_color(fill, lv_color_hex(s.percent <= 15 ? 0xff6868 :
            s.percent <= 30 ? 0xffbf69 : 0x62dfa8), 0);
        lv_obj_clear_flag(fill, LV_OBJ_FLAG_HIDDEN);
    }
}

static void refresh_settings(sensor_sample_t s)
{
    if (!toggle) return;
    char value[80];
    if (s.battery_ok) snprintf(value, sizeof(value), "电量  %u%%    %u mV", s.percent, s.millivolts);
    else strcpy(value, "电量  --");
    update(battery_text, value);
    if (s.light_ok) snprintf(value, sizeof(value), "光照  %u lx", s.lux);
    else strcpy(value, "光照  --");
    update(light_text, value);
    if (s.mag_ok) snprintf(value, sizeof(value), "摇动  %u 次", (unsigned)s.shake_count);
    else strcpy(value, "摇动  --");
    update(motion_text, value);
    snprintf(value, sizeof(value), "自动亮度  %s", automatic ? (s.light_ok ? "开" : "等待") : "关");
    update(lv_obj_get_child(toggle, 0), value);
}

static void tick(lv_timer_t *timer)
{
    (void)timer;
    if (!automatic && !toggle) return;
    sensor_sample_t s = sensors_read();
    if (automatic) {
        int old = app_get_brightness();
        int next = old;
        if (s.light_ok) next = light_step(&filter, s.lux, old);
        else filter.ready = false; // Hold panel brightness on light sensor failure.
        if (old != next) {
            app_set_brightness(next);
            if (quick_slider) lv_slider_set_value(quick_slider, next, LV_ANIM_OFF);
            if (quick_value) lv_label_set_text_fmt(quick_value, "%d%%", next);
        }
    }
    refresh_settings(s);
}

void sensor_ui_start(void)
{
    automatic = appcfg_get_int("auto_light", 0) == 1;
    lv_timer_create(tick, 500, NULL);
}

void sensor_quick_bind(lv_obj_t *root)
{
    quick_slider = root ? theme_menu_item(root, "light") : NULL;
    quick_value = root ? theme_menu_item(root, "lightValue") : NULL;
}

static void set_mode(bool enabled)
{
    automatic = enabled;
    filter.ready = false;
    appcfg_set_int("auto_light", enabled);
    if (toggle) {
        lv_obj_set_style_bg_color(toggle, lv_color_hex(enabled ? 0x146652 : 0x314563), 0);
        refresh_settings(sensors_read());
    }
}

void sensor_manual_light(void)
{
    if (automatic) set_mode(false);
}

static void switch_mode(lv_event_t *event)
{
    (void)event;
    set_mode(!automatic);
    if (!automatic) app_set_brightness(appcfg_get_int("brightness", 80));
}

static void deleted(lv_event_t *event)
{
    (void)event;
    toggle = battery_text = light_text = motion_text = NULL;
}

void sensor_settings_attach(lv_obj_t *root)
{
    // Preserve themed controls and horizontal layout. Reserve the bottom for
    // live readings; map the old vertical extent into the remaining space.
    const theme_menu_t *menu = theme_menu_get(MENU_SETTINGS);
    int end = 300;
    for (int i = 0; i < menu->count; ++i) {
        const theme_menu_element_t *e = &menu->items[i];
        int bottom = e->style.y + e->style.h;
        if (e->kind != MENU_PANEL && bottom > end) end = bottom;
    }
    for (int i = 0; i < menu->count; ++i) {
        const theme_menu_element_t *e = &menu->items[i];
        if (e->kind == MENU_PANEL) continue;
        lv_obj_t *obj = theme_menu_item(root, e->id);
        if (!obj) continue;
        int top = e->style.y, bottom = top + e->style.h;
        if (top > 54) top = 54 + (top-54)*246/(end-54);
        if (bottom > 54) bottom = 54 + (bottom-54)*246/(end-54);
        lv_obj_set_y(obj, top);
        lv_obj_set_height(obj, bottom-top);
    }
    lv_obj_t *card = box(root, 18, 312, 424, 134, 0x0e1726);
    lv_obj_set_style_radius(card, 14, 0);
    battery_text = label(card, 14, 10);
    motion_text = label(card, 14, 51);
    light_text = label(card, 14, 92);
    toggle = lv_btn_create(card);
    lv_obj_set_size(toggle, 202, 64);
    lv_obj_set_pos(toggle, 208, 54);
    lv_obj_set_style_bg_color(toggle, lv_color_hex(automatic ? 0x146652 : 0x314563), 0);
    lv_obj_center(label(toggle, 0, 0));
    lv_obj_add_event_cb(toggle, switch_mode, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(card, deleted, LV_EVENT_DELETE, NULL);
    refresh_settings(sensors_read());
}
