/*
 * 视频播放界面
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/stat.h>

#include "esp_log.h"
#include "lvgl.h"

#include "video_ui.h"
#include "media_rows.h"
#include "video_history.h"
#include "video_player.h"
#include "video_lcd.h"
#include "perf_monitor.h"
#include "music_bt.h"
#include "bt_pause.h"
#include "app_router.h"
#include "sys_diag.h"
static bt_pause_t s_bt_pause;
#include "music_player.h"
#include "music_ui.h"
#include "settings.h"
#include "home.h"
#include "appcfg.h"
#include "theme_ui.h"
#include "music_cover.h"
#include "music_icons.h"

static const char *TAG = "video_ui";

LV_FONT_DECLARE(cjk_font_24);

#define C_BG      lv_color_hex(0x0d1117)
#define C_BAR     lv_color_hex(0x141a22)
#define C_BTN     lv_color_hex(0x21262d)
#define C_ACCENT  lv_color_hex(0x2f81f7)
#define C_TEXT    lv_color_hex(0xe6edf3)
#define C_MUTED   lv_color_hex(0x8b949e)
#define C_GREEN   lv_color_hex(0x238636)

#define CFG_PATH  "/sdcard/config/video.txt"

static lv_obj_t *s_page = NULL;
static lv_obj_t *s_topbar = NULL;
static lv_obj_t *s_title = NULL;
static lv_obj_t *s_back_btn = NULL;
static lv_obj_t *s_list_btn = NULL;
static lv_obj_t *s_set_btn = NULL;
static lv_obj_t *s_bt_lbl = NULL;
static lv_obj_t *s_pos_lbl = NULL;
static uint32_t s_info_tick;
static lv_obj_t *s_info_lbl = NULL;
static lv_obj_t *s_bar = NULL;
static lv_obj_t *s_play_img = NULL;
static lv_img_dsc_t s_control_icons[THEME_ICON_COUNT];
static lv_obj_t *s_bottom = NULL;
static lv_obj_t *s_grab = NULL;
static lv_obj_t *s_grab_pill = NULL;
static lv_obj_t *s_tap = NULL;
static lv_obj_t *s_custom_obj[THEME_CUSTOM_MAX];
static int s_custom_count = 0;
static lv_obj_t *s_bg_page = NULL;
static lv_obj_t *s_bg_list = NULL;
static lv_obj_t *s_bg_set = NULL;
static uint8_t *s_video_bg_buf = NULL;
static lv_img_dsc_t s_video_bg_dsc;
static bool s_video_bg_loaded = false;
static lv_obj_t *s_video_area = NULL;
static lv_obj_t *s_img = NULL;
static lv_obj_t *s_list_page = NULL;
static lv_obj_t *s_list = NULL;
static lv_obj_t *s_msg = NULL;
static lv_timer_t *s_timer = NULL;
static lv_img_dsc_t s_dsc;

static const video_file_t *s_files = NULL;
static int s_file_cnt = 0;
static int s_cur = -1;
static uint32_t s_limit_h = 480;
static bool s_inited = false;
static bool s_stretch = false;
static bool s_loop_on = false;
static bool s_playing = false;
static lv_obj_t *s_menu = NULL;
static lv_obj_t *s_set_page = NULL;
static lv_obj_t *s_fit_btns[2] = {NULL, NULL};
static lv_obj_t *s_loop_btns[2] = {NULL, NULL};
static lv_obj_t *s_res_btns[4] = {NULL, NULL, NULL, NULL};
static bool s_dragging = false;
static bool s_drag_resume = false;
static bool s_ignore_release = false;
static lv_obj_t *s_ctrl = NULL;
static lv_timer_t *s_ctrl_timer = NULL;
static uint32_t s_tap_last_ms = 0;
static uint32_t s_ctrl_show_at = 0;
static uint32_t s_ctrl_hide_at = 0;
#define CTRL_TAP_WINDOW_MS  300
#define CTRL_SHOW_DELAY_MS  320
#define CTRL_HIDE_DELAY_MS  3000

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

static lv_obj_t *mk_btn(lv_obj_t *parent, const char *txt, int w, int h, lv_color_t color)
{
    lv_obj_t *b = lv_btn_create(parent);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_bg_color(b, color, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_90, 0);
    lv_obj_set_style_radius(b, 14, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_border_color(b, lv_color_white(), 0);
    lv_obj_set_style_border_opa(b, LV_OPA_20, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_color(l, lv_color_white(), 0);
    lv_obj_center(l);
    return b;
}

static lv_opa_t video_opa_from_percent(int opacity)
{
    if (opacity >= 100) {
        return LV_OPA_COVER;
    }
    if (opacity <= 0) {
        return LV_OPA_TRANSP;
    }
    return (lv_opa_t)((opacity * 255 + 50) / 100);
}

static lv_obj_t *mk_icon_btn(lv_obj_t *parent, const lv_img_dsc_t *icon,
                             int x, int y, int size, lv_event_cb_t cb,
                             lv_color_t base_color, lv_opa_t base_opa)
{
    lv_obj_t *b = lv_btn_create(parent);
    lv_obj_set_size(b, size, size);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(b, base_color, 0);
    lv_obj_set_style_bg_opa(b, base_opa, 0);
    lv_obj_set_style_bg_color(b, lv_color_white(), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(b, LV_OPA_30, LV_STATE_PRESSED);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_outline_width(b, 0, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    if (cb) {
        lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    }
    lv_obj_t *img = lv_img_create(b);
    lv_img_set_src(img, icon);
    lv_obj_center(img);
    lv_obj_clear_flag(img, LV_OBJ_FLAG_CLICKABLE);
    return b;
}

/* 视频主题背景（pages.video.elements.background）。支持独立背景图或纯色；
 * 旧主题缺少 pages.video 时回退到音乐主题背景图。整页背景按主题不透明度显示，
 * 列表/设置页稍暗一些，保证玻璃卡片上的文字可读。视频界面初始化时解码并缓存，
 * 约 0.4MB PSRAM。 */
static lv_obj_t *mk_video_bg(lv_obj_t *page)
{
    lv_obj_t *img = lv_img_create(page);
    lv_obj_set_pos(img, 0, 0);
    lv_obj_set_size(img, 460, 460);
    lv_obj_add_flag(img, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(img, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_move_background(img);
    return img;
}

static lv_obj_t *mk_video_topbar(lv_obj_t *page)
{
    lv_obj_t *bar = lv_obj_create(page);
    lv_obj_set_size(bar, 460, 40);
    lv_obj_set_pos(bar, 0, 0);
    lv_obj_set_style_bg_color(bar, C_BG, 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_40, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_radius(bar, 0, 0);
    lv_obj_set_style_pad_all(bar, 0, 0);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
    return bar;
}

static uint32_t blend_rgb(uint32_t base, uint32_t fg, int opacity)
{
    if (opacity <= 0) {
        return base;
    }
    if (opacity >= 100) {
        return fg;
    }
    uint32_t br = (base >> 16) & 0xFF, bg = (base >> 8) & 0xFF, bb = base & 0xFF;
    uint32_t fr = (fg >> 16) & 0xFF, fgc = (fg >> 8) & 0xFF, fb = fg & 0xFF;
    uint32_t r = (fr * (uint32_t)opacity + br * (uint32_t)(100 - opacity)) / 100;
    uint32_t g = (fgc * (uint32_t)opacity + bg * (uint32_t)(100 - opacity)) / 100;
    uint32_t b = (fb * (uint32_t)opacity + bb * (uint32_t)(100 - opacity)) / 100;
    return ((r & 0xFF) << 16) | ((g & 0xFF) << 8) | (b & 0xFF);
}

static void video_set_page_bg(uint32_t color)
{
    lv_color_t c = theme_tone(lv_color_hex(color), theme_video_get()->elem[THEME_VIDEO_ELEM_BACKGROUND].brightness);
    if (s_page) {
        lv_obj_set_style_bg_color(s_page, c, 0);
        lv_obj_set_style_bg_opa(s_page, LV_OPA_COVER, 0);
    }
    if (s_list_page) {
        lv_obj_set_style_bg_color(s_list_page, c, 0);
        lv_obj_set_style_bg_opa(s_list_page, LV_OPA_COVER, 0);
    }
    if (s_set_page) {
        lv_obj_set_style_bg_color(s_set_page, c, 0);
        lv_obj_set_style_bg_opa(s_set_page, LV_OPA_COVER, 0);
    }
}

static void video_bg_clear_images(void)
{
    lv_obj_t *imgs[3] = { s_bg_page, s_bg_list, s_bg_set };
    for (int i = 0; i < 3; i++) {
        if (imgs[i]) {
            lv_obj_add_flag(imgs[i], LV_OBJ_FLAG_HIDDEN);
            if (lv_img_get_src(imgs[i])) lv_img_set_src(imgs[i], NULL);
        }
    }
}

static void video_bg_load(void)
{
    if (s_video_bg_loaded) {
        return;
    }
    s_video_bg_loaded = true;

    const theme_video_t *vt = theme_video_get();
    const theme_music_t *mt = theme_music_get();
    if (!vt) {
        return;
    }
    const theme_elem_t *be = &vt->elem[THEME_VIDEO_ELEM_BACKGROUND];

    const uint8_t *jpg = NULL;
    size_t jpg_len = 0;
    bool fallback = false;
    if (vt->background_jpeg && vt->background_jpeg_len > 0) {
        jpg = vt->background_jpeg;
        jpg_len = vt->background_jpeg_len;
    } else if (!vt->loaded && mt && mt->background_jpeg && mt->background_jpeg_len > 0) {
        /* 旧主题没有 pages.video：沿用音乐主题的夜景壁纸，保持现有观感。 */
        jpg = mt->background_jpeg;
        jpg_len = mt->background_jpeg_len;
        fallback = true;
    }

    uint32_t base_col = be->fill_color ? be->fill_color : 0x0d1117;
    if (be->fill_type == THEME_FILL_SOLID) {
        base_col = blend_rgb(0x0d1117, be->fill_color, be->opacity);
    } else if (be->fill_type == THEME_FILL_DEFAULT) {
        base_col = be->fill_color ? be->fill_color : 0x0d1117;
    }

    if (jpg && jpg_len > 0) {
        uint32_t sw = 0, sh = 0;
        uint8_t *rgb = music_cover_decode_jpeg(jpg, jpg_len, &sw, &sh);
        if (rgb) {
            uint32_t tw = be->w > 0 ? (uint32_t)be->w : 460;
            uint32_t th = be->h > 0 ? (uint32_t)be->h : 460;
            uint32_t dw = 0, dh = 0;
            uint8_t *scaled = music_cover_scale_fill(rgb, sw, sh, tw, th, &dw, &dh);
            if (scaled) {
                music_cover_free(rgb);
                rgb = scaled;
            } else {
                dw = sw;
                dh = sh;
            }
            if (be->blur > 0.5f) {
                uint32_t radius = (uint32_t)(be->blur + 0.5f);
                if (!music_cover_blur_inplace(rgb, dw, dh, radius)) {
                    ESP_LOGW(TAG, "视频背景模糊分配失败");
                }
            }
            s_video_bg_buf = rgb;
            memset(&s_video_bg_dsc, 0, sizeof(s_video_bg_dsc));
            s_video_bg_dsc.header.always_zero = 0;
            s_video_bg_dsc.header.cf = LV_IMG_CF_TRUE_COLOR;
            s_video_bg_dsc.header.w = dw;
            s_video_bg_dsc.header.h = dh;
            s_video_bg_dsc.data_size = dw * dh * 2;
            s_video_bg_dsc.data = s_video_bg_buf;

            int main_pct = be->opacity;
            if (main_pct < 0) {
                main_pct = 0;
            } else if (main_pct > 100) {
                main_pct = 100;
            }
            int secondary_pct = main_pct * 4 / 5;
            lv_obj_t *imgs[3] = { s_bg_page, s_bg_list, s_bg_set };
            lv_opa_t opas[3] = {
                video_opa_from_percent(main_pct),
                video_opa_from_percent(secondary_pct),
                video_opa_from_percent(secondary_pct),
            };
            for (int i = 0; i < 3; i++) {
                if (!imgs[i]) {
                    continue;
                }
                lv_img_set_src(imgs[i], &s_video_bg_dsc);
                theme_brightness(imgs[i], be->brightness);
                lv_obj_set_pos(imgs[i], be->x, be->y);
                lv_obj_set_size(imgs[i], dw, dh);
                // Image opacity avoids creating a temporary compositing layer on each scroll.
                if (imgs[i] == s_bg_list) lv_obj_set_style_img_opa(imgs[i], opas[i], 0);
                else lv_obj_set_style_opa(imgs[i], opas[i], 0);
                if (main_pct <= 0) {
                    lv_obj_add_flag(imgs[i], LV_OBJ_FLAG_HIDDEN);
                } else {
                    lv_obj_clear_flag(imgs[i], LV_OBJ_FLAG_HIDDEN);
                }
            }
            video_set_page_bg(base_col);
            lv_img_cache_invalidate_src(NULL);
            ESP_LOGI(TAG, "视频背景图已加载: %ux%u (%s)", (unsigned)dw, (unsigned)dh,
                     fallback ? "music fallback" : "video theme");
            return;
        }
        ESP_LOGW(TAG, "视频背景 JPEG 解码失败");
    }

    video_bg_clear_images();
    video_set_page_bg(base_col);
    ESP_LOGI(TAG, "视频背景使用颜色 #%06lx", (unsigned long)base_col);
}

static void fmt_time(char *buf, size_t n, uint32_t ms)
{
    uint32_t sec = ms / 1000;
    snprintf(buf, n, "%02u:%02u", (unsigned)(sec / 60), (unsigned)(sec % 60));
}

static const uint32_t s_res_vals[4] = {240, 360, 480, 720};

static void limit_load(void)
{
    int v = appcfg_get_int("video_max_h", 480);
    if (v == 240 || v == 360 || v == 480 || v == 720) {
        s_limit_h = (uint32_t)v;
    }
    s_stretch = appcfg_get_int("video_fit", 0) != 0;
    s_loop_on = appcfg_get_int("video_loop", 0) != 0;
}

static void update_menu_highlights(void)
{
    for (int i = 0; i < 2; i++) {
        if (s_fit_btns[i]) {
            theme_menu_select(s_fit_btns[i], ((s_stretch ? 1 : 0) == i));
        }
        if (s_loop_btns[i]) {
            theme_menu_select(s_loop_btns[i], ((s_loop_on ? 1 : 0) == i));
        }
    }
    for (int i = 0; i < 4; i++) {
        if (s_res_btns[i]) {
            theme_menu_select(s_res_btns[i], (s_res_vals[i] == s_limit_h));
        }
    }
}

static void update_bt_label(void)
{
    if (!s_bt_lbl) {
        return;
    }
    char b[64];
    bool conn = music_bt_connected();
    snprintf(b, sizeof(b), "蓝牙: %s", music_bt_state_str());
    if (strcmp(lv_label_get_text(s_bt_lbl), b) != 0) {
        lv_label_set_text(s_bt_lbl, b);
    }
    static int8_t last_conn = -1;
    if (last_conn != (int8_t)conn) {
        lv_obj_set_style_text_color(s_bt_lbl, conn ? C_ACCENT : C_MUTED, 0);
        last_conn = (int8_t)conn;
    }
}

/* ---------------- 错误/提示弹窗 ---------------- */
static void msg_close_cb(lv_event_t *e)
{
    (void)e;
    if (s_msg) {
        lv_obj_del(s_msg);
        s_msg = NULL;
    }
}

static void show_msg(const char *text)
{
    if (s_msg) {
        lv_obj_del(s_msg);
    }
    s_msg = lv_obj_create(lv_scr_act());
    lv_obj_set_size(s_msg, 460, 460);
    lv_obj_set_pos(s_msg, 0, 0);
    lv_obj_set_style_bg_color(s_msg, lv_color_hex(0x0d1117), 0);
    lv_obj_set_style_border_width(s_msg, 0, 0);
    lv_obj_set_style_radius(s_msg, 0, 0);
    lv_obj_set_style_pad_all(s_msg, 0, 0);
    lv_obj_clear_flag(s_msg, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *card = lv_obj_create(s_msg);
    lv_obj_set_size(card, 400, 300);
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, C_BAR, 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_90, 0);
    lv_obj_set_style_radius(card, 22, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_white(), 0);
    lv_obj_set_style_border_opa(card, LV_OPA_20, 0);
    lv_obj_set_style_shadow_width(card, 0, 0);
    lv_obj_set_style_pad_all(card, 0, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *l = lv_label_create(card);
    lv_label_set_text(l, text);
    lv_obj_set_width(l, 350);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_color(l, lv_color_white(), 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, 26);

    lv_obj_t *close = mk_btn(card, "关闭", 140, 50, C_ACCENT);
    lv_obj_align(close, LV_ALIGN_BOTTOM_MID, 0, -24);
    lv_obj_add_event_cb(close, msg_close_cb, LV_EVENT_CLICKED, NULL);
    set_cjk(s_msg);
}

/* ---------------- 视频列表 ---------------- */
static media_rows_t s_rows;
static lv_obj_t *s_list_title;
static video_history_t s_history;
static uint32_t s_checkpoint_tick;

static uint64_t movie_id(int i)
{
    const video_file_t *f = &s_files[i];
    return video_identity(f->path, f->size, f->stamp, f->parts);
}

static void store_position(int idx, uint32_t pos, uint32_t dur)
{
    if (idx < 0 || idx >= s_file_cnt || !history_update(&s_history, movie_id(idx), pos, dur)) return;
    char encoded[VIDEO_HISTORY_LENGTH];
    history_encode(&s_history, encoded);
    appcfg_set_str("video_history", encoded);
}

static void checkpoint(void)
{
    if (!s_playing || s_cur < 0 || video_player_error()[0]) return;
    uint32_t dur = video_player_duration_ms();
    uint32_t pos = video_player_position_ms();
    if (video_player_finished()) store_position(s_cur, 0, 0);
    else if (dur && pos >= 1000) store_position(s_cur, pos, dur);
    s_checkpoint_tick = lv_tick_get();
}

static void start_movie(int idx, bool restart);
static void video_ui_play_index(int idx) { start_movie(idx, false); }

static void list_row_cb(lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_target(e);
    int idx = (int)(intptr_t)lv_obj_get_user_data(b);
    start_movie(idx, lv_event_get_code(e) == LV_EVENT_LONG_PRESSED);
    if (s_list_page) {
        lv_obj_add_flag(s_list_page, LV_OBJ_FLAG_HIDDEN);
    }
}

static void list_close_cb(lv_event_t *e)
{
    (void)e;
    if (s_list_page) {
        lv_obj_add_flag(s_list_page, LV_OBJ_FLAG_HIDDEN);
    }
}

static void list_scroll_cb(lv_event_t *e)
{
    static uint32_t start, updates;
    static int min_y, max_y;
    switch (lv_event_get_code(e)) {
    case LV_EVENT_SCROLL_BEGIN:
        start = lv_tick_get();
        updates = 0;
        min_y = max_y = lv_obj_get_scroll_y(s_list);
        break;
    case LV_EVENT_SCROLL: {
        int y = lv_obj_get_scroll_y(s_list);
        if (y < min_y) min_y = y;
        if (y > max_y) max_y = y;
        updates++;
        break;
    }
    case LV_EVENT_SCROLL_END:
        if (updates >= 4) {
            ESP_LOGI(TAG, "playlist: %u scroll updates in %u ms, y=%d..%d",
                     (unsigned)updates, (unsigned)lv_tick_elaps(start),
                     min_y, max_y);
        }
        break;
    default:
        break;
    }
}

static void bind_movie(lv_obj_t *label, int i)
{
    char nm[VIDEO_PATH_MAX];
    video_file_title(&s_files[i], nm);
    int slot = history_find(&s_history, movie_id(i));
    if (slot < 0) lv_label_set_text(label, nm);
    else {
        video_record_t r = s_history.records[slot];
        lv_label_set_text_fmt(label, "%u%%  %s", (unsigned)(r.pos * 100u / r.dur), nm);
    }
}

static void list_sync(void)
{
    checkpoint();
    lv_label_set_text_fmt(s_list_title, "视频 %d%s   长按从头播放", s_file_cnt,
                          video_player_scan_incomplete() ? " (部分)" : "");
    media_rows_refresh(&s_rows, s_file_cnt, true);
}

static void start_movie(int idx, bool restart)
{
    if (idx < 0 || idx >= s_file_cnt) return;
    checkpoint();
    int slot = history_find(&s_history, movie_id(idx));
    uint32_t ms = (!restart && slot >= 0) ? s_history.records[slot].pos * 1000u : 0;
    music_ui_stop_playback();   /* 音乐/视频互斥：先终止音乐 */
    s_playing = false;
    video_info_t info;
    esp_err_t e = video_player_play_from(s_files[idx].path, s_limit_h, &info, ms);
    if (e != ESP_OK) {
        diag_event(DIAG_VIDEO_ERROR, e);
        s_cur = -1;
        show_msg(video_player_error());
        return;
    }
    s_cur = idx;
    if (restart) store_position(idx, 0, 0);
    s_checkpoint_tick = lv_tick_get();
    s_playing = true;
    s_bt_pause = (bt_pause_t){.up = music_bt_connected()};
    lv_obj_add_flag(s_img, LV_OBJ_FLAG_HIDDEN);

    char nm[VIDEO_PATH_MAX];
    video_file_title(&s_files[idx], nm);
    lv_label_set_text(s_title, nm);

    char b[96];
    snprintf(b, sizeof(b), "%lux%lu  %lu.%02lu fps  %s",
             (unsigned long)info.width, (unsigned long)info.height,
             (unsigned long)(info.fps_x100 / 100), (unsigned long)(info.fps_x100 % 100),
             info.has_audio ? "含音频" : "无音频");
    s_info_tick = lv_tick_get();
    if (ms) lv_label_set_text_fmt(s_info_lbl, "继续 %u:%02u", (unsigned)(ms/60000), (unsigned)(ms/1000%60));
    else lv_label_set_text(s_info_lbl, b);
    lv_obj_clear_flag(s_info_lbl, LV_OBJ_FLAG_HIDDEN);
}

static void play_cb(lv_event_t *e)
{
    (void)e;
    if (s_cur < 0) {
        if (s_list) {
            list_sync();
        }
        if (s_list_page) {
            lv_obj_clear_flag(s_list_page, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(s_list_page);
        }
        return;
    }
    if (video_player_finished()) {
        video_ui_play_index(s_cur);
        return;
    }
    s_bt_pause.held = false;
    video_player_set_pause(!video_player_is_paused());
    if (video_player_is_paused()) checkpoint();
}


static void update_play_icon(void)
{
    if (!s_play_img) {
        return;
    }
    bool finished = s_cur >= 0 && video_player_finished();
    bool playing = s_cur >= 0 && !finished && !video_player_is_paused();
    int slot = playing ? THEME_ICON_PAUSE : THEME_ICON_PLAY;
    if (finished && s_control_icons[THEME_ICON_REPLAY].data) slot = THEME_ICON_REPLAY;
    const lv_img_dsc_t *src = s_control_icons[slot].data ? &s_control_icons[slot] :
                              playing ? &mi_pause : &mi_play;
    if (lv_img_get_src(s_play_img) != (const void *)src) {
        lv_img_set_src(s_play_img, src);
    }
}

static void video_relative(int delta)
{
    if (!s_files || s_file_cnt <= 0) {
        return;
    }
    int idx;
    if (s_cur < 0) {
        idx = (delta >= 0) ? 0 : s_file_cnt - 1;
    } else {
        idx = (s_cur + delta + s_file_cnt) % s_file_cnt;
    }
    ESP_LOGI(TAG, "切换视频: %d -> %d", s_cur, idx);
    video_ui_play_index(idx);
}

static void prev_cb(lv_event_t *e)
{
    (void)e;
    video_relative(-1);
}

static void next_cb(lv_event_t *e)
{
    (void)e;
    video_relative(1);
}

/* ---------------- 中央播放控制浮层（单击显示 / 双击暂停） ---------------- */
static void ctrl_hide(void)
{
    s_tap_last_ms = 0;
    s_ctrl_show_at = 0;
    s_ctrl_hide_at = 0;
    if (s_ctrl) {
        lv_obj_add_flag(s_ctrl, LV_OBJ_FLAG_HIDDEN);
    }
}

static void ctrl_show(void)
{
    if (!s_ctrl) {
        return;
    }
    const theme_video_t *vt = theme_video_get();
    if (vt && vt->elem[THEME_VIDEO_ELEM_CONTROLS].opacity <= 0) {
        return;
    }
    update_play_icon();
    lv_obj_clear_flag(s_ctrl, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_ctrl);
    s_ctrl_hide_at = lv_tick_get() + CTRL_HIDE_DELAY_MS;
}

static void ctrl_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (!s_dragging) {
        int action = bt_pause_step(&s_bt_pause, music_bt_connected(), music_bt_connecting(),
            s_playing && !video_player_finished(), video_player_is_paused(), lv_tick_get());
        if (action != BT_KEEP) {
            video_player_set_pause(action == BT_PAUSE);
            if (action == BT_PAUSE) checkpoint();
        }
    }
    uint32_t now = lv_tick_get();
    if (s_ctrl_show_at && (int32_t)(now - s_ctrl_show_at) >= 0) {
        s_ctrl_show_at = 0;
        ctrl_show();
    }
    if (s_ctrl_hide_at && (int32_t)(now - s_ctrl_hide_at) >= 0) {
        ctrl_hide();
    }
}

static void page_tap_cb(lv_event_t *e)
{
    (void)e;
    uint32_t now = lv_tick_get();
    if (s_tap_last_ms && (uint32_t)(now - s_tap_last_ms) < CTRL_TAP_WINDOW_MS) {
        s_tap_last_ms = 0;
        s_ctrl_show_at = 0;
        ESP_LOGI(TAG, "双击：切换播放/暂停");
        play_cb(NULL);
        if (s_ctrl && !lv_obj_has_flag(s_ctrl, LV_OBJ_FLAG_HIDDEN)) {
            s_ctrl_hide_at = now + CTRL_HIDE_DELAY_MS;
        }
        return;
    }
    s_tap_last_ms = now;
    s_ctrl_show_at = now + CTRL_SHOW_DELAY_MS;
}

static void build_tap_area(void)
{
    s_tap = lv_obj_create(s_page);
    lv_obj_set_pos(s_tap, 0, 40);
    lv_obj_set_size(s_tap, 460, 340);
    lv_obj_set_style_bg_opa(s_tap, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_tap, 0, 0);
    lv_obj_set_style_radius(s_tap, 0, 0);
    lv_obj_set_style_pad_all(s_tap, 0, 0);
    lv_obj_clear_flag(s_tap, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_tap, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_tap, page_tap_cb, LV_EVENT_CLICKED, NULL);
}

static void ctrl_prev_cb(lv_event_t *e)
{
    (void)e;
    s_tap_last_ms = 0;
    s_ctrl_hide_at = lv_tick_get() + CTRL_HIDE_DELAY_MS;
    prev_cb(NULL);
}

static void ctrl_next_cb(lv_event_t *e)
{
    (void)e;
    s_tap_last_ms = 0;
    s_ctrl_hide_at = lv_tick_get() + CTRL_HIDE_DELAY_MS;
    next_cb(NULL);
}

static void ctrl_play_cb(lv_event_t *e)
{
    (void)e;
    s_tap_last_ms = 0;
    s_ctrl_hide_at = lv_tick_get() + CTRL_HIDE_DELAY_MS;
    play_cb(NULL);
}

static lv_obj_t *mk_ctrl_btn(lv_obj_t *parent, const lv_img_dsc_t *icon, int x,
                             lv_event_cb_t cb, lv_color_t base_color, lv_opa_t base_opa)
{
    return mk_icon_btn(parent, icon, x, 0, 64, cb, base_color, base_opa);
}

static void control_icons_ready(void *data)
{
    (void)data;
    const theme_png_t *icons = theme_video_get()->icons;
    for (int i = 0; i < THEME_ICON_COUNT; i++)
        theme_decode_button_png(&icons[i], &s_control_icons[i]);
    const int slots[] = {THEME_ICON_PREV, THEME_ICON_NEXT};
    for (int i = 0; i < 2; i++) {
        const lv_img_dsc_t *art = &s_control_icons[slots[i]];
        if (art->data) {
            lv_obj_t *img = lv_obj_get_child(lv_obj_get_child(s_ctrl, 2*i), 0);
            lv_img_set_src(img, art);
            lv_obj_set_style_img_recolor_opa(img, LV_OPA_TRANSP, 0);
        }
    }
    if (s_control_icons[THEME_ICON_PLAY].data || s_control_icons[THEME_ICON_PAUSE].data ||
        s_control_icons[THEME_ICON_REPLAY].data)
        lv_obj_set_style_img_recolor_opa(s_play_img, LV_OPA_TRANSP, 0);
    update_play_icon();
}

static void build_controls(void)
{
    s_ctrl = lv_obj_create(s_page);
    lv_obj_set_size(s_ctrl, 216, 64);
    lv_obj_center(s_ctrl);
    lv_obj_set_style_bg_opa(s_ctrl, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_ctrl, 0, 0);
    lv_obj_set_style_radius(s_ctrl, 0, 0);
    lv_obj_set_style_pad_all(s_ctrl, 0, 0);
    lv_obj_clear_flag(s_ctrl, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(s_ctrl, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_ctrl, LV_OBJ_FLAG_HIDDEN);
    mk_ctrl_btn(s_ctrl, &mi_prev, 0, ctrl_prev_cb, lv_color_hex(0x0d1117), LV_OPA_50);
    lv_obj_t *play_btn = mk_ctrl_btn(s_ctrl, &mi_play, 76, ctrl_play_cb, C_ACCENT, LV_OPA_70);
    s_play_img = lv_obj_get_child(play_btn, 0);
    mk_ctrl_btn(s_ctrl, &mi_next, 152, ctrl_next_cb, lv_color_hex(0x0d1117), LV_OPA_50);
    update_play_icon();
}

static void apply_fit_mode(bool stretch)
{
    s_stretch = stretch;
    video_player_set_stretch(s_stretch);
    update_menu_highlights();
    appcfg_set_int("video_fit", s_stretch ? 1 : 0);
    ESP_LOGI(TAG, "视频画面模式: %s", s_stretch ? "拉伸铺满" : "等比适应");
}

static void apply_loop_mode(bool on)
{
    s_loop_on = on;
    update_menu_highlights();
    appcfg_set_int("video_loop", s_loop_on ? 1 : 0);
    ESP_LOGI(TAG, "视频循环播放: %s", s_loop_on ? "开" : "关");
}

static void apply_res_index(int idx)
{
    if (idx < 0 || idx > 3) {
        return;
    }
    s_limit_h = s_res_vals[idx];
    update_menu_highlights();
    appcfg_set_int("video_max_h", (int)s_limit_h);
    ESP_LOGI(TAG, "视频分辨率上限: %luP", (unsigned long)s_limit_h);
}

static void cycle_resolution(void)
{
    int idx = 0;
    for (int i = 0; i < 4; i++) {
        if (s_res_vals[i] == s_limit_h) {
            idx = i;
            break;
        }
    }
    apply_res_index((idx + 1) % 4);
}

static void fit_opt_cb(lv_event_t *e)
{
    int m = (int)(intptr_t)lv_event_get_user_data(e);
    apply_fit_mode(m == 1);
}

static void loop_opt_cb(lv_event_t *e)
{
    int m = (int)(intptr_t)lv_event_get_user_data(e);
    apply_loop_mode(m == 1);
}

static void res_opt_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    apply_res_index(idx);
}

static void list_cb(lv_event_t *e)
{
    (void)e;
    list_sync();
    if (s_list_page) {
        lv_obj_clear_flag(s_list_page, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_list_page);
    }
}

static void home_cb(lv_event_t *e)
{
    (void)e;
    app_open(APP_HOME);
}

/* ---------------- 定时刷新 ---------------- */

static void seek_bar_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *sl = lv_event_get_target(e);
    uint32_t dur = video_player_duration_ms();
    if (dur == 0 || s_cur < 0) {
        s_dragging = false;
        return;
    }
    int32_t val = lv_slider_get_value(sl);
    uint32_t ms = (uint32_t)((uint64_t)val * dur / 1000);
    if (code == LV_EVENT_PRESSED) {
        s_dragging = true;
        s_bt_pause.held = false;
        s_ignore_release = false;
        if (s_cur >= 0 && !video_player_finished()) {
            s_drag_resume = !video_player_is_paused();
            video_player_set_pause(true);   /* 拖动时先暂停，松手 seek 后再恢复 */
        } else {
            s_drag_resume = false;
        }
        ESP_LOGI(TAG, "拖动开始: %u ms resume=%d", (unsigned)ms, (int)s_drag_resume);
        return;
    }
    if (code == LV_EVENT_PRESS_LOST) {
        if (s_dragging) {
            s_dragging = false;
            s_ignore_release = true;
            if (s_drag_resume) {
                video_player_set_pause(false);
                s_drag_resume = false;
            }
            ESP_LOGI(TAG, "拖动取消（手指移出）");
        }
        return;
    }
    if (code == LV_EVENT_VALUE_CHANGED) {
        lv_indev_t *ind = lv_indev_get_next(NULL);
        bool active = s_dragging || (ind && lv_indev_get_obj_act() == sl);
        if (active && s_pos_lbl) {
            char p1[16], p2[16], b[40];
            fmt_time(p1, sizeof(p1), ms);
            fmt_time(p2, sizeof(p2), dur);
            snprintf(b, sizeof(b), "%s/%s", p1, p2);
            lv_label_set_text(s_pos_lbl, b);
        }
        return;
    }
    if (code == LV_EVENT_RELEASED) {
        if (s_ignore_release) {
            s_ignore_release = false;
            return;
        }
        bool resume = s_drag_resume;
        s_dragging = false;
        s_drag_resume = false;
        ESP_LOGI(TAG, "拖动结束: %u ms resume=%d", (unsigned)ms, (int)resume);
        if (video_player_seek(ms) == ESP_OK) {
            store_position(s_cur, ms, dur);
            s_playing = true;
            if (resume) {
                video_player_set_pause(false);
            }
        } else {
            if (resume) {
                video_player_set_pause(false);
            }
            show_msg(video_player_error());
        }
    }
}

static bool video_covered(lv_obj_t *parent, int start, const lv_area_t *a)
{
    int n = lv_obj_get_child_cnt(parent);
    for (int i = start; i < n; ++i) {
        lv_obj_t *o = lv_obj_get_child(parent, i);
        if (o != s_tap && !lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) &&
            _lv_area_is_on(&o->coords, a)) return true;
    }
    return false;
}

static bool video_unobstructed(uint32_t w, uint32_t h)
{
    const lv_area_t *a = &s_img->coords;
    if (lv_area_get_width(a) != w || lv_area_get_height(a) != h ||
        lv_obj_get_style_clip_corner(s_video_area, 0) ||
        lv_obj_get_style_img_opa(s_img, 0) != LV_OPA_COVER ||
        lv_obj_get_style_img_recolor_opa(s_img, 0) ||
        video_covered(lv_layer_top(), 0, a) || video_covered(lv_layer_sys(), 0, a)) return false;
    for (lv_obj_t *o = s_img; o; o = lv_obj_get_parent(o)) {
        if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) || lv_obj_get_style_opa(o, 0) != LV_OPA_COVER ||
            !_lv_area_is_in(a, &o->coords, 0)) return false;
        lv_obj_t *parent = lv_obj_get_parent(o);
        if (!parent) return o == lv_scr_act();
        if (video_covered(parent, lv_obj_get_index(o)+1, a)) return false;
    }
    return false;
}

static void video_tick(lv_timer_t *t)
{
    bool mjpeg = s_playing && video_player_is_mjpeg() && !video_player_is_paused();
    uint32_t period = mjpeg ? 10 : 30;
    if (t->period != period) lv_timer_set_period(t, period);

    if (!s_page || lv_obj_has_flag(s_page, LV_OBJ_FLAG_HIDDEN)) {
        return;
    }
    if (s_playing && !s_dragging && (video_player_finished() || lv_tick_elaps(s_checkpoint_tick) >= 15000))
        checkpoint();
    // Only the newest frame is needed once the opaque playlist closes.
    if (s_list_page && !lv_obj_has_flag(s_list_page, LV_OBJ_FLAG_HIDDEN)) return;
    /* 蓝牙状态文字无需跟随 30ms 视频刷新，约 1 秒更新一次即可 */
    static uint32_t bt_ticks = 0;
    if (bt_ticks == 0) {
        update_bt_label();
    }
    if ((bt_ticks += period) >= 1000) {
        bt_ticks = 0;
    }
    // Recreate the decoder once only if it still lags after Wi-Fi releases RAM.
    static bool wifi_was_on, check_resume;
    static uint32_t off_tick;
    bool wifi_on = settings_wifi_ready();
    if (wifi_was_on && !wifi_on && s_playing && video_player_mp4_behind()) {
        check_resume = true;
        off_tick = lv_tick_get();
    }
    wifi_was_on = wifi_on;
    if (wifi_on || !s_playing || s_dragging || !video_player_mp4_behind()) check_resume = false;
    if (check_resume && !video_player_is_paused() && lv_tick_elaps(off_tick) >= 1200) {
        check_resume = false;
        uint32_t pos = video_player_position_ms();
        if (pos && pos < video_player_duration_ms()) {
            ESP_LOGI(TAG, "Wi-Fi off: resync delayed MP4 at %u ms", (unsigned)pos);
            if (video_player_seek(pos) != ESP_OK) {
                s_playing = false;
                show_msg(video_player_error());
            }
            return;
        }
    }
    if (!s_playing) {
        update_play_icon();
        return;
    }

    const uint8_t *data = NULL;
    uint32_t w = 0, h = 0, seq = 0;
    if (video_player_poll_frame(&data, &w, &h, &seq)) {
        perf_ui_frame();
        if (lv_tick_elaps(s_info_tick) >= 1500 && !lv_obj_has_flag(s_info_lbl, LV_OBJ_FLAG_HIDDEN))
            lv_obj_add_flag(s_info_lbl, LV_OBJ_FLAG_HIDDEN);
        static uint32_t last_tick, frames, first_seq, direct, last_dma, max_gap;
        static uint32_t previous_ui, ui_gap;
        uint32_t now_ui = lv_tick_get();
        if (previous_ui && now_ui - previous_ui > ui_gap) ui_gap = now_ui - previous_ui;
        previous_ui = now_ui;
        uint32_t elapsed = lv_tick_elaps(last_tick);
        if (!last_tick || elapsed > 6000 || seq < first_seq) {
            last_tick = lv_tick_get();
            frames = direct = last_dma = max_gap = 0;
            ui_gap = 0;
            first_seq = seq;
        } else if (elapsed >= 5000) {
            ESP_LOGI(TAG, "UI frames=%u dma=%u gap=%ums ui_gap=%ums wifi=%d published=%u in %u ms", (unsigned)frames,
                     (unsigned)direct, (unsigned)max_gap, (unsigned)ui_gap, wifi_on,
                     (unsigned)(seq - first_seq), (unsigned)elapsed);
            ui_gap = 0;
            last_tick = lv_tick_get();
            first_seq = seq;
            frames = direct = last_dma = max_gap = 0;
        }
        frames++;
        bool layout = s_dsc.header.w != w || s_dsc.header.h != h ||
                      lv_img_get_src(s_img) != &s_dsc || lv_obj_has_flag(s_img, LV_OBJ_FLAG_HIDDEN);
        lv_img_cache_invalidate_src(&s_dsc);
        s_dsc.data = data;
        if (layout) {
            s_dsc.header.cf = LV_IMG_CF_TRUE_COLOR;
            s_dsc.header.w = w;
            s_dsc.header.h = h;
            s_dsc.data_size = w * h * 2;
            lv_obj_set_size(s_img, w, h);
            lv_img_set_src(s_img, &s_dsc);
            // Match the LCD even-pixel rounder so the opaque image covers the redraw.
            lv_coord_t x = (lv_obj_get_width(s_video_area) - (int)w) / 2;
            lv_coord_t y = (lv_obj_get_height(s_video_area) - (int)h) / 2;
            x -= x > 0 && ((x + s_video_area->coords.x1) & 1);
            y -= y > 0 && ((y + s_video_area->coords.y1) & 1);
            lv_obj_set_align(s_img, LV_ALIGN_TOP_LEFT);
            lv_obj_set_pos(s_img, x, y);
            lv_coord_t r = lv_obj_get_style_radius(s_video_area, 0);
            lv_obj_set_style_clip_corner(s_video_area, x < r && y < r, 0);
            lv_obj_clear_flag(s_img, LV_OBJ_FLAG_HIDDEN);
        } else if (mjpeg && video_unobstructed(w, h) && video_lcd_present(&s_img->coords, data)) {
            uint32_t now = lv_tick_get();
            if (last_dma && now-last_dma > max_gap) max_gap = now-last_dma;
            last_dma = now;
            ++direct;
            perf_dma_frame();
        } else {
            lv_obj_invalidate(s_img);
        }
    }

    lv_indev_t *ind_now = lv_indev_get_next(NULL);
    bool bar_active = (ind_now && lv_indev_get_obj_act() == s_bar);
    if (s_bar && !s_dragging && !bar_active) {
        uint32_t dur = video_player_duration_ms();
        if (dur > 0) {
            uint32_t pos = video_player_position_ms();
            int32_t val = (int32_t)((uint64_t)pos * 1000 / dur);
            if (lv_slider_get_value(s_bar) != val) {
                lv_slider_set_value(s_bar, val, LV_ANIM_OFF);
            }
        }
    }
    if (s_pos_lbl && !s_dragging && !bar_active) {
        uint32_t dur = video_player_duration_ms();
        if (dur > 0 || s_cur < 0) {
            char b[40];
            char p1[16], p2[16];
            fmt_time(p1, sizeof(p1), video_player_position_ms());
            if (dur > 0) {
                fmt_time(p2, sizeof(p2), dur);
            } else {
                snprintf(p2, sizeof(p2), "--:--");
            }
            snprintf(b, sizeof(b), "%s/%s", p1, p2);
            if (strcmp(lv_label_get_text(s_pos_lbl), b) != 0) {
                lv_label_set_text(s_pos_lbl, b);
            }
        }
    }
    update_play_icon();

    /* 循环播放：自然结束后自动重播（仅页面可见、无悬浮页时） */
    if (s_playing && s_cur >= 0 && video_player_finished()) {
        if (video_player_error()[0]) {
            s_playing = false;
            show_msg(video_player_error());
        } else if (s_loop_on &&
            s_page && !lv_obj_has_flag(s_page, LV_OBJ_FLAG_HIDDEN) &&
            s_list_page && lv_obj_has_flag(s_list_page, LV_OBJ_FLAG_HIDDEN) &&
            s_set_page && lv_obj_has_flag(s_set_page, LV_OBJ_FLAG_HIDDEN) &&
            s_menu && lv_obj_has_flag(s_menu, LV_OBJ_FLAG_HIDDEN)) {
            ESP_LOGI(TAG, "循环播放：重新开始");
            start_movie(s_cur, true);
        } else if (!s_loop_on) {
            s_playing = false;
        }
    }
}

/* ---------------- 界面构建 ---------------- */

/* ---------------- 视频设置页 / 上拉菜单 ---------------- */
static void set_close_cb(lv_event_t *e)
{
    (void)e;
    if (s_set_page) {
        lv_obj_add_flag(s_set_page, LV_OBJ_FLAG_HIDDEN);
    }
}

static void set_bt_cb(lv_event_t *e)
{
    (void)e;
    if (s_set_page) {
        lv_obj_add_flag(s_set_page, LV_OBJ_FLAG_HIDDEN);
    }
    app_open(APP_BT_AUDIO);
}

static void build_settings_page(void)
{
    s_set_page = lv_obj_create(lv_scr_act());
    lv_obj_set_size(s_set_page, 460, 460);
    lv_obj_set_pos(s_set_page, 0, 0);
    lv_obj_set_style_bg_color(s_set_page, C_BG, 0);
    lv_obj_set_style_border_width(s_set_page, 0, 0);
    lv_obj_set_style_radius(s_set_page, 0, 0);
    lv_obj_set_style_pad_all(s_set_page, 0, 0);
    lv_obj_clear_flag(s_set_page, LV_OBJ_FLAG_SCROLLABLE);

    s_bg_set = mk_video_bg(s_set_page);
    mk_video_topbar(s_set_page);

    lv_obj_t *title = lv_label_create(s_set_page);
    lv_label_set_text(title, "视频设置");
    lv_obj_set_style_text_color(title, lv_color_white(), 0);
    lv_obj_set_pos(title, 56, 8);

    mk_icon_btn(s_set_page, &mi_back, 10, 2, 36, set_close_cb,
                lv_color_hex(0x2f4c7a), LV_OPA_70);

    lv_obj_t *card = lv_obj_create(s_set_page);
    lv_obj_set_size(card, 424, 330);
    lv_obj_set_pos(card, 18, 56);
    lv_obj_set_style_bg_color(card, C_BG, 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_70, 0);
    lv_obj_set_style_radius(card, 22, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_white(), 0);
    lv_obj_set_style_border_opa(card, LV_OPA_20, 0);
    lv_obj_set_style_shadow_width(card, 0, 0);
    lv_obj_set_style_pad_all(card, 0, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *bto = mk_btn(card, "蓝牙音频输出", 260, 54, C_ACCENT);
    lv_obj_align(bto, LV_ALIGN_TOP_MID, 0, 26);
    lv_obj_add_event_cb(bto, set_bt_cb, LV_EVENT_CLICKED, NULL);

    s_bt_lbl = lv_label_create(card);
    lv_label_set_text(s_bt_lbl, "蓝牙: 未连接");
    lv_obj_set_style_text_color(s_bt_lbl, C_MUTED, 0);
    lv_obj_set_style_text_align(s_bt_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_bt_lbl, 360);
    lv_obj_align(s_bt_lbl, LV_ALIGN_TOP_MID, 0, 96);

    lv_obj_t *hint = lv_label_create(card);
    lv_label_set_text(hint, "音量在快捷设置面板（顶部下拉）中调节\n画面模式/循环播放/分辨率上限在视频上拉菜单中设置\n设置自动保存到 /sdcard/config/settings.txt");
    lv_obj_set_style_text_color(hint, C_MUTED, 0);
    lv_obj_set_width(hint, 380);
    lv_label_set_long_mode(hint, LV_LABEL_LONG_WRAP);
    lv_obj_set_pos(hint, 22, 136);

    set_cjk(s_set_page);
    lv_obj_add_flag(s_set_page, LV_OBJ_FLAG_HIDDEN);
}

static void menu_close_cb(lv_event_t *e)
{
    (void)e;
    if (s_menu) {
        lv_obj_add_flag(s_menu, LV_OBJ_FLAG_HIDDEN);
    }
}

static void menu_open_show(void)
{
    if (!s_menu) {
        return;
    }
    ctrl_hide();
    update_menu_highlights();
    lv_obj_clear_flag(s_menu, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_menu);
    ESP_LOGI(TAG, "打开视频上拉菜单");
}

static void menu_grab_cb(lv_event_t *e)
{
    (void)e;
    menu_open_show();
}

static void menu_set_cb(lv_event_t *e)
{
    (void)e;
    menu_close_cb(NULL);
    if (!s_set_page) {
        return;
    }
    lv_obj_clear_flag(s_set_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_set_page);
    ESP_LOGI(TAG, "打开视频设置");
}

/* ---------------- 视频主题布局（v5） ---------------- */

static void apply_panel_layer(lv_obj_t *o, const theme_elem_t *e)
{
    if (!o || !e) {
        return;
    }
    uint32_t col = (e->fill_type == THEME_FILL_SOLID) ? e->fill_color : 0x0d1117;
    lv_obj_set_pos(o, e->x, e->y);
    lv_obj_set_size(o, e->w, e->h);
    lv_obj_set_style_bg_color(o, lv_color_hex(col), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, e->radius, 0);
    lv_obj_set_style_opa(o, video_opa_from_percent(e->opacity), 0);
    theme_brightness(o, e->brightness);
    if (e->opacity <= 0) {
        lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN);
    }
}

static void apply_text_layer(lv_obj_t *lbl, const theme_elem_t *e)
{
    if (!lbl || !e) {
        return;
    }
    uint32_t col = e->text_color ? e->text_color : 0xffffff;
    lv_obj_set_pos(lbl, e->x, e->y);
    lv_obj_set_size(lbl, e->w, e->h);
    lv_obj_set_style_text_color(lbl, lv_color_hex(col), 0);
    lv_obj_set_style_text_opa(lbl, LV_OPA_COVER, 0);
    lv_obj_set_style_opa(lbl, video_opa_from_percent(e->opacity), 0);
    theme_brightness(lbl, e->brightness);
    if (e->opacity <= 0) {
        lv_obj_add_flag(lbl, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_clear_flag(lbl, LV_OBJ_FLAG_HIDDEN);
    }
}

static void apply_icon_layer(lv_obj_t *btn, const theme_elem_t *e)
{
    if (!btn || !e) {
        return;
    }
    lv_obj_set_pos(btn, e->x, e->y);
    lv_obj_set_size(btn, e->w, e->h);
    if (e->fill_type == THEME_FILL_SOLID) {
        lv_obj_set_style_bg_color(btn, lv_color_hex(e->fill_color), 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    } else {
        lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, 0);
    }
    theme_button_apply(btn, &e->button, e->brightness);
    lv_obj_set_style_opa(btn, video_opa_from_percent(e->opacity), 0);
    theme_brightness(btn, e->brightness);
    lv_obj_t *img = lv_obj_get_child(btn, 0);
    if (img) {
        uint32_t col = e->text_color ? e->text_color : 0xffffff;
        lv_obj_set_style_img_recolor(img, lv_color_hex(col), 0);
        lv_obj_set_style_img_recolor_opa(img, LV_OPA_COVER, 0);
    }
    if (e->opacity <= 0) {
        lv_obj_add_flag(btn, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    } else {
        lv_obj_clear_flag(btn, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    }
}

static void apply_video_layer(const theme_elem_t *e)
{
    if (!s_video_area || !e) {
        return;
    }
    uint32_t col = (e->fill_type == THEME_FILL_SOLID) ? e->fill_color : 0x000000;
    lv_obj_set_pos(s_video_area, e->x, e->y);
    lv_obj_set_size(s_video_area, e->w, e->h);
    lv_obj_set_style_bg_color(s_video_area, lv_color_hex(col), 0);
    lv_obj_set_style_bg_opa(s_video_area, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_video_area, e->radius, 0);
    lv_obj_set_style_clip_corner(s_video_area, e->radius > 0, 0);
    lv_obj_set_style_opa(s_video_area, video_opa_from_percent(e->opacity), 0);
    theme_brightness(s_video_area, e->brightness);
    if (e->opacity <= 0) {
        lv_obj_add_flag(s_video_area, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_clear_flag(s_video_area, LV_OBJ_FLAG_HIDDEN);
    }
    video_player_set_view_size((uint32_t)e->w, (uint32_t)e->h);
}

static void apply_slider_layer(const theme_elem_t *e)
{
    if (!s_bar || !e) {
        return;
    }
    uint32_t col = (e->fill_type == THEME_FILL_SOLID) ? e->fill_color : 0xffffff;
    lv_obj_set_pos(s_bar, e->x, e->y);
    lv_obj_set_size(s_bar, e->w, e->h);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(col), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_bar, LV_OPA_30, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(col), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_bar, LV_OPA_90, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(col), LV_PART_KNOB);
    lv_obj_set_style_bg_opa(s_bar, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_radius(s_bar, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_radius(s_bar, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_bar, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_opa(s_bar, video_opa_from_percent(e->opacity), 0);
    theme_brightness(s_bar, e->brightness);
    if (e->opacity <= 0) {
        lv_obj_add_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_clear_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
    }
}

static void apply_grabber_layer(const theme_elem_t *e)
{
    if (!s_grab || !e) {
        return;
    }
    lv_obj_set_pos(s_grab, e->x, e->y);
    lv_obj_set_size(s_grab, e->w, e->h);
    if (s_grab_pill) {
        int pw = e->w * 72 / 140;
        int ph = e->h * 6 / 22;
        if (pw < 8) {
            pw = 8;
        }
        if (pw > e->w) {
            pw = e->w;
        }
        if (ph < 4) {
            ph = 4;
        }
        if (ph > e->h) {
            ph = e->h;
        }
        lv_obj_set_size(s_grab_pill, pw, ph);
        lv_obj_center(s_grab_pill);
        lv_obj_set_style_radius(s_grab_pill, ph / 2, 0);
        if (e->fill_type == THEME_FILL_SOLID) {
            lv_obj_set_style_bg_color(s_grab_pill, lv_color_hex(e->fill_color), 0);
            lv_obj_set_style_bg_opa(s_grab_pill, LV_OPA_COVER, 0);
        } else {
            lv_obj_set_style_bg_color(s_grab_pill, lv_color_white(), 0);
            lv_obj_set_style_bg_opa(s_grab_pill, LV_OPA_40, 0);
        }
    }
    lv_obj_set_style_opa(s_grab, video_opa_from_percent(e->opacity), 0);
    theme_brightness(s_grab, e->brightness);
    if (e->opacity <= 0) {
        lv_obj_add_flag(s_grab, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_grab, LV_OBJ_FLAG_CLICKABLE);
    } else {
        lv_obj_clear_flag(s_grab, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_grab, LV_OBJ_FLAG_CLICKABLE);
    }
}

static void apply_controls_layer(const theme_video_t *vt)
{
    if (!s_ctrl || !vt) {
        return;
    }
    const theme_elem_t *e = &vt->elem[THEME_VIDEO_ELEM_CONTROLS];
    int bs = vt->btn_size;
    int gp = vt->btn_gap;
    if (bs < 32) {
        bs = 32;
    } else if (bs > 140) {
        bs = 140;
    }
    if (gp < 0) {
        gp = 0;
    } else if (gp > 80) {
        gp = 80;
    }
    lv_obj_set_size(s_ctrl, 3 * bs + 2 * gp, bs);
    lv_obj_align(s_ctrl, LV_ALIGN_TOP_LEFT, e->x, e->y);
    for (int i = 0; i < 3; i++) {
        lv_obj_t *b = lv_obj_get_child(s_ctrl, i);
        if (!b) {
            continue;
        }
        lv_obj_set_size(b, bs, bs);
        lv_obj_set_pos(b, i * (bs + gp), 0);
        if (e->fill_type == THEME_FILL_SOLID) {
            lv_obj_set_style_bg_color(b, lv_color_hex(e->fill_color), 0);
            lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        }
        theme_button_apply(b, &e->button, e->brightness);
        lv_obj_t *img = lv_obj_get_child(b, 0);
        if (img) {
            lv_obj_center(img);
        }
    }
    lv_obj_set_style_opa(s_ctrl, video_opa_from_percent(e->opacity), 0);
    theme_brightness(s_ctrl, e->brightness);
}

static void apply_tap_layer(const theme_elem_t *e)
{
    if (!s_tap || !e) {
        return;
    }
    lv_obj_set_pos(s_tap, e->x, e->y);
    lv_obj_set_size(s_tap, e->w, e->h);
}

static void video_custom_event_cb(lv_event_t *e)
{
    theme_action_t action = (theme_action_t)(intptr_t)lv_obj_get_user_data(lv_event_get_target(e));
    switch (action) {
    case THEME_ACTION_HOME:            home_cb(NULL);            break;
    case THEME_ACTION_VIDEO_LIST:      list_cb(NULL);            break;
    case THEME_ACTION_VIDEO_MENU:      menu_open_show();         break;
    case THEME_ACTION_VIDEO_SETTINGS:  menu_set_cb(NULL);        break;
    case THEME_ACTION_VIDEO_FIT:       apply_fit_mode(!s_stretch); break;
    case THEME_ACTION_VIDEO_RES:       cycle_resolution();       break;
    case THEME_ACTION_LOOP_CYCLE:      apply_loop_mode(!s_loop_on); break;
    case THEME_ACTION_VOLUME:          app_open(APP_QUICK);    break;
    case THEME_ACTION_BLUETOOTH:       app_open(APP_BT_AUDIO); break;
    case THEME_ACTION_PREV:            prev_cb(NULL);            break;
    case THEME_ACTION_PLAY_PAUSE:      play_cb(NULL);            break;
    case THEME_ACTION_NEXT:            next_cb(NULL);            break;
    default: break;
    }
}

static void build_custom_layers(void)
{
    const theme_video_t *vt = theme_video_get();
    s_custom_count = 0;
    if (!vt || !s_page) {
        return;
    }
    for (int i = 0; i < vt->custom_count && s_custom_count < THEME_CUSTOM_MAX; i++) {
        const theme_custom_t *c = &vt->custom[i];
        lv_obj_t *o = lv_obj_create(s_page);
        lv_obj_set_pos(o, c->x, c->y);
        lv_obj_set_size(o, c->w, c->h);
        lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_pad_all(o, 0, 0);
        lv_obj_set_style_shadow_width(o, 0, 0);
        lv_obj_set_style_outline_width(o, 0, 0);

        if (c->fill_type == THEME_FILL_SOLID) {
            lv_obj_set_style_bg_color(o, lv_color_hex(c->fill_color), 0);
            lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
        } else {
            lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
        }
        lv_obj_set_style_border_width(o, c->border_width, 0);
        lv_obj_set_style_border_color(o, lv_color_hex(c->border_color), 0);
        lv_obj_set_style_border_opa(o, c->border_width > 0 ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        int radius = 0;
        if (c->shape == THEME_SHAPE_CIRCLE || c->shape == THEME_SHAPE_LINE) {
            radius = LV_RADIUS_CIRCLE;
        } else if (c->shape == THEME_SHAPE_ROUNDED) {
            int lim = (c->w < c->h) ? c->w : c->h;
            radius = c->radius;
            if (radius > lim / 2) {
                radius = lim / 2;
            }
        }
        lv_obj_set_style_radius(o, radius, 0);

        theme_brightness(o, c->brightness);
        bool shown = c->visible && c->opacity > 0;
        if (shown) {
            lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN);
            if (c->opacity < 100) {
                lv_obj_set_style_opa(o, video_opa_from_percent(c->opacity), 0);
            }
            if (c->action != THEME_ACTION_NONE) {
                lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
                lv_obj_add_event_cb(o, video_custom_event_cb, LV_EVENT_CLICKED,
                                    (void *)(intptr_t)c->action);
            } else {
                lv_obj_clear_flag(o, LV_OBJ_FLAG_CLICKABLE);
            }
        } else {
            lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(o, LV_OBJ_FLAG_CLICKABLE);
        }
        s_custom_obj[s_custom_count++] = o;
    }
}

typedef struct {
    lv_obj_t *obj;
    int z;
} video_zitem_t;

static void video_apply_z_order(void)
{
    const theme_video_t *vt = theme_video_get();
    if (!vt || !s_page) {
        return;
    }
    video_zitem_t items[THEME_VIDEO_ELEM_COUNT + THEME_CUSTOM_MAX];
    int n = 0;

#define VADD_Z(object, id) do { \
        lv_obj_t *o_ = (object); \
        if (o_) { items[n].obj = o_; items[n].z = vt->elem[id].z; n++; } \
    } while (0)

    VADD_Z(s_bg_page, THEME_VIDEO_ELEM_BACKGROUND);
    VADD_Z(s_video_area, THEME_VIDEO_ELEM_VIDEO);
    VADD_Z(s_topbar, THEME_VIDEO_ELEM_TOPBAR);
    VADD_Z(s_title, THEME_VIDEO_ELEM_TITLE);
    VADD_Z(s_back_btn, THEME_VIDEO_ELEM_BACK);
    VADD_Z(s_list_btn, THEME_VIDEO_ELEM_LIST);
    VADD_Z(s_set_btn, THEME_VIDEO_ELEM_SETTINGS);
    VADD_Z(s_bottom, THEME_VIDEO_ELEM_BOTTOM);
    VADD_Z(s_bar, THEME_VIDEO_ELEM_SLIDER);
    VADD_Z(s_grab, THEME_VIDEO_ELEM_GRABBER);
    VADD_Z(s_pos_lbl, THEME_VIDEO_ELEM_POS);
    VADD_Z(s_tap, THEME_VIDEO_ELEM_TAP);
    VADD_Z(s_ctrl, THEME_VIDEO_ELEM_CONTROLS);
#undef VADD_Z

    for (int i = 0; i < s_custom_count && i < vt->custom_count; i++) {
        if (s_custom_obj[i]) {
            items[n].obj = s_custom_obj[i];
            items[n].z = vt->custom[i].z;
            n++;
        }
    }
    for (int i = 1; i < n; i++) {
        video_zitem_t key = items[i];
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

static void video_apply_theme(void)
{
    const theme_video_t *vt = theme_video_get();
    if (!vt || !s_page) {
        return;
    }
    apply_panel_layer(s_topbar, &vt->elem[THEME_VIDEO_ELEM_TOPBAR]);
    apply_text_layer(s_title, &vt->elem[THEME_VIDEO_ELEM_TITLE]);
    apply_icon_layer(s_back_btn, &vt->elem[THEME_VIDEO_ELEM_BACK]);
    apply_icon_layer(s_list_btn, &vt->elem[THEME_VIDEO_ELEM_LIST]);
    apply_icon_layer(s_set_btn, &vt->elem[THEME_VIDEO_ELEM_SETTINGS]);
    apply_video_layer(&vt->elem[THEME_VIDEO_ELEM_VIDEO]);
    apply_panel_layer(s_bottom, &vt->elem[THEME_VIDEO_ELEM_BOTTOM]);
    apply_slider_layer(&vt->elem[THEME_VIDEO_ELEM_SLIDER]);
    apply_grabber_layer(&vt->elem[THEME_VIDEO_ELEM_GRABBER]);
    apply_text_layer(s_pos_lbl, &vt->elem[THEME_VIDEO_ELEM_POS]);
    apply_tap_layer(&vt->elem[THEME_VIDEO_ELEM_TAP]);
    apply_controls_layer(vt);
    build_custom_layers();
    video_apply_z_order();
    ESP_LOGI(TAG, "视频主题已应用: %s, 自定义图层 %d, 按钮 %dx%d",
             vt->loaded ? "theme" : "default", vt->custom_count,
             vt->btn_size, vt->btn_gap);
}

static void video_menu_open_from_swipe(void)
{
    if (!s_inited || !s_page) {
        return;
    }
    if (lv_obj_has_flag(s_page, LV_OBJ_FLAG_HIDDEN)) {
        return;
    }
    if (s_list_page && !lv_obj_has_flag(s_list_page, LV_OBJ_FLAG_HIDDEN)) {
        return;
    }
    if (s_set_page && !lv_obj_has_flag(s_set_page, LV_OBJ_FLAG_HIDDEN)) {
        return;
    }
    if (s_msg) {
        return;
    }
    if (!s_menu || !lv_obj_has_flag(s_menu, LV_OBJ_FLAG_HIDDEN)) {
        return;
    }
    menu_open_show();
}

static void build_menu(void)
{
    s_menu = theme_menu_create(MENU_VIDEO, menu_close_cb);
    const char *const fits[] = {"fit0", "fit1"};
    const char *const loops[] = {"loop0", "loop1"};
    const char *const res[] = {"res0", "res1", "res2", "res3"};
    for (int i = 0; i < 2; i++) {
        s_fit_btns[i] = theme_menu_bind(s_menu, fits[i], fit_opt_cb, i);
        s_loop_btns[i] = theme_menu_bind(s_menu, loops[i], loop_opt_cb, i);
    }
    for (int i = 0; i < 4; i++)
        s_res_btns[i] = theme_menu_bind(s_menu, res[i], res_opt_cb, i);
    update_menu_highlights();
    lv_obj_add_flag(s_menu, LV_OBJ_FLAG_HIDDEN);
}

static void build_list_page(void)
{
    s_list_page = lv_obj_create(lv_scr_act());
    lv_obj_set_size(s_list_page, 460, 460);
    lv_obj_set_pos(s_list_page, 0, 0);
    lv_obj_set_style_bg_color(s_list_page, C_BG, 0);
    lv_obj_set_style_border_width(s_list_page, 0, 0);
    lv_obj_set_style_radius(s_list_page, 0, 0);
    lv_obj_set_style_pad_all(s_list_page, 0, 0);
    lv_obj_clear_flag(s_list_page, LV_OBJ_FLAG_SCROLLABLE);

    s_bg_list = mk_video_bg(s_list_page);
    mk_video_topbar(s_list_page);

    lv_obj_t *title = lv_label_create(s_list_page);
    s_list_title = title;
    lv_label_set_text(title, "视频列表");
    lv_obj_set_style_text_color(title, lv_color_white(), 0);
    lv_obj_set_pos(title, 56, 8);

    mk_icon_btn(s_list_page, &mi_back, 10, 2, 36, list_close_cb,
                lv_color_hex(0x2f4c7a), LV_OPA_70);

    s_list = lv_obj_create(s_list_page);
    lv_obj_set_size(s_list, 452, 400);
    lv_obj_align(s_list, LV_ALIGN_TOP_MID, 0, 46);
    // Fully cover the even-aligned scroll viewport. LVGL can skip the wallpaper
    // and all underlying pages for both DMA blocks of a scrolling frame.
    lv_obj_set_style_bg_color(s_list, C_BG, 0);
    lv_obj_set_style_bg_opa(s_list, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_list, 0, 0);
    lv_obj_set_style_pad_all(s_list, 4, 0);
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);
    lv_obj_add_event_cb(s_list, list_scroll_cb, LV_EVENT_SCROLL_BEGIN, NULL);
    lv_obj_add_event_cb(s_list, list_scroll_cb, LV_EVENT_SCROLL, NULL);
    lv_obj_add_event_cb(s_list, list_scroll_cb, LV_EVENT_SCROLL_END, NULL);
    lv_obj_clear_flag(s_list, LV_OBJ_FLAG_SCROLL_ELASTIC | LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_set_style_radius(s_list, 0, 0);
    lv_obj_set_scrollbar_mode(s_list, LV_SCROLLBAR_MODE_OFF);

    media_rows_init(&s_rows, s_list, bind_movie, list_row_cb, list_row_cb, C_BTN, C_ACCENT, lv_color_white(), &cjk_font_24);
    set_cjk(s_list_page);
    lv_obj_add_flag(s_list_page, LV_OBJ_FLAG_HIDDEN);
}

static void build_page(void)
{
    s_page = lv_obj_create(lv_scr_act());
    lv_obj_set_size(s_page, 460, 460);
    lv_obj_set_pos(s_page, 0, 0);
    lv_obj_set_style_bg_color(s_page, C_BG, 0);
    lv_obj_set_style_border_width(s_page, 0, 0);
    lv_obj_set_style_radius(s_page, 0, 0);
    lv_obj_set_style_pad_all(s_page, 0, 0);
    lv_obj_clear_flag(s_page, LV_OBJ_FLAG_SCROLLABLE);

    s_bg_page = mk_video_bg(s_page);
    s_topbar = mk_video_topbar(s_page);

    /* 顶栏：与音乐页一致的圆形返回/列表/设置图标；标题显示当前视频名。
     * 这些元素在 v5 视频主题中都是独立可编辑图层（位置/尺寸/颜色/Z）。 */
    s_title = lv_label_create(s_page);
    lv_label_set_text(s_title, "视频");
    lv_obj_set_style_text_color(s_title, lv_color_white(), 0);
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_DOT);
    lv_obj_set_width(s_title, 300);
    lv_obj_set_pos(s_title, 54, 8);

    s_back_btn = mk_icon_btn(s_page, &mi_back, 10, 2, 36, home_cb,
                             lv_color_hex(0x253b5c), LV_OPA_COVER);
    s_list_btn = mk_icon_btn(s_page, &mi_doc, 370, 2, 36, list_cb,
                             lv_color_white(), LV_OPA_TRANSP);
    s_set_btn = mk_icon_btn(s_page, &mi_note, 414, 2, 36, menu_set_cb,
                            lv_color_white(), LV_OPA_TRANSP);

    /* 视频区：圆角卡片，露出上方/下方夜景壁纸与玻璃面板。 */
    s_video_area = lv_obj_create(s_page);
    lv_obj_set_size(s_video_area, VIDEO_AREA_W, VIDEO_AREA_H);
    lv_obj_set_pos(s_video_area, 0, 40);
    lv_obj_set_style_bg_color(s_video_area, lv_color_black(), 0);
    lv_obj_set_style_border_width(s_video_area, 0, 0);
    lv_obj_set_style_radius(s_video_area, 18, 0);
    lv_obj_set_style_clip_corner(s_video_area, true, 0);
    lv_obj_set_style_pad_all(s_video_area, 0, 0);
    lv_obj_clear_flag(s_video_area, LV_OBJ_FLAG_SCROLLABLE);

    s_img = lv_img_create(s_video_area);
    lv_obj_center(s_img);
    lv_obj_add_flag(s_img, LV_OBJ_FLAG_HIDDEN);

    s_info_lbl = lv_label_create(s_video_area);
    lv_label_set_text(s_info_lbl, "");
    lv_obj_set_style_text_color(s_info_lbl, lv_color_white(), 0);
    lv_obj_set_style_bg_color(s_info_lbl, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_info_lbl, LV_OPA_50, 0);
    lv_obj_set_style_radius(s_info_lbl, 10, 0);
    lv_obj_set_style_pad_all(s_info_lbl, 6, 0);
    lv_obj_align(s_info_lbl, LV_ALIGN_BOTTOM_LEFT, 12, -10);
    lv_obj_add_flag(s_info_lbl, LV_OBJ_FLAG_HIDDEN);

    /* 底部玻璃面板：承载进度条、时间与上拉手柄；v5 中独立可编辑。 */
    s_bottom = lv_obj_create(s_page);
    lv_obj_set_size(s_bottom, 460, 80);
    lv_obj_set_pos(s_bottom, 0, 380);
    lv_obj_set_style_bg_color(s_bottom, C_BG, 0);
    lv_obj_set_style_bg_opa(s_bottom, LV_OPA_50, 0);
    lv_obj_set_style_border_width(s_bottom, 1, 0);
    lv_obj_set_style_border_color(s_bottom, lv_color_white(), 0);
    lv_obj_set_style_border_opa(s_bottom, LV_OPA_10, 0);
    lv_obj_set_style_radius(s_bottom, 22, 0);
    lv_obj_set_style_shadow_width(s_bottom, 0, 0);
    lv_obj_set_style_pad_all(s_bottom, 0, 0);
    lv_obj_clear_flag(s_bottom, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(s_bottom, LV_OBJ_FLAG_CLICKABLE);

    /* 白色细进度条与时间。 */
    s_bar = lv_slider_create(s_page);
    lv_obj_set_size(s_bar, 444, 16);
    lv_obj_set_pos(s_bar, 8, 386);
    lv_slider_set_range(s_bar, 0, 1000);
    lv_slider_set_value(s_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_bar, lv_color_white(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_bar, LV_OPA_30, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_bar, lv_color_white(), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_bar, LV_OPA_90, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_bar, lv_color_white(), LV_PART_KNOB);
    lv_obj_set_style_bg_opa(s_bar, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_radius(s_bar, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_radius(s_bar, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_bar, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_add_event_cb(s_bar, seek_bar_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_bar, seek_bar_cb, LV_EVENT_PRESS_LOST, NULL);
    lv_obj_add_event_cb(s_bar, seek_bar_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(s_bar, seek_bar_cb, LV_EVENT_RELEASED, NULL);

    s_pos_lbl = lv_label_create(s_page);
    lv_label_set_text(s_pos_lbl, "00:00/--:--");
    lv_obj_set_style_text_color(s_pos_lbl, lv_color_white(), 0);
    lv_obj_set_pos(s_pos_lbl, 16, 406);

    /* 底部上拉提示条（点击或上滑呼出菜单）；v5 中位置/尺寸/可见性可编辑。 */
    s_grab = lv_obj_create(s_page);
    lv_obj_set_size(s_grab, 140, 22);
    lv_obj_set_pos(s_grab, 160, 438);
    lv_obj_set_style_bg_opa(s_grab, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_grab, 0, 0);
    lv_obj_set_style_pad_all(s_grab, 0, 0);
    lv_obj_set_style_radius(s_grab, 0, 0);
    lv_obj_clear_flag(s_grab, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_grab, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_grab, menu_grab_cb, LV_EVENT_CLICKED, NULL);
    s_grab_pill = lv_obj_create(s_grab);
    lv_obj_set_size(s_grab_pill, 72, 6);
    lv_obj_center(s_grab_pill);
    lv_obj_set_style_bg_color(s_grab_pill, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(s_grab_pill, LV_OPA_40, 0);
    lv_obj_set_style_border_width(s_grab_pill, 0, 0);
    lv_obj_set_style_radius(s_grab_pill, 3, 0);
    lv_obj_clear_flag(s_grab_pill, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(s_grab_pill, LV_OBJ_FLAG_SCROLLABLE);

    set_cjk(s_page);
    lv_obj_set_style_text_font(s_pos_lbl, &lv_font_montserrat_16, 0);

    build_list_page();
    build_settings_page();
    build_menu();
    build_tap_area();
    build_controls();
    lv_async_call(control_icons_ready, NULL);
    lv_obj_add_flag(s_page, LV_OBJ_FLAG_HIDDEN);
}

void video_ui_init(void)
{
    if (s_inited) {
        return;
    }
    theme_init();
    history_decode(&s_history, appcfg_get_str("video_history", ""));
    limit_load();
    video_player_set_stretch(s_stretch);
    video_player_init();
    s_files = video_player_files(&s_file_cnt);
    build_page();
    video_apply_theme();
    s_timer = lv_timer_create(video_tick, 30, NULL);
    s_ctrl_timer = lv_timer_create(ctrl_timer_cb, 50, NULL);
    /* 视频页初始隐藏，且切走后视频会停止，定时器无需后台运行 */
    lv_timer_pause(s_timer);
    lv_timer_pause(s_ctrl_timer);
    s_inited = true;
    ESP_LOGI(TAG, "视频界面已创建，共 %d 个视频（上限 %luP，画面=%s，循环=%s）",
             s_file_cnt, (unsigned long)s_limit_h, s_stretch ? "铺满" : "适应",
             s_loop_on ? "开" : "关");
}

int video_ui_rescan(void)
{
    if (!s_inited || s_playing) return -1;
    s_cur = -1;
    video_player_scan();
    s_files = video_player_files(&s_file_cnt);
    list_sync();
    lv_obj_scroll_to_y(s_list, 0, LV_ANIM_OFF);
    return video_player_scan_incomplete() ? -1 : s_file_cnt;
}

void video_ui_show(void)
{
    if (!s_inited) {
        return;
    }
    video_bg_load();
    if (s_file_cnt == 0) {
        s_file_cnt = video_player_scan();
    }
    s_files = video_player_files(&s_file_cnt);
    lv_obj_clear_flag(s_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_page);
    ctrl_hide();
    if (s_timer) {
        lv_timer_resume(s_timer);
    }
    if (s_ctrl_timer) {
        lv_timer_resume(s_ctrl_timer);
    }
    settings_set_pullup_cb(video_menu_open_from_swipe);
    update_bt_label();
    update_menu_highlights();
    if (s_file_cnt == 0) {
        show_msg(video_player_scan_incomplete() ? "视频扫描失败，请检查 TF 卡和可用内存" : "TF 卡上没有找到 AVI 或 MP4 视频");
    } else if (s_cur < 0) {
        list_sync();
        lv_obj_clear_flag(s_list_page, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_list_page);
    }
    ESP_LOGI(TAG, "视频页显示，%d 个视频", s_file_cnt);
}

void video_ui_hide(void)
{
    checkpoint();
    if (s_playing) appcfg_flush();
    s_cur = -1;
    s_playing = false;
    ctrl_hide();
    if (s_timer) {
        lv_timer_pause(s_timer);
    }
    if (s_ctrl_timer) {
        lv_timer_pause(s_ctrl_timer);
    }
    settings_set_pullup_cb(NULL);
    video_player_stop();
    if (s_page) {
        lv_obj_add_flag(s_page, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_list_page) {
        lv_obj_add_flag(s_list_page, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_set_page) {
        lv_obj_add_flag(s_set_page, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_menu) {
        lv_obj_add_flag(s_menu, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_img) {
        lv_obj_add_flag(s_img, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_msg) {
        lv_obj_del(s_msg);
        s_msg = NULL;
    }
    /* 等解码任务停止后释放三块视频帧缓冲，切到音乐等其他应用时不常驻 */
    video_player_release_frame_buffers();
    video_bg_clear_images();
    if (s_video_bg_buf) {
        lv_img_cache_invalidate_src(&s_video_bg_dsc);
        music_cover_free(s_video_bg_buf);
        s_video_bg_buf = NULL;
        s_video_bg_dsc = (lv_img_dsc_t){0};
    }
    s_video_bg_loaded = false;
}

void video_ui_stop_playback(void)
{
    checkpoint();
    if (s_playing) appcfg_flush();
    s_cur = -1;
    s_playing = false;
    video_player_stop();
    if (s_img) {
        lv_obj_add_flag(s_img, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_info_lbl) {
        lv_obj_add_flag(s_info_lbl, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_bar) {
        lv_slider_set_value(s_bar, 0, LV_ANIM_OFF);
    }
    video_player_release_frame_buffers();
    ESP_LOGI(TAG, "视频已停止（互斥）");
}
