/*
 * 桌面（主界面 / 启动器）
 *
 * 顶部状态栏固定；应用区为可左右滑动的页面（theme pages.home）：
 *   页面和磁贴位置/尺寸/颜色/标题/动作/所在页均由 theme.json 定义。
 *   旧主题没有 pages.home 时，theme_init 提供 2×2 单页默认布局。
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"

#include "lvgl.h"
#include "home.h"
#include "media_panel.h"
#include "perf_monitor.h"
#include "sys_diag.h"
#include "app_router.h"
#include "sensor_ui.h"
#include "desk_clock.h"
#include "filemgr.h"
#include "settings.h"
#include "music_ui.h"
#include "video_ui.h"
#include "theme_ui.h"
#include "src/extra/libs/png/lodepng.h"

static const char *TAG = "home";

LV_FONT_DECLARE(cjk_font_24);

#define C_BG      lv_color_hex(0x0d1117)
#define C_BAR     lv_color_hex(0x141a22)
#define C_ACCENT  lv_color_hex(0x2f81f7)
#define C_TEXT    lv_color_hex(0xe6edf3)
#define C_MUTED   lv_color_hex(0x8b949e)

static lv_obj_t *s_home = NULL;
static lv_obj_t *s_stat = NULL;
static lv_obj_t *s_tv = NULL;
static lv_obj_t *s_page_objs[THEME_HOME_MAX_PAGES+2];
static lv_obj_t *s_dots[THEME_HOME_MAX_PAGES+2];
static int s_page_count = 0;
static int s_dot_count = 0;

typedef struct {
    lv_obj_t *obj;
    int z;
} home_tile_item_t;

static void set_cjk(lv_obj_t *o)
{
    if (!o) {
        return;
    }
    lv_obj_set_style_text_font(o, &cjk_font_24, 0);
    uint32_t n = lv_obj_get_child_cnt(o);
    for (uint32_t i = 0; i < n; i++) {
        set_cjk(lv_obj_get_child(o, i));
    }
}

static void stat_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (!s_stat || desk_clock_asleep() || (s_home && lv_obj_has_flag(s_home, LV_OBJ_FLAG_HIDDEN))) {
        return;
    }
    char local[6];
    desk_clock_text(local);
    char buf[80];
    snprintf(buf, sizeof(buf), LV_SYMBOL_WIFI "%s  " LV_SYMBOL_BLUETOOTH "%s   %s",
             settings_wifi_ready() ? "+" : "-",
             settings_bt_ready() ? "+" : "-",
             local);
    if (strcmp(lv_label_get_text(s_stat), buf)) lv_label_set_text(s_stat, buf);
    battery_icon_update();
}

static void about_close_cb(lv_event_t *e)
{
    lv_obj_t *m = (lv_obj_t *)lv_event_get_user_data(e);
    if (m) {
        lv_obj_del(m);
    }
}

void home_show_about(void)
{
    lv_obj_t *m = lv_obj_create(lv_scr_act());
    lv_obj_set_size(m, 460, 460);
    lv_obj_set_pos(m, 0, 0);
    lv_obj_set_style_bg_color(m, lv_color_hex(0x0d1117), 0);
    lv_obj_set_style_border_width(m, 0, 0);
    lv_obj_set_style_radius(m, 0, 0);
    lv_obj_set_style_pad_all(m, 8, 0);
    lv_obj_clear_flag(m, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *title = lv_label_create(m);
    lv_label_set_text(title, "关于");
    lv_obj_set_style_text_color(title, C_ACCENT, 0);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 4, 0);

    int64_t up = esp_timer_get_time() / 1000000;
    char buf[512];
    snprintf(buf, sizeof(buf),
             "S31 文件管理器 / 桌面\n"
             "芯片: ESP32-S31\n"
             "ESP-IDF: v6.1.1\n"
             "内部 RAM 剩余: %u KB\n"
             "PSRAM 剩余: %.1f MB\n"
             "开机时间: %02d:%02d:%02d\n"
             "复位原因: %s\n"
             "启动模式: %s\n"
             "诊断日志: %s",
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (double)heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / (1024.0 * 1024.0),
             (int)(up / 3600), (int)((up / 60) % 60), (int)(up % 60),
             diag_reset(), diag_safe() ? "安全模式" : "正常", diag_status());

    lv_obj_t *l = lv_label_create(m);
    lv_label_set_text(l, buf);
    lv_obj_set_style_text_color(l, C_TEXT, 0);
    lv_obj_set_width(l, 420);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_height(l, 333);
    lv_obj_align(l, LV_ALIGN_TOP_LEFT, 4, 40);

    lv_obj_t *close = lv_btn_create(m);
    lv_obj_set_size(close, 120, 50);
    lv_obj_set_style_bg_color(close, lv_color_hex(0x21262d), 0);
    lv_obj_align(close, LV_ALIGN_BOTTOM_RIGHT, -34, 0);
    lv_obj_t *perf = lv_btn_create(m);
    lv_obj_set_size(perf, 190, 50);
    lv_obj_align(perf, LV_ALIGN_BOTTOM_LEFT, 34, 0);
    lv_obj_set_style_bg_color(perf, lv_color_hex(0x17685B), 0);
    lv_obj_add_event_cb(perf, perf_show, LV_EVENT_CLICKED, NULL);
    lv_obj_t *pl = lv_label_create(perf);
    lv_label_set_text(pl, "性能监视器");
    lv_obj_center(pl);
    lv_obj_t *cl = lv_label_create(close);
    lv_label_set_text(cl, "关闭");
    lv_obj_center(cl);
    lv_obj_add_event_cb(close, about_close_cb, LV_EVENT_CLICKED, m);

    set_cjk(m);
}

static void tile_action_cb(lv_event_t *e)
{
    theme_home_action_t action = (theme_home_action_t)(intptr_t)lv_event_get_user_data(e);
    switch (action) {
    case THEME_HOME_ACTION_FILEMGR:
        app_open(APP_FILES);
        break;
    case THEME_HOME_ACTION_MUSIC:
        app_open(APP_MUSIC);
        break;
    case THEME_HOME_ACTION_BOOKS:
        app_open(APP_BOOKS);
        break;
    case THEME_HOME_ACTION_GALLERY:
        app_open(APP_GALLERY);
        break;
    case THEME_HOME_ACTION_TRANSFER:
        app_open(APP_TRANSFER);
        break;
    case THEME_HOME_ACTION_PET:
        app_open(APP_PET);
        break;
    case THEME_HOME_ACTION_CLOCK:
        lv_obj_set_tile_id(s_tv, s_page_count - 1, 0, LV_ANIM_OFF);
        break;
    case THEME_HOME_ACTION_VIDEO:
        app_open(APP_VIDEO);
        break;
    case THEME_HOME_ACTION_SETTINGS:
        app_open(APP_SETTINGS);
        break;
    case THEME_HOME_ACTION_WIFI:
        app_open(APP_WIFI);
        break;
    case THEME_HOME_ACTION_BLUETOOTH:
        app_open(APP_BT);
        break;
    case THEME_HOME_ACTION_RESCAN:
        if (!app_open(APP_FILES)) break;
        filemgr_rescan();
        music_ui_rescan();
        video_ui_rescan();
        break;
    case THEME_HOME_ACTION_ABOUT:
        app_open(APP_ABOUT);
        break;
    default:
        break;
    }
}

/* 图案由编辑器预裁切成磁贴大小的透明 PNG，启动时只解码一次。
 * 先检查 IHDR 和总像素预算，再分配解码缓冲。失败时仍显示标题。 */
static bool add_tile_art(lv_obj_t *btn, const theme_home_tile_t *t)
{
    static unsigned pixels;
    if (!t->art_png || t->art_len < 33 || t->opacity <= 0) return false;
    unsigned w = 0, h = 0;
    LodePNGState state;
    lodepng_state_init(&state);
    unsigned err = lodepng_inspect(&w, &h, &state, t->art_png, t->art_len);
    lodepng_state_cleanup(&state);
    if (err || w != (unsigned)t->w || h != (unsigned)t->h || pixels + w*h > 800000) {
        ESP_LOGW(TAG, "Invalid tile image dimensions or budget: %s", t->title);
        return false;
    }
    uint8_t *rgba = NULL;
    err = lodepng_decode32(&rgba, &w, &h, t->art_png, t->art_len);
    if (err || !rgba) {
        if (rgba) lv_mem_free(rgba);
        ESP_LOGW(TAG, "Tile PNG error %u", err);
        return false;
    }
    lv_img_dsc_t *dsc = calloc(1, sizeof(*dsc));
    if (!dsc) {
        lv_mem_free(rgba);
        return false;
    }
    /* Old four-tile themes store full-height PNGs, sometimes with baked-in
     * captions. Sample whole rows into the shorter button instead of clipping. */
    unsigned source_h = h;
    lv_coord_t target = lv_obj_get_style_height(btn, LV_PART_MAIN);
    if (target > 0 && (unsigned)target < h) h = target;
    for (unsigned i = 0; i < w*h; ++i) {
        unsigned src = ((i / w) * source_h / h) * w + i % w;
        lv_color_t color = lv_color_make(rgba[4*src], rgba[4*src+1], rgba[4*src+2]);
        uint8_t alpha = rgba[4*src+3];
        memcpy(rgba+3*i, &color, 2);
        rgba[3*i+2] = alpha;
    }
    pixels += w*h;
    dsc->header.cf = LV_IMG_CF_TRUE_COLOR_ALPHA;
    dsc->header.w = w;
    dsc->header.h = h;
    uint8_t *compact = lv_mem_realloc(rgba, w*h*3);
    dsc->data = compact ? compact : rgba;
    dsc->data_size = w*h*3;
    lv_obj_set_style_clip_corner(btn, true, 0);
    lv_obj_t *art = lv_img_create(btn);
    lv_img_set_src(art, dsc);
    lv_obj_center(art);
    lv_obj_move_background(art);
    lv_obj_clear_flag(art, LV_OBJ_FLAG_CLICKABLE);
    return true;
}

/* 主启动任务只有 3584 B 栈，将 PNG 解码安排到 10 KB 的 LVGL 任务。
 * 桌面对象整个运行期常驻。解码后即可释放主题里的压缩副本。 */
static void tile_art_ready(void *data)
{
    lv_obj_t *btn = data;
    const theme_home_tile_t *t = lv_obj_get_user_data(btn);
    lv_obj_t *label = lv_obj_get_child(btn, 0);
    if (add_tile_art(btn, t)) {
        if (t->hide_title) lv_obj_add_flag(label, LV_OBJ_FLAG_HIDDEN);
        theme_brightness(btn, t->brightness);
    }
    theme_release_home_art(t);
}

static lv_obj_t *create_home_tile(lv_obj_t *parent, const theme_home_tile_t *t)
{
    lv_obj_t *btn = lv_btn_create(parent);
    lv_obj_set_pos(btn, t->x, t->y);
    lv_obj_set_size(btn, t->w, t->h);
    lv_obj_set_style_bg_color(btn, lv_color_hex(t->fill_color), 0);
    theme_button_apply(btn, &t->button, t->brightness);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(btn, t->radius, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_pad_all(btn, 0, 0);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    if (t->opacity < 100) {
        lv_obj_set_style_opa(btn, (lv_opa_t)(t->opacity * 255 / 100), 0);
    }

    lv_obj_t *l = lv_label_create(btn);
    lv_label_set_text(l, t->title[0] ? t->title : "应用");
    lv_obj_set_style_text_color(l, lv_color_hex(t->text_color), 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    int label_w = t->w > 16 ? t->w - 16 : t->w;
    lv_obj_set_width(l, label_w);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(l);

    if (t->art_png) {
        lv_obj_set_user_data(btn, (void *)t);
        if (t->opacity <= 0 || lv_async_call(tile_art_ready, btn) != LV_RES_OK)
            theme_release_home_art(t);
    }
    theme_brightness(btn, t->brightness);
    lv_obj_add_event_cb(btn, tile_action_cb, LV_EVENT_CLICKED, (void *)(intptr_t)t->action);

    if (t->opacity <= 0) {
        lv_obj_add_flag(btn, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    }
    return btn;
}

static bool needs_reading_tile(const theme_home_t *home)
{
    for (int i = 0; i < home->tile_count; ++i)
        if (home->tiles[i].action == THEME_HOME_ACTION_BOOKS && home->tiles[i].opacity > 0)
            return false;
    return true;
}

static bool legacy_grid(const theme_home_t *home)
{
    if (home->tile_count != 4 || !needs_reading_tile(home)) return false;
    unsigned cells = 0;
    for (int i = 0; i < 4; ++i) {
        const theme_home_tile_t *t = &home->tiles[i];
        if (t->page || t->w < 180 || t->w > 220 || t->h < 136 ||
            t->y < 40 || (t->y > 80 && t->y < 210) || t->y > 260) return false;
        cells |= 1u << ((t->x >= 220) + 2 * (t->y >= 210));
    }
    return cells == 15;
}

static const theme_home_tile_t reading_tile = {
    .x = 12, .y = 356, .w = 436, .h = 76, .radius = 22, .opacity = 100,
    .brightness = 100, .fill_color = 0x22534d, .text_color = 0xffffff,
    .title = "阅读", .action = THEME_HOME_ACTION_BOOKS,
};

static void build_home_pages(const theme_home_t *home)
{
    for (int p = 0; p < s_page_count; p++) {
        lv_obj_t *page = lv_tileview_add_tile(s_tv, (uint8_t)p, 0, LV_DIR_HOR);
        s_page_objs[p] = page;
        lv_obj_clear_flag(page, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_bg_opa(page, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(page, 0, 0);
        lv_obj_set_style_radius(page, 0, 0);
        lv_obj_set_style_pad_all(page, 0, 0);

        bool compact = p == 0 && legacy_grid(home);
        if (compact) create_home_tile(page, &reading_tile);
        home_tile_item_t items[THEME_HOME_MAX_TILES];
        int n = 0;
        for (int i = 0; i < home->tile_count; i++) {
            const theme_home_tile_t *t = &home->tiles[i];
            if (t->page != p) {
                continue;
            }
            if (n >= THEME_HOME_MAX_TILES) {
                break;
            }
            items[n].obj = create_home_tile(page, t);
            if (compact) {
                lv_obj_set_y(items[n].obj, t->y < 210 ? 52 : 204);
                lv_obj_set_height(items[n].obj, 136);
            }
            items[n].z = t->z;
            n++;
        }
        /* 页面内按 Z 升序 move_foreground，最终高 Z 在最上层。 */
        for (int i = 1; i < n; i++) {
            home_tile_item_t key = items[i];
            int j = i - 1;
            while (j >= 0 && items[j].z > key.z) {
                items[j + 1] = items[j];
                j--;
            }
            items[j + 1] = key;
        }
        for (int i = 0; i < n; i++) {
            lv_obj_move_foreground(items[i].obj);
        }
    }
}

static void update_dots(int active)
{
    for (int i = 0; i < s_dot_count; i++) {
        lv_obj_set_style_bg_color(s_dots[i],
                                  i == active ? lv_color_hex(0xe6edf3) : lv_color_hex(0x4b5563), 0);
    }
}

static void tileview_changed_cb(lv_event_t *e)
{
    lv_obj_t *tv = lv_event_get_target(e);
    lv_obj_t *act = lv_tileview_get_tile_act(tv);
    for (int i = 0; i < s_page_count; i++) {
        if (s_page_objs[i] == act) {
            update_dots(i);
            break;
        }
    }
}

static void build_page_dots(void)
{
    if (s_page_count <= 1) {
        return;
    }
    int size = 8;
    int gap = 8;
    int total = s_page_count * size + (s_page_count - 1) * gap;
    int x0 = (460 - total) / 2;

    lv_obj_t *bar = lv_obj_create(s_home);
    lv_obj_set_size(bar, 460, 20);
    lv_obj_align(bar, LV_ALIGN_BOTTOM_MID, 0, -2);
    lv_obj_set_style_bg_opa(bar, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_pad_all(bar, 0, 0);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);

    for (int i = 0; i < s_page_count; i++) {
        lv_obj_t *d = lv_obj_create(bar);
        lv_obj_set_size(d, size, size);
        lv_obj_set_pos(d, x0 + i * (size + gap), 6);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(d, 0, 0);
        lv_obj_set_style_shadow_width(d, 0, 0);
        lv_obj_set_style_bg_color(d, lv_color_hex(0x4b5563), 0);
        lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
        lv_obj_clear_flag(d, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_clear_flag(d, LV_OBJ_FLAG_SCROLLABLE);
        s_dots[s_dot_count++] = d;
    }
    update_dots(0);
}

static lv_obj_t *wall;
static lv_img_dsc_t background;
void home_wallpaper(void *pixels)
{
    if(wall) {
        lv_img_cache_invalidate_src(&background);
        lv_obj_del(wall);
        wall=NULL;
        free((void*)background.data);
        background.data=NULL;
    }
    if(!pixels) return;
    background=(lv_img_dsc_t){.header.cf=LV_IMG_CF_TRUE_COLOR,.header.w=460,.header.h=460,
        .data_size=460*460*2,.data=pixels};
    wall=lv_img_create(s_home);
    lv_img_set_src(wall,&background);
    lv_obj_clear_flag(wall,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_move_background(wall);
}

static void media_open(lv_event_t *e)
{
    app_open((app_id_t)(intptr_t)lv_event_get_user_data(e));
}

static void open_pet_cb(lv_event_t *event)
{
    (void)event;
    if (!app_open(APP_PET)) ESP_LOGW(TAG, "桌宠启动失败");
}

void home_init(void)
{
    theme_init();
    const theme_home_t *home = theme_home_get();
    s_page_count = home ? home->page_count : 1;
    if (s_page_count < 1) {
        s_page_count = 1;
    }
    if (s_page_count > THEME_HOME_MAX_PAGES) {
        s_page_count = THEME_HOME_MAX_PAGES;
    }
    s_dot_count = 0;

    s_home = lv_obj_create(lv_scr_act());
    lv_obj_set_size(s_home, 460, 460);
    lv_obj_set_pos(s_home, 0, 0);
    lv_obj_set_style_bg_color(s_home, C_BG, 0);
    lv_obj_set_style_border_width(s_home, 0, 0);
    lv_obj_set_style_radius(s_home, 0, 0);
    lv_obj_set_style_pad_all(s_home, 0, 0);
    lv_obj_clear_flag(s_home, LV_OBJ_FLAG_SCROLLABLE);

    /* 顶部状态栏（固定；页面上方叠加） */
    lv_obj_t *bar = lv_obj_create(s_home);
    lv_obj_set_size(bar, 460, 40);
    lv_obj_set_pos(bar, 0, 0);
    lv_obj_set_style_bg_color(bar, C_BAR, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_radius(bar, 0, 0);
    lv_obj_set_style_pad_all(bar, 0, 0);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *pet = lv_btn_create(bar);
    lv_obj_set_size(pet, 66, 34);
    lv_obj_align(pet, LV_ALIGN_LEFT_MID, 50, 0);
    lv_obj_set_style_bg_color(pet, lv_color_hex(0x463454), 0);
    lv_obj_t *pet_label = lv_label_create(pet);
    lv_label_set_text(pet_label, "桌宠");
    lv_obj_center(pet_label);
    lv_obj_add_event_cb(pet, open_pet_cb, LV_EVENT_CLICKED, NULL);

    s_stat = lv_label_create(bar);
    lv_obj_set_style_text_font(s_stat, &lv_font_montserrat_16, 0);
    lv_label_set_text(s_stat, "");
    lv_obj_set_style_text_color(s_stat, C_MUTED, 0);
    lv_obj_align(s_stat, LV_ALIGN_LEFT_MID, 198, 0);
    battery_icon_create(bar);

    /* 全屏 Tileview：应用页面左右滑动切换；磁贴坐标为屏幕坐标。 */
    s_tv = lv_tileview_create(s_home);
    lv_obj_set_size(s_tv, 460, 460);
    lv_obj_set_pos(s_tv, 0, 0);
    lv_obj_set_style_bg_opa(s_tv, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_tv, 0, 0);
    lv_obj_set_style_pad_all(s_tv, 0, 0);
    lv_obj_set_scrollbar_mode(s_tv, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_event_cb(s_tv, tileview_changed_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_move_background(s_tv);   /* 置于状态栏之下 */

    build_home_pages(home);
    lv_obj_t *extras=lv_tileview_add_tile(s_tv,s_page_count,0,LV_DIR_HOR);
    s_page_objs[s_page_count++]=extras;
    lv_obj_clear_flag(extras,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(extras,LV_OPA_TRANSP,0);
    lv_obj_set_style_pad_all(extras,0,0);
    lv_obj_set_style_border_width(extras,0,0);
    theme_menu_populate(extras, MENU_APPS, NULL);
    theme_menu_bind(extras, "gallery", media_open, APP_GALLERY);
    theme_menu_bind(extras, "transfer", media_open, APP_TRANSFER);
    if (needs_reading_tile(home) && !legacy_grid(home)) create_home_tile(extras, &reading_tile);
    FILE *wp=fopen("/sdcard/config/gallery.rgb","rb");
    if(wp) {
        size_t size=460*460*2;
        void *data=heap_caps_malloc(size,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if(data && fread(data,1,size,wp)==size && fgetc(wp)==EOF) home_wallpaper(data);
        else free(data);
        fclose(wp);
    }
    lv_obj_t *clock_page = lv_tileview_add_tile(s_tv, (uint8_t)s_page_count, 0, LV_DIR_LEFT);
    s_page_objs[s_page_count++] = clock_page;
    desk_clock_init(s_home, bar, s_tv, clock_page);
    lv_obj_set_tile_id(s_tv, 0, 0, LV_ANIM_OFF);
    build_page_dots();

    set_cjk(s_home);

    lv_timer_create(stat_timer_cb, 2000, NULL);
    stat_timer_cb(NULL);

    /* 初始显示桌面，文件管理器隐藏 */
    filemgr_hide();
    ESP_LOGI(TAG, "桌面已创建: %d 页, %d 磁贴", s_page_count, home ? home->tile_count : 0);
}

void home_show(void)
{
    if (s_home) {
        lv_obj_clear_flag(s_home, LV_OBJ_FLAG_HIDDEN);
        lv_disp_trig_activity(NULL);
        lv_obj_move_foreground(s_home);
        stat_timer_cb(NULL);   /* 回到桌面立即刷新一次状态栏 */
    }
}

void home_hide(void)
{
    if (s_home) {
        lv_obj_add_flag(s_home, LV_OBJ_FLAG_HIDDEN);
    }
}
