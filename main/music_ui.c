/*
 * 音乐播放界面：封面、歌曲信息、歌词同步、进度、控制按钮、播放列表
 */

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

#include "esp_log.h"
#include "esp_heap_caps.h"
#include "lvgl.h"

#include "music_ui.h"
#include "media_rows.h"
#include "video_ui.h"
#include "music_player.h"
#include "music_meta.h"
#include "music_cover.h"
#include "theme_ui.h"
#include "music_bt.h"
#include "bt_pause.h"
#include "app_router.h"
static bt_pause_t s_bt_pause;
#include "settings.h"
#include "home.h"
#include "appcfg.h"
#include "esp_random.h"
#include "music_icons.h"

static const char *TAG = "music_ui";

LV_FONT_DECLARE(cjk_font_24);
LV_FONT_DECLARE(cjk_font_32);

#define C_BG      lv_color_hex(0x0d1117)
#define C_BAR     lv_color_hex(0x141a22)
#define C_BTN     lv_color_hex(0x21262d)
#define C_ACCENT  lv_color_hex(0x2f81f7)
#define C_TEXT    lv_color_hex(0xe6edf3)
#define C_MUTED   lv_color_hex(0x8b949e)
#define C_GREEN   lv_color_hex(0x238636)

#define COVER_MAX 190
#define LYRIC_MAX_LINES 12
#define LYRIC_LINE_GAP 4

static lv_obj_t *s_page = NULL;
static lv_obj_t *s_cover_box = NULL;
static lv_obj_t *s_cover = NULL;
static lv_obj_t *s_cover_ph = NULL;
static lv_obj_t *s_title = NULL;
static lv_obj_t *s_artist = NULL;
static lv_obj_t *s_album = NULL;
static lv_obj_t *s_lyric_box = NULL;
static lv_obj_t *s_lyric_lbl[LYRIC_MAX_LINES];
static lv_obj_t *s_lyric_plain = NULL;
static int s_lyric_box_w = 0;
static int s_lyric_box_h = 0;
static lv_obj_t *s_bar = NULL;
static lv_obj_t *s_pos = NULL;
static lv_obj_t *s_dur = NULL;
static lv_obj_t *s_bt_lbl = NULL;
static lv_obj_t *s_play_img = NULL;
static lv_img_dsc_t s_control_icons[THEME_ICON_COUNT];
static lv_obj_t *s_loop_img = NULL;
static lv_obj_t *s_lyric_empty = NULL;
static lv_obj_t *s_set_bt_lbl = NULL;
static lv_obj_t *s_top_list_btn = NULL;
static lv_obj_t *s_top_set_btn = NULL;
static lv_obj_t *s_dock_list_btn = NULL;
static lv_obj_t *s_dock_loop_btn = NULL;
static lv_obj_t *s_dock_vol_btn = NULL;
static lv_obj_t *s_dock_out_btn = NULL;
static lv_obj_t *s_vol_page = NULL;
static lv_obj_t *s_vol_slider = NULL;
static lv_obj_t *s_vol_value = NULL;
static lv_obj_t *s_pl_page = NULL;
static lv_obj_t *s_pl_list = NULL;
static lv_timer_t *s_timer = NULL;

static const music_file_t *s_files = NULL;   /* 指向播放器内部列表（PSRAM） */
static int s_file_cnt = 0;
static int s_cur = -1;

static music_meta_t s_meta;
static music_lyrics_t s_lyrics;
static char *s_lyric_plain_buf = NULL;
static uint8_t *s_cover_buf = NULL;
static lv_img_dsc_t s_cover_dsc;
static lv_obj_t *s_top_bar;
static lv_obj_t *s_top_title = NULL;
static lv_obj_t *s_home_btn = NULL;
static lv_obj_t *s_grab = NULL;
static lv_obj_t *s_tap = NULL;
static lv_obj_t *s_bg_img = NULL;
static lv_img_dsc_t s_bg_dsc;
static uint8_t *s_bg_buf = NULL;
static int s_cover_target = COVER_MAX;
static float s_cover_blur = 0.0f;
static int s_last_line = -2;
static bool s_active = false;
static bool s_inited = false;
static bool s_visible = false;      /* 音乐页是否在前台，隐藏时不刷新界面 */
static int s_loop_mode = 0;      /* 0=列表循环 1=单曲循环 2=随机播放 */
static uint32_t s_resume_ms = 0;
static bool s_have_resume = false;
static bool s_dragging = false;
static bool s_drag_resume = false;
static bool s_ignore_release = false;
static lv_obj_t *s_ctrl = NULL;
static uint32_t s_tap_last_ms = 0;
#define CTRL_TAP_WINDOW_MS  300
static uint32_t s_last_saved_pos = 0;
static lv_obj_t *s_set_page = NULL;
static lv_obj_t *s_menu = NULL;
static lv_obj_t *s_loop_btns[3] = {NULL, NULL, NULL};
static lv_obj_t *s_custom_obj[THEME_CUSTOM_MAX];
static int s_custom_count = 0;

void music_ui_play_index(int idx);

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
    lv_obj_set_style_radius(b, 10, 0);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, txt);
    lv_obj_center(l);
    return b;
}

static void fmt_time(char *buf, size_t n, uint32_t ms)
{
    uint32_t sec = ms / 1000;
    snprintf(buf, n, "%02u:%02u", (unsigned)(sec / 60), (unsigned)(sec % 60));
}

/* ---------------- 封面 ---------------- */
static void cover_clear(void)
{
    if (s_cover_buf) {
        music_cover_free(s_cover_buf);
        s_cover_buf = NULL;
    }
    if (s_cover) {
        lv_obj_add_flag(s_cover, LV_OBJ_FLAG_HIDDEN);
        lv_img_set_zoom(s_cover, 256);
    }
    if (s_cover_ph) {
        lv_obj_clear_flag(s_cover_ph, LV_OBJ_FLAG_HIDDEN);
    }
    /* PNG 封面会临时落盘到 config/.cover.png，不再使用时立即删除 */
    remove("/sdcard/config/.cover.png");
    lv_img_cache_invalidate_src(NULL);
}

static bool png_dims(const uint8_t *d, size_t n, uint32_t *w, uint32_t *h)
{
    if (!d || n < 24 || memcmp(d, "\x89PNG\r\n\x1a\n", 8) != 0) {
        return false;
    }
    *w = ((uint32_t)d[16] << 24) | ((uint32_t)d[17] << 16) | ((uint32_t)d[18] << 8) | d[19];
    *h = ((uint32_t)d[20] << 24) | ((uint32_t)d[21] << 16) | ((uint32_t)d[22] << 8) | d[23];
    return *w > 0 && *h > 0;
}

static void cover_show_meta(void)
{
    cover_clear();
    /* 页面隐藏时（如后台切歌）只保留元数据，不解码大封面色块 */
    if (!s_visible) {
        return;
    }
    if (!s_meta.cover || s_meta.cover_len == 0) {
        return;
    }
    if (s_meta.cover_type == MUSIC_COVER_JPEG) {
        uint32_t w = 0, h = 0;
        uint8_t *rgb = music_cover_decode_jpeg(s_meta.cover, s_meta.cover_len, &w, &h);
        if (!rgb) {
            ESP_LOGW(TAG, "封面 JPEG 解码失败");
            return;
        }
        ESP_LOGI(TAG, "封面 JPEG 解码 %lux%lu", (unsigned long)w, (unsigned long)h);
        uint32_t sw = 0, sh = 0;
        uint8_t *scaled = music_cover_scale_fit(rgb, w, h,
                                                (uint32_t)s_cover_target, (uint32_t)s_cover_target,
                                                true, &sw, &sh);
        if (scaled) {
            music_cover_free(rgb);
            s_cover_buf = scaled;
            w = sw;
            h = sh;
        } else {
            s_cover_buf = rgb;
        }
        if (w > (uint32_t)s_cover_target || h > (uint32_t)s_cover_target) {
            /* 缩放失败：避免超大图破坏布局 */
            cover_clear();
            return;
        }
        if (s_cover_blur > 0.5f) {
            uint32_t radius = (uint32_t)(s_cover_blur + 0.5f);
            if (!music_cover_blur_inplace(s_cover_buf, w, h, radius)) {
                ESP_LOGW(TAG, "封面模糊分配失败");
            }
        }
        memset(&s_cover_dsc, 0, sizeof(s_cover_dsc));
        s_cover_dsc.header.always_zero = 0;
        s_cover_dsc.header.cf = LV_IMG_CF_TRUE_COLOR;
        s_cover_dsc.header.w = w;
        s_cover_dsc.header.h = h;
        s_cover_dsc.data_size = w * h * 2;
        s_cover_dsc.data = s_cover_buf;
        lv_obj_clear_flag(s_cover, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_cover_ph, LV_OBJ_FLAG_HIDDEN);
        lv_img_set_zoom(s_cover, 256);
        lv_obj_set_size(s_cover, w, h);
        lv_img_set_src(s_cover, &s_cover_dsc);
        lv_obj_center(s_cover);
    } else if (s_meta.cover_type == MUSIC_COVER_PNG) {
        mkdir("/sdcard/config", 0777);
        FILE *f = fopen("/sdcard/config/.cover.png", "wb");
        if (!f) {
            return;
        }
        fwrite(s_meta.cover, 1, s_meta.cover_len, f);
        fclose(f);
        uint32_t w = 0, h = 0;
        if (!png_dims(s_meta.cover, s_meta.cover_len, &w, &h)) {
            return;
        }
        uint32_t zw = (uint32_t)((uint64_t)s_cover_target * 256 / w);
        uint32_t zh = (uint32_t)((uint64_t)s_cover_target * 256 / h);
        uint32_t z = (zw < zh) ? zw : zh;
        if (z > 256) {
            z = 256;
        }
        lv_obj_clear_flag(s_cover, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_cover_ph, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_size(s_cover, s_cover_target, s_cover_target);
        lv_img_set_zoom(s_cover, (uint16_t)z);
        lv_img_set_src(s_cover, "S:/sdcard/config/.cover.png");
        lv_obj_center(s_cover);
    }
}

/* ---------------- 歌词 ---------------- */
static void lyrics_clear(void)
{
    music_lyrics_free(&s_lyrics);
    if (s_lyric_plain_buf) {
        free(s_lyric_plain_buf);
        s_lyric_plain_buf = NULL;
    }
    for (int i = 0; i < LYRIC_MAX_LINES; i++) {
        if (s_lyric_lbl[i]) {
            lv_label_set_text(s_lyric_lbl[i], "");
            lv_obj_add_flag(s_lyric_lbl[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (s_lyric_plain) {
        lv_obj_add_flag(s_lyric_plain, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(s_lyric_plain, "");
    }
    s_last_line = -2;
    if (s_lyric_empty) {
        lv_obj_clear_flag(s_lyric_empty, LV_OBJ_FLAG_HIDDEN);
    }
}

static void lyrics_show_plain(void)
{
    size_t total = 1;
    for (int i = 0; i < s_lyrics.count; i++) {
        total += strlen(s_lyrics.lines[i].text) + 1;
    }
    if (total > 64 * 1024) {
        total = 64 * 1024;
    }
    s_lyric_plain_buf = heap_caps_malloc(total, MALLOC_CAP_SPIRAM);
    if (!s_lyric_plain_buf) {
        s_lyric_plain_buf = malloc(total);
    }
    if (!s_lyric_plain_buf) {
        return;
    }
    s_lyric_plain_buf[0] = 0;
    size_t off = 0;
    for (int i = 0; i < s_lyrics.count && off + 1 < total; i++) {
        const char *t = s_lyrics.lines[i].text;
        size_t l = strlen(t);
        if (off + l + 2 >= total) {
            break;
        }
        memcpy(s_lyric_plain_buf + off, t, l);
        off += l;
        s_lyric_plain_buf[off++] = '\n';
    }
    s_lyric_plain_buf[off] = 0;

    for (int i = 0; i < LYRIC_MAX_LINES; i++) {
        lv_obj_add_flag(s_lyric_lbl[i], LV_OBJ_FLAG_HIDDEN);
    }
    if (s_lyric_empty) {
        lv_obj_add_flag(s_lyric_empty, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_clear_flag(s_lyric_plain, LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(s_lyric_plain, s_lyric_plain_buf);
}

/*
 * 按当前歌词行的折行高度重新排版。12 个标签是候选池：
 * 每行先用实际宽度测量视觉高度，再挑选能完整放入歌词区且包含当前行的
 * 最大连续区间，整体垂直居中。长歌词自动折成多行，不再用省略号裁切。
 */
static void lyrics_reflow(int cur)
{
    if (!s_lyric_lbl[0] || !s_lyric_box || !s_lyrics.count || !s_lyrics.timed) {
        return;
    }
    int h = s_lyric_box_h;
    int w = s_lyric_box_w - 8;
    if (w < 20) {
        w = s_lyric_box_w;
    }
    if (h <= 0 || w <= 0) {
        return;
    }
    if (s_lyric_empty) {
        lv_obj_add_flag(s_lyric_empty, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_lyric_plain) {
        lv_obj_add_flag(s_lyric_plain, LV_OBJ_FLAG_HIDDEN);
    }

    int count = s_lyrics.count;
    int focus = cur;
    if (focus < 0) {
        focus = 0;
    }
    if (focus >= count) {
        focus = count - 1;
    }
    int base = focus - (LYRIC_MAX_LINES / 2);
    if (base < 0) {
        base = 0;
    }
    int max_base = count - LYRIC_MAX_LINES;
    if (max_base < 0) {
        max_base = 0;
    }
    if (base > max_base) {
        base = max_base;
    }
    int cand = count - base;
    if (cand > LYRIC_MAX_LINES) {
        cand = LYRIC_MAX_LINES;
    }
    int cur_label = -1;
    if (cur >= base && cur < base + cand) {
        cur_label = cur - base;
    }

    for (int i = 0; i < LYRIC_MAX_LINES; i++) {
        lv_obj_t *lbl = s_lyric_lbl[i];
        if (!lbl) {
            continue;
        }
        lv_obj_set_width(lbl, w);
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_font(lbl, &cjk_font_24, 0);
        lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
        if (i < cand) {
            const char *txt = s_lyrics.lines[base + i].text;
            if (strcmp(lv_label_get_text(lbl), txt) != 0) {
                lv_label_set_text(lbl, txt);
            }
            lv_obj_clear_flag(lbl, LV_OBJ_FLAG_HIDDEN);
        } else {
            if (lv_label_get_text(lbl)[0] != 0) {
                lv_label_set_text(lbl, "");
            }
            lv_obj_add_flag(lbl, LV_OBJ_FLAG_HIDDEN);
        }
    }
    /* 折行高度需要候选标签全部显示后让 LVGL 重新计算。 */
    lv_obj_update_layout(s_lyric_box);

    int heights[LYRIC_MAX_LINES];
    for (int i = 0; i < LYRIC_MAX_LINES; i++) {
        heights[i] = 0;
    }
    for (int i = 0; i < cand; i++) {
        int h_i = lv_obj_get_height(s_lyric_lbl[i]);
        if (h_i < 1) {
            h_i = 1;
        }
        heights[i] = h_i;
    }

    int best_s = 0;
    int best_e = -1;
    int best_total = 0;
    int best_off = 0;
    if (cur_label < 0) {
        /* 当前时间在第一句之前：从第一句开始显示，不提前高亮。 */
        int total = 0;
        for (int e = 0; e < cand; e++) {
            int add = heights[e] + (e > 0 ? LYRIC_LINE_GAP : 0);
            if (total + add > h) {
                break;
            }
            total += add;
            best_e = e;
        }
        if (best_e < 0) {
            best_e = 0;
            best_total = heights[0];
        } else {
            best_total = total;
        }
    } else {
        for (int s = 0; s <= cur_label; s++) {
            int total = 0;
            for (int e = s; e < cand; e++) {
                total += heights[e] + (e > s ? LYRIC_LINE_GAP : 0);
                if (e < cur_label) {
                    continue;
                }
                if (total > h) {
                    break;
                }
                int above = 0;
                for (int k = s; k < cur_label; k++) {
                    above += heights[k] + LYRIC_LINE_GAP;
                }
                int top = (h - total) / 2;
                int cur_center = top + above + heights[cur_label] / 2;
                int off = cur_center - h / 2;
                if (off < 0) {
                    off = -off;
                }
                if (best_e < 0 || total > best_total ||
                    (total == best_total && off < best_off)) {
                    best_s = s;
                    best_e = e;
                    best_total = total;
                    best_off = off;
                }
            }
        }
        if (best_e < 0) {
            /* 单行折行后仍高于歌词区时保留当前行，超出部分被歌词区裁剪。 */
            best_s = cur_label;
            best_e = cur_label;
            best_total = heights[cur_label];
        }
    }
    if (best_e < 0) {
        return;
    }

    int top = (h - best_total) / 2;
    if (top < 0) {
        top = 0;
    }
    int y = top;
    for (int i = 0; i < LYRIC_MAX_LINES; i++) {
        lv_obj_t *lbl = s_lyric_lbl[i];
        if (!lbl) {
            continue;
        }
        if (i >= cand || i < best_s || i > best_e) {
            lv_obj_add_flag(lbl, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_set_pos(lbl, 4, y);
        lv_obj_clear_flag(lbl, LV_OBJ_FLAG_HIDDEN);
        bool active = (cur >= 0 && base + i == cur);
        lv_obj_set_style_text_color(lbl, lv_color_white(), 0);
        lv_obj_set_style_text_opa(lbl, active ? LV_OPA_COVER : LV_OPA_60, 0);
        y += heights[i] + LYRIC_LINE_GAP;
    }
}

static void lyrics_update(uint32_t pos_ms)
{
    if (!s_lyrics.count || !s_lyrics.timed) {
        return;
    }
    if (s_lyric_empty) {
        lv_obj_add_flag(s_lyric_empty, LV_OBJ_FLAG_HIDDEN);
    }
    int cur = music_lyrics_line_at(&s_lyrics, pos_ms);
    if (cur == s_last_line) {
        return;
    }
    s_last_line = cur;
    lyrics_reflow(cur);
}

/* Fit the lyric rows into the (possibly themed) lyric box. */
static void lyrics_apply_layout(int box_w, int box_h)
{
    if (!s_lyric_lbl[0] || box_w <= 0 || box_h <= 0) {
        return;
    }
    s_lyric_box_w = box_w;
    s_lyric_box_h = box_h;
    int w = box_w - 8;
    if (w < 20) {
        w = box_w;
    }
    for (int i = 0; i < LYRIC_MAX_LINES; i++) {
        lv_obj_t *lbl = s_lyric_lbl[i];
        if (!lbl) {
            continue;
        }
        lv_obj_set_width(lbl, w);
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_font(lbl, &cjk_font_24, 0);
        lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
    }
    if (s_lyric_plain) {
        lv_obj_set_size(s_lyric_plain, w, (box_h > 4) ? box_h - 4 : box_h);
        lv_obj_set_style_text_font(s_lyric_plain, &cjk_font_24, 0);
        lv_obj_set_style_text_align(s_lyric_plain, LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_set_pos(s_lyric_plain, 4, 0);
    }
    if (s_lyric_empty) {
        lv_obj_set_width(s_lyric_empty, w);
        lv_obj_set_style_text_align(s_lyric_empty, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(s_lyric_empty);
    }
    if (s_lyrics.count && s_lyrics.timed && s_last_line != -2) {
        lyrics_reflow(s_last_line);
    }
}

/* ---------------- 播放控制 ---------------- */
static void show_resume_progress(void)
{
    if (s_cur < 0 || !s_have_resume) {
        return;
    }
    if (s_pos) {
        char b[16];
        fmt_time(b, sizeof(b), s_resume_ms);
        lv_label_set_text(s_pos, b);
    }
    uint32_t dur = s_meta.duration_ms;
    if (s_dur) {
        char b[16];
        if (dur > 0) {
            fmt_time(b, sizeof(b), dur);
        } else {
            snprintf(b, sizeof(b), "--:--");
        }
        lv_label_set_text(s_dur, b);
    }
    if (s_bar && dur > 0) {
        lv_slider_set_value(s_bar, (int32_t)((uint64_t)s_resume_ms * 1000 / dur), LV_ANIM_OFF);
    }
}

static void update_play_label(void)
{
    if (!s_play_img) {
        return;
    }
    bool playing = s_active && !music_player_is_paused();
    int slot = playing ? THEME_ICON_PAUSE : THEME_ICON_PLAY;
    if (!s_active && s_cur >= 0 && s_control_icons[THEME_ICON_REPLAY].data)
        slot = THEME_ICON_REPLAY;
    const lv_img_dsc_t *src = s_control_icons[slot].data ? &s_control_icons[slot] :
                              playing ? &mi_pause : &mi_play;
    if (lv_img_get_src(s_play_img) != (const void *)src) {
        lv_img_set_src(s_play_img, src);
    }
}

static void update_bt_label(void)
{
    char buf[64];
    bool conn = music_bt_connected();
    snprintf(buf, sizeof(buf), "蓝牙: %s", music_bt_state_str());
    /* LVGL 的 lv_label_set_text 每次都会先使能区域失效，重复刷新会放大开销 */
    if (s_bt_lbl && strcmp(lv_label_get_text(s_bt_lbl), buf) != 0) {
        lv_label_set_text(s_bt_lbl, buf);
    }
    if (s_set_bt_lbl && strcmp(lv_label_get_text(s_set_bt_lbl), buf) != 0) {
        lv_label_set_text(s_set_bt_lbl, buf);
    }
    static int8_t last_conn = -1;
    if (last_conn != (int8_t)conn) {
        if (s_bt_lbl) {
            lv_obj_set_style_text_color(s_bt_lbl, conn ? C_ACCENT : C_MUTED, 0);
        }
        if (s_set_bt_lbl) {
            lv_obj_set_style_text_color(s_set_bt_lbl, conn ? C_ACCENT : C_MUTED, 0);
        }
        last_conn = (int8_t)conn;
    }
}

static void playlist_show(void)
{
    if (!s_pl_page) {
        return;
    }
    lv_obj_clear_flag(s_pl_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_pl_page);
}

static void playlist_row_cb(lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_target(e);
    int idx = (int)(intptr_t)lv_obj_get_user_data(b);
    if (idx >= 0 && idx < s_file_cnt) {
        music_ui_play_index(idx);
    }
    lv_obj_add_flag(s_pl_page, LV_OBJ_FLAG_HIDDEN);
}

static void playlist_close_cb(lv_event_t *e)
{
    (void)e;
    if (s_pl_page) {
        lv_obj_add_flag(s_pl_page, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_set_page) {
        lv_obj_add_flag(s_set_page, LV_OBJ_FLAG_HIDDEN);
    }
}

static media_rows_t s_rows;
static lv_obj_t *s_playlist_title;

static void bind_song(lv_obj_t *label, int i)
{
    const char *path = s_files[i].path;
    const char *name = strrchr(path, '/');
    lv_label_set_text(label, name ? name+1 : path);
}

static void playlist_rebuild(void)
{
    if (!s_pl_list) return;
    lv_label_set_text_fmt(s_playlist_title, "播放列表 %d%s", s_file_cnt,
                          music_player_scan_incomplete() ? " (部分)" : "");
    media_rows_refresh(&s_rows, s_file_cnt, true);
}

static void show_track_meta(int idx)
{
    s_cur = idx;
    music_meta_free(&s_meta);
    lyrics_clear();
    music_meta_load(s_files[idx].path, &s_meta);
    bool got_lrc = music_lyrics_load(s_files[idx].path, &s_lyrics);
    if (got_lrc && !s_lyrics.timed) {
        lyrics_show_plain();
    } else if (got_lrc && s_lyrics.timed && s_lyric_empty) {
        lv_obj_add_flag(s_lyric_empty, LV_OBJ_FLAG_HIDDEN);
    }
    ESP_LOGI(TAG, "track[%d] %s | title=%s artist=%s cover_type=%u dur=%u lrc=%d lines=%d",
             idx, s_files[idx].path, s_meta.title, s_meta.artist,
             s_meta.cover_type, (unsigned)s_meta.duration_ms, (int)got_lrc,
             s_lyrics.count);
    if (s_title) {
        lv_label_set_text(s_title, s_meta.title[0] ? s_meta.title : "(未知曲目)");
    }
    if (s_artist) {
        lv_label_set_text(s_artist, s_meta.artist);
    }
    if (s_album) {
        lv_label_set_text(s_album, s_meta.album);
    }
    cover_show_meta();
}

static void music_play_index_from(int idx, uint32_t start_ms)
{
    if (!s_inited || idx < 0 || idx >= s_file_cnt) {
        return;
    }
    video_ui_stop_playback();   /* 音乐/视频互斥：先终止视频 */
    esp_err_t err = music_player_play_from(s_files[idx].path, start_ms);
    if (err != ESP_OK) {
        music_player_stop();
        s_active = false;
        s_have_resume = false;
        show_track_meta(idx);
        lv_label_set_text(s_title, "无法播放该文件");
        update_play_label();
        return;
    }
    s_active = true;
    s_bt_pause = (bt_pause_t){.up = music_bt_connected()};
    s_have_resume = false;
    show_track_meta(idx);
    if (s_meta.duration_ms > 0) {
        music_player_set_duration_ms(s_meta.duration_ms);
    }
    s_resume_ms = start_ms;
    s_last_saved_pos = start_ms;
    appcfg_set_last_music(s_files[idx].path, (int)start_ms);
    update_play_label();
    update_bt_label();
}

void music_ui_play_index(int idx)
{
    music_play_index_from(idx, 0);
}

static void save_position_now(void)
{
    if (s_cur < 0 || s_cur >= s_file_cnt) {
        return;
    }
    uint32_t pos = s_active ? music_player_position_ms() : s_resume_ms;
    appcfg_set_last_music(s_files[s_cur].path, (int)pos);
    s_last_saved_pos = pos;
}

static int find_file_index(const char *path)
{
    if (!path || !path[0]) {
        return -1;
    }
    for (int i = 0; i < s_file_cnt; i++) {
        if (strcmp(s_files[i].path, path) == 0) {
            return i;
        }
    }
    return -1;
}

static void restore_last_track(void)
{
    const char *path = appcfg_get_str("last_music", "");
    int idx = find_file_index(path);
    if (idx < 0) {
        if (path && path[0]) {
            ESP_LOGI(TAG, "上次曲目不存在: %s", path);
        }
        return;
    }
    show_track_meta(idx);
    uint32_t pos = (uint32_t)appcfg_get_int("last_music_pos", 0);
    uint32_t dur = s_meta.duration_ms;
    if (dur > 0 && pos + 1000 >= dur) {
        pos = 0;
    }
    s_active = false;
    s_have_resume = true;
    s_resume_ms = pos;
    s_last_saved_pos = pos;
    show_resume_progress();
    update_play_label();
    update_bt_label();
    ESP_LOGI(TAG, "恢复上次播放: %s @ %u ms (dur=%u)", s_files[idx].path,
             (unsigned)pos, (unsigned)dur);
}

static void play_relative(int delta)
{
    if (s_file_cnt <= 0) {
        return;
    }
    int idx = s_cur + delta;
    if (idx < 0) {
        idx = s_file_cnt - 1;
    }
    if (idx >= s_file_cnt) {
        idx = 0;
    }
    music_ui_play_index(idx);
}

static void prev_cb(lv_event_t *e)
{
    (void)e;
    play_relative(-1);
}

static void next_cb(lv_event_t *e)
{
    (void)e;
    play_relative(1);
}

static void play_cb(lv_event_t *e)
{
    (void)e;
    if (!s_active) {
        if (s_cur >= 0) {
            music_play_index_from(s_cur, s_have_resume ? s_resume_ms : 0);
        } else if (s_file_cnt > 0) {
            music_play_index_from(0, 0);
        }
        return;
    }
    s_bt_pause.held = false;
    music_player_set_pause(!music_player_is_paused());
    update_play_label();
    if (music_player_is_paused()) {
        save_position_now();
    }
}

static void list_cb(lv_event_t *e)
{
    (void)e;
    playlist_rebuild();
    playlist_show();
}

static void bt_cb(lv_event_t *e)
{
    (void)e;
    app_open(APP_BT_AUDIO);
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
    uint32_t dur = s_active ? music_player_duration_ms() : s_meta.duration_ms;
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
        if (s_active) {
            s_drag_resume = !music_player_is_paused();
            music_player_set_pause(true);
        } else {
            s_drag_resume = false;
        }
        return;
    }
    if (code == LV_EVENT_PRESS_LOST) {
        if (s_dragging) {
            s_dragging = false;
            s_ignore_release = true;
            if (s_active && s_drag_resume) {
                music_player_set_pause(false);
            }
            s_drag_resume = false;
        }
        return;
    }
    if (code == LV_EVENT_VALUE_CHANGED) {
        lv_indev_t *ind = lv_indev_get_next(NULL);
        bool active = s_dragging || (ind && lv_indev_get_obj_act() == sl);
        if (active) {
            s_resume_ms = ms;
            s_have_resume = true;
            if (s_pos) {
                char b[16];
                fmt_time(b, sizeof(b), ms);
                lv_label_set_text(s_pos, b);
            }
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
        if (s_active) {
            esp_err_t er = music_player_seek(ms);
            if (resume) {
                music_player_set_pause(false);
            }
            if (er == ESP_OK) {
                s_last_saved_pos = ms;
                s_resume_ms = ms;
                s_have_resume = true;
                appcfg_set_last_music(s_files[s_cur].path, (int)ms);
                ESP_LOGI(TAG, "音乐拖动到 %u ms", (unsigned)ms);
            }
        } else {
            s_resume_ms = ms;
            s_have_resume = true;
            s_last_saved_pos = ms;
            appcfg_set_last_music(s_files[s_cur].path, (int)ms);
            if (s_pos) {
                char b[16];
                fmt_time(b, sizeof(b), ms);
                lv_label_set_text(s_pos, b);
            }
            ESP_LOGI(TAG, "音乐定位（暂停中）%u ms", (unsigned)ms);
        }
    }
}


/* ---------------- 播放控制 / 底部控制栏 ---------------- */
static void page_tap_cb(lv_event_t *e)
{
    (void)e;
    uint32_t now = lv_tick_get();
    if (s_tap_last_ms && (uint32_t)(now - s_tap_last_ms) < CTRL_TAP_WINDOW_MS) {
        s_tap_last_ms = 0;
        ESP_LOGI(TAG, "双击：切换播放/暂停");
        play_cb(NULL);
        return;
    }
    s_tap_last_ms = now;
    /* 新界面控制栏常显；单击不再呼出旧悬浮层。 */
}

static void build_tap_area(void)
{
    s_tap = lv_obj_create(s_page);
    lv_obj_set_pos(s_tap, 0, 60);
    lv_obj_set_size(s_tap, 460, 270);
    lv_obj_set_style_bg_opa(s_tap, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_tap, 0, 0);
    lv_obj_set_style_radius(s_tap, 0, 0);
    lv_obj_set_style_pad_all(s_tap, 0, 0);
    lv_obj_clear_flag(s_tap, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_tap, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_tap, page_tap_cb, LV_EVENT_CLICKED, NULL);
}

static lv_obj_t *make_icon_button(lv_obj_t *parent, const lv_img_dsc_t *icon,
                                  int x, int y, int hit_size,
                                  lv_event_cb_t cb,
                                  lv_color_t base_color, lv_opa_t base_opa)
{
    lv_obj_t *b = lv_btn_create(parent);
    lv_obj_set_size(b, hit_size, hit_size);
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

static void ctrl_prev_cb(lv_event_t *e)
{
    (void)e;
    s_tap_last_ms = 0;
    prev_cb(NULL);
}

static void ctrl_next_cb(lv_event_t *e)
{
    (void)e;
    s_tap_last_ms = 0;
    next_cb(NULL);
}

static void ctrl_play_cb(lv_event_t *e)
{
    (void)e;
    s_tap_last_ms = 0;
    play_cb(NULL);
}

static lv_obj_t *mk_ctrl_btn(lv_obj_t *parent, const lv_img_dsc_t *icon, int x,
                             lv_event_cb_t cb, lv_color_t base_color, lv_opa_t base_opa)
{
    return make_icon_button(parent, icon, x, 0, 56, cb, base_color, base_opa);
}

static void control_icons_ready(void *data)
{
    (void)data;
    const theme_png_t *icons = theme_music_get()->icons;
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
    update_play_label();
}

static void build_controls(void)
{
    s_ctrl = lv_obj_create(s_page);
    lv_obj_set_size(s_ctrl, 184, 56);
    lv_obj_set_pos(s_ctrl, 138, 394);
    lv_obj_set_style_bg_opa(s_ctrl, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_ctrl, 0, 0);
    lv_obj_set_style_radius(s_ctrl, 0, 0);
    lv_obj_set_style_pad_all(s_ctrl, 0, 0);
    lv_obj_clear_flag(s_ctrl, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(s_ctrl, LV_OBJ_FLAG_CLICKABLE);
    mk_ctrl_btn(s_ctrl, &mi_prev, 0, ctrl_prev_cb, lv_color_white(), LV_OPA_TRANSP);
    lv_obj_t *play_btn = mk_ctrl_btn(s_ctrl, &mi_play, 64, ctrl_play_cb,
                                     lv_color_white(), LV_OPA_20);
    s_play_img = lv_obj_get_child(play_btn, 0);
    mk_ctrl_btn(s_ctrl, &mi_next, 128, ctrl_next_cb, lv_color_white(), LV_OPA_TRANSP);
    update_play_label();
}

/* ---------------- theme application ---------------- */

static lv_opa_t theme_opa_from_percent(int opacity)
{
    if (opacity >= 100) {
        return LV_OPA_COVER;
    }
    if (opacity <= 0) {
        return LV_OPA_TRANSP;
    }
    return (lv_opa_t)((opacity * 255 + 50) / 100);
}

static void theme_apply_opa(lv_obj_t *obj, int opacity)
{
    if (obj && opacity < 100) {
        lv_obj_set_style_opa(obj, theme_opa_from_percent(opacity), 0);
    }
}

static void theme_apply_icon_button(lv_obj_t *btn, const theme_elem_t *e)
{
    if (!btn || !e) {
        return;
    }
    lv_obj_set_pos(btn, e->x, e->y);
    lv_obj_set_size(btn, e->w, e->h);
    lv_obj_t *img = lv_obj_get_child(btn, 0);
    if (img) {
        lv_obj_center(img);
    }
    /* 编辑器允许把按钮透明度设为 0 来隐藏按钮；隐藏时同时关闭点击。 */
    if (e->opacity <= 0) {
        lv_obj_add_flag(btn, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_clear_flag(btn, LV_OBJ_FLAG_HIDDEN);
    }
    if (e->fill_type == THEME_FILL_SOLID) {
        lv_obj_set_style_bg_color(btn, lv_color_hex(e->fill_color), 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    }
    theme_button_apply(btn, &e->button, e->brightness);
    theme_apply_opa(btn, e->opacity);
    theme_brightness(btn, e->brightness);
}

static void theme_build_background(const theme_elem_t *e, const theme_music_t *t)
{
    if (t->background_jpeg && t->background_jpeg_len > 0) {
        uint32_t w = 0, h = 0;
        uint8_t *rgb = music_cover_decode_jpeg(t->background_jpeg, t->background_jpeg_len, &w, &h);
        if (rgb) {
            uint32_t sw = 0, sh = 0;
            uint8_t *scaled = music_cover_scale_fill(rgb, w, h, (uint32_t)e->w, (uint32_t)e->h,
                                                     &sw, &sh);
            if (scaled) {
                music_cover_free(rgb);
                rgb = scaled;
                w = sw;
                h = sh;
            }
            if (e->blur > 0.5f) {
                uint32_t radius = (uint32_t)(e->blur + 0.5f);
                if (!music_cover_blur_inplace(rgb, w, h, radius)) {
                    ESP_LOGW(TAG, "背景模糊分配失败");
                }
            }
            if (s_bg_buf) {
                music_cover_free(s_bg_buf);
            }
            s_bg_buf = rgb;
            memset(&s_bg_dsc, 0, sizeof(s_bg_dsc));
            s_bg_dsc.header.always_zero = 0;
            s_bg_dsc.header.cf = LV_IMG_CF_TRUE_COLOR;
            s_bg_dsc.header.w = w;
            s_bg_dsc.header.h = h;
            s_bg_dsc.data_size = w * h * 2;
            s_bg_dsc.data = s_bg_buf;
            s_bg_img = lv_img_create(s_page);
            lv_img_set_src(s_bg_img, &s_bg_dsc);
            lv_obj_set_pos(s_bg_img, e->x, e->y);
            lv_obj_set_size(s_bg_img, w, h);
            theme_apply_opa(s_bg_img, e->opacity);
            theme_brightness(s_bg_img, e->brightness);
            lv_img_cache_invalidate_src(NULL);
            ESP_LOGI(TAG, "主题背景图已显示: %ux%u", (unsigned)w, (unsigned)h);
            return;
        }
        ESP_LOGW(TAG, "主题背景 JPEG 解码失败");
    }
    if (e->fill_type == THEME_FILL_SOLID || e->fill_color) {
        lv_obj_set_style_bg_color(s_page, theme_tone(lv_color_hex(e->fill_color), e->brightness), 0);
    }
}

static void apply_music_surface(lv_obj_t *obj, const theme_elem_t *e)
{
    if (e->fill_type == THEME_FILL_SOLID) {
        lv_obj_set_style_bg_color(obj, lv_color_hex(e->fill_color), 0);
        lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    }
    theme_button_apply(obj, &e->button, e->brightness);
}

static void theme_apply_layout(const theme_music_t *t)
{
    const theme_elem_t *e;

    e = &t->elem[THEME_ELEM_COVER];
    lv_obj_set_pos(s_cover_box, e->x, e->y);
    lv_obj_set_size(s_cover_box, e->w, e->h);
    s_cover_target = (e->w > e->h) ? e->w : e->h;
    if (s_cover_target < 1) {
        s_cover_target = 1;
    }
    s_cover_blur = e->blur;
    apply_music_surface(s_cover_box, e);
    theme_apply_opa(s_cover_box, e->opacity);
    theme_brightness(s_cover_box, e->brightness);

    e = &t->elem[THEME_ELEM_TITLE];
    lv_obj_set_pos(s_title, e->x, e->y);
    lv_obj_set_width(s_title, e->w);
    theme_apply_opa(s_title, e->opacity);
    theme_brightness(s_title, e->brightness);

    e = &t->elem[THEME_ELEM_ARTIST];
    lv_obj_set_pos(s_artist, e->x, e->y);
    lv_obj_set_width(s_artist, e->w);
    theme_apply_opa(s_artist, e->opacity);
    theme_brightness(s_artist, e->brightness);

    e = &t->elem[THEME_ELEM_ALBUM];
    lv_obj_set_pos(s_album, e->x, e->y);
    lv_obj_set_width(s_album, e->w);
    theme_apply_opa(s_album, e->opacity);
    theme_brightness(s_album, e->brightness);

    e = &t->elem[THEME_ELEM_TOPBAR];
    if (!s_top_bar && (e->fill_type == THEME_FILL_SOLID || e->button.gradient)) {
        s_top_bar = lv_obj_create(s_page);
        lv_obj_remove_style_all(s_top_bar);
        lv_obj_clear_flag(s_top_bar, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_pos(s_top_bar, e->x, e->y);
        lv_obj_set_size(s_top_bar, e->w, e->h);
        apply_music_surface(s_top_bar, e);
        theme_apply_opa(s_top_bar, e->opacity);
        theme_brightness(s_top_bar, e->brightness);
    }
    theme_apply_opa(s_top_title, e->opacity);
    theme_brightness(s_top_title, e->brightness);
    theme_apply_opa(s_bt_lbl, e->opacity);
    theme_brightness(s_bt_lbl, e->brightness);
    theme_apply_icon_button(s_home_btn, &t->elem[THEME_ELEM_BACK]);
    theme_apply_icon_button(s_top_list_btn, &t->elem[THEME_ELEM_MENU]);
    theme_apply_icon_button(s_top_set_btn, &t->elem[THEME_ELEM_SETTINGS]);

    e = &t->elem[THEME_ELEM_LYRICS];
    lv_obj_set_pos(s_lyric_box, e->x, e->y);
    lv_obj_set_size(s_lyric_box, e->w, e->h);
    lyrics_apply_layout(e->w, e->h);
    if (e->fill_type == THEME_FILL_IMAGE && !e->has_image) {
        /* Editor shows an empty image fill as transparent. */
        lv_obj_set_style_bg_opa(s_lyric_box, LV_OPA_TRANSP, 0);
    } else {
        apply_music_surface(s_lyric_box, e);
    }
    theme_apply_opa(s_lyric_box, e->opacity);
    theme_brightness(s_lyric_box, e->brightness);

    e = &t->elem[THEME_ELEM_SLIDER];
    lv_obj_set_pos(s_bar, e->x, e->y);
    lv_obj_set_size(s_bar, e->w, e->h);
    if (e->fill_type == THEME_FILL_SOLID) {
        lv_obj_set_style_bg_color(s_bar, lv_color_hex(e->fill_color), 0);
        lv_obj_set_style_bg_opa(s_bar, LV_OPA_COVER, 0);
    }
    theme_apply_opa(s_bar, e->opacity);
    theme_brightness(s_bar, e->brightness);

    e = &t->elem[THEME_ELEM_POS];
    lv_obj_set_pos(s_pos, e->x, e->y);
    lv_obj_set_width(s_pos, e->w);
    theme_apply_opa(s_pos, e->opacity);
    theme_brightness(s_pos, e->brightness);

    e = &t->elem[THEME_ELEM_DUR];
    lv_obj_align(s_dur, LV_ALIGN_TOP_LEFT, e->x, e->y);
    lv_obj_set_width(s_dur, e->w);
    theme_apply_opa(s_dur, e->opacity);
    theme_brightness(s_dur, e->brightness);

    e = &t->elem[THEME_ELEM_GRABBER];
    lv_obj_set_pos(s_grab, e->x, e->y);
    lv_obj_set_size(s_grab, e->w, e->h);
    lv_obj_t *pill = lv_obj_get_child(s_grab, 0);
    if (pill) {
        lv_obj_center(pill);
    }
    theme_apply_opa(s_grab, e->opacity);
    theme_brightness(s_grab, e->brightness);

    e = &t->elem[THEME_ELEM_TAP];
    lv_obj_set_pos(s_tap, e->x, e->y);
    lv_obj_set_size(s_tap, e->w, e->h);

    e = &t->elem[THEME_ELEM_CONTROLS];
    int bs = t->btn_size;
    int gp = t->btn_gap;
    lv_obj_set_size(s_ctrl, 3 * bs + 2 * gp, bs);
    /* build_controls() centered it; reset alignment so x/y are absolute. */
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
        lv_obj_t *l = lv_obj_get_child(b, 0);
        if (l) {
            lv_obj_center(l);
        }
    }
    theme_apply_opa(s_ctrl, e->opacity);
    theme_brightness(s_ctrl, e->brightness);

    e = &t->elem[THEME_ELEM_SIDE_LIST];
    theme_apply_icon_button(s_dock_list_btn, e);
    e = &t->elem[THEME_ELEM_SIDE_LOOP];
    theme_apply_icon_button(s_dock_loop_btn, e);
    e = &t->elem[THEME_ELEM_SIDE_VOLUME];
    theme_apply_icon_button(s_dock_vol_btn, e);
    e = &t->elem[THEME_ELEM_SIDE_OUTPUT];
    theme_apply_icon_button(s_dock_out_btn, e);
}

typedef struct {
    lv_obj_t *obj;
    int z;
} theme_zitem_t;

static void theme_apply_z_order(const theme_music_t *t)
{
    theme_zitem_t items[24 + THEME_CUSTOM_MAX];
    int n = 0;

#define ADD_Z(object, id) do { \
        lv_obj_t *o_ = (object); \
        if (o_) { items[n].obj = o_; items[n].z = t->elem[id].z; n++; } \
    } while (0)

    ADD_Z(s_bg_img, THEME_ELEM_BACKGROUND);
    ADD_Z(s_cover_box, THEME_ELEM_COVER);
    ADD_Z(s_title, THEME_ELEM_TITLE);
    ADD_Z(s_lyric_box, THEME_ELEM_LYRICS);
    ADD_Z(s_artist, THEME_ELEM_ARTIST);
    ADD_Z(s_album, THEME_ELEM_ALBUM);
    ADD_Z(s_top_bar, THEME_ELEM_TOPBAR);
    ADD_Z(s_top_title, THEME_ELEM_TOPBAR);
    ADD_Z(s_bt_lbl, THEME_ELEM_TOPBAR);
    ADD_Z(s_home_btn, THEME_ELEM_BACK);
    ADD_Z(s_top_list_btn, THEME_ELEM_MENU);
    ADD_Z(s_top_set_btn, THEME_ELEM_SETTINGS);
    ADD_Z(s_pos, THEME_ELEM_POS);
    ADD_Z(s_dur, THEME_ELEM_DUR);
    ADD_Z(s_bar, THEME_ELEM_SLIDER);
    ADD_Z(s_grab, THEME_ELEM_GRABBER);
    ADD_Z(s_tap, THEME_ELEM_TAP);
    ADD_Z(s_ctrl, THEME_ELEM_CONTROLS);
    ADD_Z(s_dock_list_btn, THEME_ELEM_SIDE_LIST);
    ADD_Z(s_dock_loop_btn, THEME_ELEM_SIDE_LOOP);
    ADD_Z(s_dock_vol_btn, THEME_ELEM_SIDE_VOLUME);
    ADD_Z(s_dock_out_btn, THEME_ELEM_SIDE_OUTPUT);
#undef ADD_Z

    for (int i = 0; i < s_custom_count && i < t->custom_count; i++) {
        if (s_custom_obj[i]) {
            items[n].obj = s_custom_obj[i];
            items[n].z = t->custom[i].z;
            n++;
        }
    }

    for (int i = 1; i < n; i++) {
        theme_zitem_t key = items[i];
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

/* 主题背景图较大：只在音乐页可见时占用 PSRAM，离开后立即释放 */
static void music_theme_release_background(void)
{
    if (s_bg_img) {
        lv_obj_del(s_bg_img);
        s_bg_img = NULL;
    }
    if (s_bg_buf) {
        music_cover_free(s_bg_buf);
        s_bg_buf = NULL;
    }
    memset(&s_bg_dsc, 0, sizeof(s_bg_dsc));
    lv_img_cache_invalidate_src(NULL);
}

static void music_theme_ensure_background(void)
{
    if (s_bg_img) {
        return;
    }
    const theme_music_t *t = theme_music_get();
    if (!t || !t->loaded) {
        return;
    }
    theme_build_background(&t->elem[THEME_ELEM_BACKGROUND], t);
    if (s_bg_img) {
        theme_apply_z_order(t);
    }
}

static void apply_music_theme(void)
{
    const theme_music_t *t = theme_music_get();
    if (!t || !t->loaded) {
        return;
    }
    /* 背景图在 music_ui_show 中按需构建，启动和切走时都不常驻 */
    theme_apply_layout(t);
    theme_apply_z_order(t);
    ESP_LOGI(TAG, "音乐主题已应用: %s", t->source);
}

static void music_tick(lv_timer_t *t)
{
    (void)t;
    if (!s_dragging) {
        int action = bt_pause_step(&s_bt_pause, music_bt_connected(), music_bt_connecting(),
            s_active && !music_player_finished(), music_player_is_paused(), lv_tick_get());
        if (action != BT_KEEP) {
            music_player_set_pause(action == BT_PAUSE);
            if (action == BT_PAUSE) save_position_now();
        }
    }
    /* 页面隐藏时只维持播放状态检测，绝不刷新不可见的 LVGL 对象 */
    if (s_visible) {
        update_bt_label();
        update_play_label();
    }
    if (s_cur < 0 || !s_active) {
        return;
    }
    if (music_player_finished()) {
        ESP_LOGI(TAG, "曲目结束，切换（loop=%d）", s_loop_mode);
        if (s_file_cnt <= 0) {
            return;
        }
        if (s_loop_mode == 1) {
            music_play_index_from(s_cur, 0);
        } else if (s_loop_mode == 2) {
            int idx = s_cur;
            if (s_file_cnt > 1) {
                int r = (int)(esp_random() % (uint32_t)(s_file_cnt - 1));
                idx = (r >= s_cur) ? r + 1 : r;
            }
            music_play_index_from(idx, 0);
        } else {
            play_relative(1);
        }
        return;
    }
    uint32_t pos = music_player_position_ms();
    if (pos > s_last_saved_pos + 15000 || pos < s_last_saved_pos) {
        save_position_now();
    }
    if (!s_visible) {
        return;
    }
    uint32_t dur = music_player_duration_ms();
    lv_indev_t *ind_now = lv_indev_get_next(NULL);
    bool bar_active = (ind_now && lv_indev_get_obj_act() == s_bar);
    if (s_bar && !s_dragging && !bar_active) {
        /* 进度条按整秒去重，避免 2Hz 反复使能滑块区域 */
        static uint32_t last_bar_sec = 0xFFFFFFFFu;
        static uint32_t last_bar_dur = 0;
        uint32_t sec = pos / 1000;
        if (sec != last_bar_sec || dur != last_bar_dur) {
            int32_t val = (dur > 0) ? (int32_t)((uint64_t)pos * 1000 / dur) : 0;
            if (lv_slider_get_value(s_bar) != val) {
                lv_slider_set_value(s_bar, val, LV_ANIM_OFF);
            }
            last_bar_sec = sec;
            last_bar_dur = dur;
        }
    }
    if (s_pos && !s_dragging && !bar_active) {
        char b[16];
        fmt_time(b, sizeof(b), pos);
        if (strcmp(lv_label_get_text(s_pos), b) != 0) {
            lv_label_set_text(s_pos, b);
        }
    }
    if (s_dur) {
        char b[16];
        if (dur > 0) {
            fmt_time(b, sizeof(b), dur);
        } else {
            snprintf(b, sizeof(b), "--:--");
        }
        if (strcmp(lv_label_get_text(s_dur), b) != 0) {
            lv_label_set_text(s_dur, b);
        }
    }
    lyrics_update(pos);
}

/* ---------------- 界面构建 ---------------- */
static void build_playlist_page(void)
{
    s_pl_page = lv_obj_create(lv_scr_act());
    lv_obj_set_size(s_pl_page, 460, 460);
    lv_obj_set_pos(s_pl_page, 0, 0);
    lv_obj_set_style_bg_color(s_pl_page, C_BG, 0);
    lv_obj_set_style_border_width(s_pl_page, 0, 0);
    lv_obj_set_style_radius(s_pl_page, 0, 0);
    lv_obj_set_style_pad_all(s_pl_page, 0, 0);
    lv_obj_clear_flag(s_pl_page, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *title = lv_label_create(s_pl_page);
    s_playlist_title = title;
    lv_label_set_text(title, "播放列表");
    lv_obj_set_style_text_color(title, C_ACCENT, 0);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 10, 8);

    lv_obj_t *back = mk_btn(s_pl_page, "返回", 84, 34, C_BTN);
    lv_obj_align(back, LV_ALIGN_TOP_RIGHT, -8, 4);
    lv_obj_add_event_cb(back, playlist_close_cb, LV_EVENT_CLICKED, NULL);

    s_pl_list = lv_obj_create(s_pl_page);
    lv_obj_set_size(s_pl_list, 452, 400);
    lv_obj_align(s_pl_list, LV_ALIGN_TOP_MID, 0, 46);
    lv_obj_set_style_bg_color(s_pl_list, C_BG, 0);
    lv_obj_set_style_border_width(s_pl_list, 0, 0);
    lv_obj_set_style_pad_all(s_pl_list, 4, 0);
    media_rows_init(&s_rows, s_pl_list, bind_song, playlist_row_cb, NULL, C_BTN, C_ACCENT, C_TEXT, &cjk_font_24);

    set_cjk(s_pl_page);
    lv_obj_add_flag(s_pl_page, LV_OBJ_FLAG_HIDDEN);
}


/* ---------------- 播放器设置页 ---------------- */
static void update_loop_buttons(void)
{
    for (int i = 0; i < 3; i++) {
        if (s_loop_btns[i]) {
            theme_menu_select(s_loop_btns[i], i == s_loop_mode);
        }
    }
    if (s_loop_img) {
        const lv_img_dsc_t *src = (s_loop_mode == 0) ? &mi_loop_list :
                                  ((s_loop_mode == 1) ? &mi_loop_one : &mi_loop_shuffle);
        if (lv_img_get_src(s_loop_img) != (const void *)src) {
            lv_img_set_src(s_loop_img, src);
        }
    }
}

static void loop_cb(lv_event_t *e)
{
    int m = (int)(intptr_t)lv_event_get_user_data(e);
    if (m < 0 || m > 2) {
        return;
    }
    s_loop_mode = m;
    update_loop_buttons();
    appcfg_set_int("music_loop", s_loop_mode);
    ESP_LOGI(TAG, "播放循环模式: %s", m == 0 ? "列表循环" : (m == 1 ? "单曲循环" : "随机播放"));
}

static void cycle_loop_cb(lv_event_t *e)
{
    (void)e;
    s_loop_mode = (s_loop_mode + 1) % 3;
    update_loop_buttons();
    appcfg_set_int("music_loop", s_loop_mode);
    ESP_LOGI(TAG, "播放循环模式: %s",
             s_loop_mode == 0 ? "列表循环" : (s_loop_mode == 1 ? "单曲循环" : "随机播放"));
}

static void set_close_cb(lv_event_t *e)
{
    (void)e;
    if (s_set_page) {
        lv_obj_add_flag(s_set_page, LV_OBJ_FLAG_HIDDEN);
    }
}

static void set_open_cb(lv_event_t *e)
{
    (void)e;
    if (!s_set_page) {
        return;
    }
    lv_obj_clear_flag(s_set_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_set_page);
    update_bt_label();
    ESP_LOGI(TAG, "打开音乐设置");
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

    lv_obj_t *title = lv_label_create(s_set_page);
    lv_label_set_text(title, "音乐设置");
    lv_obj_set_style_text_color(title, C_ACCENT, 0);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 12, 8);

    lv_obj_t *back = mk_btn(s_set_page, "返回", 84, 34, C_BTN);
    lv_obj_align(back, LV_ALIGN_TOP_RIGHT, -8, 4);
    lv_obj_add_event_cb(back, set_close_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *bto = mk_btn(s_set_page, "蓝牙音频输出", 260, 54, C_ACCENT);
    lv_obj_set_pos(bto, 100, 90);
    lv_obj_add_event_cb(bto, set_bt_cb, LV_EVENT_CLICKED, NULL);

    s_set_bt_lbl = lv_label_create(s_set_page);
    lv_label_set_text(s_set_bt_lbl, "蓝牙: 未连接");
    lv_obj_set_style_text_color(s_set_bt_lbl, C_MUTED, 0);
    lv_obj_set_pos(s_set_bt_lbl, 100, 152);

    lv_obj_t *hint = lv_label_create(s_set_page);
    lv_label_set_text(hint, "音量：音乐页底部音量键或顶部下拉快捷设置\n播放模式：音乐页底部循环键；列表：底部列表键\n蓝牙输出：底部输出设备键或上方蓝牙音频输出\n设置自动保存到 /sdcard/config/settings.txt");
    lv_obj_set_style_text_color(hint, C_MUTED, 0);
    lv_obj_set_width(hint, 420);
    lv_label_set_long_mode(hint, LV_LABEL_LONG_WRAP);
    lv_obj_set_pos(hint, 20, 190);

    set_cjk(s_set_page);
    lv_obj_add_flag(s_set_page, LV_OBJ_FLAG_HIDDEN);
}

/* ---------------- 上拉菜单 ---------------- */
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
    update_loop_buttons();
    lv_obj_clear_flag(s_menu, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_menu);
    ESP_LOGI(TAG, "打开音乐上拉菜单");
}

static void menu_grab_cb(lv_event_t *e)
{
    (void)e;
    menu_open_show();
}

static void music_menu_open_from_swipe(void)
{
    if (!s_inited || !s_page) {
        return;
    }
    if (lv_obj_has_flag(s_page, LV_OBJ_FLAG_HIDDEN)) {
        return;
    }
    if (s_pl_page && !lv_obj_has_flag(s_pl_page, LV_OBJ_FLAG_HIDDEN)) {
        return;
    }
    if (s_set_page && !lv_obj_has_flag(s_set_page, LV_OBJ_FLAG_HIDDEN)) {
        return;
    }
    if (!s_menu || !lv_obj_has_flag(s_menu, LV_OBJ_FLAG_HIDDEN)) {
        return;
    }
    menu_open_show();
}

static void build_menu(void)
{
    s_menu = theme_menu_create(MENU_MUSIC, menu_close_cb);
    const char *const modes[] = {"loop0", "loop1", "loop2"};
    for (int i = 0; i < 3; ++i)
        s_loop_btns[i] = theme_menu_bind(s_menu, modes[i], loop_cb, i);
    update_loop_buttons();
    lv_obj_add_flag(s_menu, LV_OBJ_FLAG_HIDDEN);
}

/* ---------------- 顶部工具按钮 / 音量浮层 ---------------- */
static void top_menu_cb(lv_event_t *e)
{
    (void)e;
    menu_open_show();
}

static void volume_update_label(int v)
{
    if (!s_vol_value) {
        return;
    }
    char b[12];
    snprintf(b, sizeof(b), "%d%%", v);
    if (strcmp(lv_label_get_text(s_vol_value), b) != 0) {
        lv_label_set_text(s_vol_value, b);
    }
}

static void volume_close_cb(lv_event_t *e)
{
    (void)e;
    if (s_vol_page) {
        lv_obj_add_flag(s_vol_page, LV_OBJ_FLAG_HIDDEN);
    }
}

static void volume_slider_cb(lv_event_t *e)
{
    if (!s_vol_slider) {
        return;
    }
    int v = (int)lv_slider_get_value(s_vol_slider);
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_VALUE_CHANGED) {
        music_player_set_volume(v);
        volume_update_label(v);
    } else if (code == LV_EVENT_RELEASED) {
        appcfg_set_int("volume", v);
    }
}

static void volume_btn_cb(lv_event_t *e)
{
    (void)e;
    if (!s_vol_page) {
        return;
    }
    if (!lv_obj_has_flag(s_vol_page, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_add_flag(s_vol_page, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    if (s_vol_slider) {
        int v = music_player_get_volume();
        if (v < 0) {
            v = 0;
        }
        if (v > 100) {
            v = 100;
        }
        lv_slider_set_value(s_vol_slider, v, LV_ANIM_OFF);
        volume_update_label(v);
    }
    lv_obj_clear_flag(s_vol_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_vol_page);
}

static void build_action_buttons(void)
{
    s_top_list_btn = make_icon_button(s_page, &mi_doc, 370, 12, 40,
                                      top_menu_cb, lv_color_white(), LV_OPA_TRANSP);
    s_top_set_btn = make_icon_button(s_page, &mi_note, 412, 12, 40,
                                     set_open_cb, lv_color_white(), LV_OPA_TRANSP);
    s_dock_list_btn = make_icon_button(s_page, &mi_grid, 34, 400, 44,
                                       list_cb, lv_color_white(), LV_OPA_TRANSP);
    s_dock_loop_btn = make_icon_button(s_page, &mi_loop_list, 86, 400, 44,
                                       cycle_loop_cb, lv_color_white(), LV_OPA_TRANSP);
    s_dock_vol_btn = make_icon_button(s_page, &mi_volume, 330, 400, 44,
                                      volume_btn_cb, lv_color_white(), LV_OPA_TRANSP);
    s_dock_out_btn = make_icon_button(s_page, &mi_output, 384, 400, 44,
                                      bt_cb, lv_color_white(), LV_OPA_TRANSP);
    s_loop_img = lv_obj_get_child(s_dock_loop_btn, 0);
    update_loop_buttons();
}

static void build_volume_page(void)
{
    s_vol_page = lv_obj_create(lv_scr_act());
    lv_obj_set_size(s_vol_page, 460, 460);
    lv_obj_set_pos(s_vol_page, 0, 0);
    lv_obj_set_style_bg_color(s_vol_page, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_vol_page, LV_OPA_40, 0);
    lv_obj_set_style_border_width(s_vol_page, 0, 0);
    lv_obj_set_style_radius(s_vol_page, 0, 0);
    lv_obj_set_style_pad_all(s_vol_page, 0, 0);
    lv_obj_clear_flag(s_vol_page, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_vol_page, volume_close_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *card = lv_obj_create(s_vol_page);
    lv_obj_set_size(card, 300, 160);
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, C_BAR, 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_90, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, C_MUTED, 0);
    lv_obj_set_style_border_opa(card, LV_OPA_30, 0);
    lv_obj_set_style_radius(card, 22, 0);
    lv_obj_set_style_pad_all(card, 0, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *title = lv_label_create(card);
    lv_label_set_text(title, "音量");
    lv_obj_set_style_text_color(title, lv_color_white(), 0);
    lv_obj_set_pos(title, 24, 18);

    s_vol_value = lv_label_create(card);
    lv_label_set_text(s_vol_value, "100%");
    lv_obj_set_style_text_color(s_vol_value, lv_color_white(), 0);
    lv_obj_set_pos(s_vol_value, 212, 18);
    lv_obj_set_width(s_vol_value, 64);
    lv_obj_set_style_text_align(s_vol_value, LV_TEXT_ALIGN_RIGHT, 0);

    s_vol_slider = lv_slider_create(card);
    lv_obj_set_size(s_vol_slider, 252, 10);
    lv_obj_set_pos(s_vol_slider, 24, 76);
    lv_slider_set_range(s_vol_slider, 0, 100);
    lv_slider_set_value(s_vol_slider, music_player_get_volume(), LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_vol_slider, lv_color_white(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_vol_slider, LV_OPA_30, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_vol_slider, lv_color_white(), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_vol_slider, LV_OPA_90, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_vol_slider, lv_color_white(), LV_PART_KNOB);
    lv_obj_set_style_bg_opa(s_vol_slider, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_radius(s_vol_slider, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_radius(s_vol_slider, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_add_event_cb(s_vol_slider, volume_slider_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(s_vol_slider, volume_slider_cb, LV_EVENT_RELEASED, NULL);

    lv_obj_t *hint = lv_label_create(card);
    lv_label_set_text(hint, "点击空白处关闭");
    lv_obj_set_style_text_color(hint, C_MUTED, 0);
    lv_obj_set_pos(hint, 24, 112);

    set_cjk(card);
    volume_update_label(music_player_get_volume());
    lv_obj_add_flag(s_vol_page, LV_OBJ_FLAG_HIDDEN);
}

/* ---------------- 自定义图层（主题要素，音乐页） ---------------- */
static void custom_layer_event_cb(lv_event_t *e)
{
    theme_action_t action = (theme_action_t)(intptr_t)lv_obj_get_user_data(lv_event_get_target(e));
    switch (action) {
    case THEME_ACTION_HOME:            home_cb(NULL);          break;
    case THEME_ACTION_MUSIC_LIST:      list_cb(NULL);          break;
    case THEME_ACTION_MUSIC_MENU:      menu_open_show();       break;
    case THEME_ACTION_MUSIC_SETTINGS:  set_open_cb(NULL);      break;
    case THEME_ACTION_LOOP_CYCLE:      cycle_loop_cb(NULL);    break;
    case THEME_ACTION_VOLUME:          volume_btn_cb(NULL);    break;
    case THEME_ACTION_BLUETOOTH:       bt_cb(NULL);            break;
    case THEME_ACTION_PREV:            prev_cb(NULL);          break;
    case THEME_ACTION_PLAY_PAUSE:      play_cb(NULL);          break;
    case THEME_ACTION_NEXT:            next_cb(NULL);          break;
    default: break;
    }
}

static void build_custom_layers(void)
{
    const theme_music_t *t = theme_music_get();
    s_custom_count = 0;
    if (!t || !t->loaded) {
        return;
    }
    for (int i = 0; i < t->custom_count && s_custom_count < THEME_CUSTOM_MAX; i++) {
        const theme_custom_t *c = &t->custom[i];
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
                theme_apply_opa(o, c->opacity);
            }
            if (c->action != THEME_ACTION_NONE) {
                lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
                lv_obj_add_event_cb(o, custom_layer_event_cb, LV_EVENT_CLICKED,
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

    /* 顶栏内容改由图标按钮承担；保留主题节点，实际隐藏旧文字与“桌面”按钮。 */
    s_top_title = lv_label_create(s_page);
    lv_label_set_text(s_top_title, "音乐");
    lv_obj_set_style_text_color(s_top_title, C_ACCENT, 0);
    lv_obj_align(s_top_title, LV_ALIGN_TOP_LEFT, 10, 6);
    lv_obj_add_flag(s_top_title, LV_OBJ_FLAG_HIDDEN);

    s_bt_lbl = lv_label_create(s_page);
    lv_label_set_text(s_bt_lbl, "蓝牙: 未连接");
    lv_obj_set_style_text_color(s_bt_lbl, C_MUTED, 0);
    lv_obj_align(s_bt_lbl, LV_ALIGN_TOP_LEFT, 90, 6);
    lv_obj_add_flag(s_bt_lbl, LV_OBJ_FLAG_HIDDEN);

    s_home_btn = make_icon_button(s_page, &mi_back, 14, 10, 44,
                                  home_cb, lv_color_hex(0x2f4c7a), LV_OPA_70);

    /* 左上大圆角封面。 */
    s_cover_box = lv_obj_create(s_page);
    lv_obj_set_size(s_cover_box, COVER_MAX, COVER_MAX);
    lv_obj_set_pos(s_cover_box, 18, 54);
    lv_obj_set_style_bg_color(s_cover_box, C_BAR, 0);
    lv_obj_set_style_border_width(s_cover_box, 0, 0);
    lv_obj_set_style_radius(s_cover_box, 22, 0);
    lv_obj_set_style_clip_corner(s_cover_box, true, 0);
    lv_obj_set_style_pad_all(s_cover_box, 0, 0);
    lv_obj_clear_flag(s_cover_box, LV_OBJ_FLAG_SCROLLABLE);

    s_cover = lv_img_create(s_cover_box);
    lv_obj_center(s_cover);
    lv_obj_add_flag(s_cover, LV_OBJ_FLAG_HIDDEN);

    s_cover_ph = lv_label_create(s_cover_box);
    lv_label_set_text(s_cover_ph, "无封面");
    lv_obj_set_style_text_color(s_cover_ph, C_MUTED, 0);
    lv_obj_center(s_cover_ph);

    s_title = lv_label_create(s_page);
    lv_label_set_text(s_title, "");
    lv_obj_set_width(s_title, 210);
    lv_obj_set_height(s_title, LV_SIZE_CONTENT);
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_color(s_title, lv_color_white(), 0);
    lv_obj_set_pos(s_title, 18, 252);

    s_artist = lv_label_create(s_page);
    lv_label_set_text(s_artist, "");
    lv_obj_set_width(s_artist, 210);
    lv_label_set_long_mode(s_artist, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_color(s_artist, C_MUTED, 0);
    lv_obj_set_pos(s_artist, 18, 284);

    s_album = lv_label_create(s_page);
    lv_label_set_text(s_album, "");
    lv_obj_set_width(s_album, 210);
    lv_label_set_long_mode(s_album, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_color(s_album, C_MUTED, 0);
    lv_obj_set_pos(s_album, 18, 310);

    /* 右侧歌词区。 */
    s_lyric_box = lv_obj_create(s_page);
    lv_obj_set_size(s_lyric_box, 214, 190);
    lv_obj_set_pos(s_lyric_box, 228, 54);
    lv_obj_set_style_bg_opa(s_lyric_box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_lyric_box, 0, 0);
    lv_obj_set_style_radius(s_lyric_box, 0, 0);
    lv_obj_set_style_pad_all(s_lyric_box, 0, 0);
    lv_obj_clear_flag(s_lyric_box, LV_OBJ_FLAG_SCROLLABLE);

    for (int i = 0; i < LYRIC_MAX_LINES; i++) {
        s_lyric_lbl[i] = lv_label_create(s_lyric_box);
        lv_label_set_text(s_lyric_lbl[i], "");
        lv_obj_set_width(s_lyric_lbl[i], 206);
        lv_label_set_long_mode(s_lyric_lbl[i], LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_color(s_lyric_lbl[i], C_MUTED, 0);
        lv_obj_set_pos(s_lyric_lbl[i], 4, i * 32);
        lv_obj_add_flag(s_lyric_lbl[i], LV_OBJ_FLAG_HIDDEN);
    }
    s_lyric_plain = lv_label_create(s_lyric_box);
    lv_label_set_text(s_lyric_plain, "");
    lv_obj_set_size(s_lyric_plain, 206, 186);
    lv_label_set_long_mode(s_lyric_plain, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_color(s_lyric_plain, C_TEXT, 0);
    lv_obj_set_pos(s_lyric_plain, 4, 0);
    lv_obj_add_flag(s_lyric_plain, LV_OBJ_FLAG_HIDDEN);

    s_lyric_empty = lv_label_create(s_lyric_box);
    lv_label_set_text(s_lyric_empty, "暂无歌词");
    lv_obj_set_style_text_color(s_lyric_empty, C_MUTED, 0);
    lv_obj_set_width(s_lyric_empty, 206);
    lv_obj_set_style_text_align(s_lyric_empty, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(s_lyric_empty);

    /* 细白进度条与时间。 */
    s_bar = lv_slider_create(s_page);
    lv_obj_set_size(s_bar, 420, 8);
    lv_obj_set_pos(s_bar, 20, 342);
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

    s_pos = lv_label_create(s_page);
    lv_label_set_text(s_pos, "00:00");
    lv_obj_set_style_text_color(s_pos, lv_color_white(), 0);
    lv_obj_set_pos(s_pos, 20, 354);

    s_dur = lv_label_create(s_page);
    lv_label_set_text(s_dur, "--:--");
    lv_obj_set_style_text_color(s_dur, lv_color_white(), 0);
    lv_obj_set_width(s_dur, 50);
    lv_obj_align(s_dur, LV_ALIGN_TOP_RIGHT, -20, 354);

    /* 旧上拉把手保留隐藏，播放列表/设置/循环均可从新按钮进入。 */
    s_grab = lv_obj_create(s_page);
    lv_obj_set_size(s_grab, 140, 22);
    lv_obj_set_pos(s_grab, 160, 436);
    lv_obj_set_style_bg_opa(s_grab, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_grab, 0, 0);
    lv_obj_set_style_pad_all(s_grab, 0, 0);
    lv_obj_set_style_radius(s_grab, 0, 0);
    lv_obj_clear_flag(s_grab, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_grab, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_grab, menu_grab_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *pill = lv_obj_create(s_grab);
    lv_obj_set_size(pill, 72, 6);
    lv_obj_center(pill);
    lv_obj_set_style_bg_color(pill, C_MUTED, 0);
    lv_obj_set_style_border_width(pill, 0, 0);
    lv_obj_set_style_radius(pill, 3, 0);
    lv_obj_clear_flag(pill, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(pill, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_grab, LV_OBJ_FLAG_HIDDEN);

    set_cjk(s_page);

    /* 文字层级：白色为主，用不透明度区分；时间用已启用的 16px 拉丁字体。 */
    lv_obj_set_style_text_color(s_title, lv_color_white(), 0);
    lv_obj_set_style_text_color(s_artist, lv_color_white(), 0);
    lv_obj_set_style_text_opa(s_artist, LV_OPA_80, 0);
    lv_obj_set_style_text_color(s_album, lv_color_white(), 0);
    lv_obj_set_style_text_opa(s_album, LV_OPA_60, 0);
    lv_obj_set_style_text_font(s_pos, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_opa(s_pos, LV_OPA_80, 0);
    lv_obj_set_style_text_font(s_dur, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_opa(s_dur, LV_OPA_80, 0);
    lv_obj_set_style_text_align(s_dur, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_color(s_lyric_empty, lv_color_white(), 0);
    lv_obj_set_style_text_opa(s_lyric_empty, LV_OPA_70, 0);
    lv_obj_set_style_text_color(s_lyric_plain, lv_color_white(), 0);
    lv_obj_set_style_text_opa(s_lyric_plain, LV_OPA_90, 0);
    lyrics_apply_layout(214, 190);

    build_playlist_page();
    build_settings_page();
    build_menu();
    build_tap_area();
    build_controls();
    lv_async_call(control_icons_ready, NULL);
    build_action_buttons();
    build_custom_layers();
    apply_music_theme();
    build_volume_page();
    lv_obj_add_flag(s_page, LV_OBJ_FLAG_HIDDEN);
}

void music_ui_init(void)
{
    if (s_inited) {
        return;
    }
    theme_init();
    esp_err_t e = music_player_init();
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "音乐播放器初始化失败: %s", esp_err_to_name(e));
    }
    s_files = music_player_files(&s_file_cnt);   /* music_player_init 里已扫描过 */
    music_player_set_volume(appcfg_get_int("volume", 100));
    s_loop_mode = appcfg_get_int("music_loop", 0);
    if (s_loop_mode < 0 || s_loop_mode > 2) {
        s_loop_mode = 0;
    }
    build_page();
    s_timer = lv_timer_create(music_tick, 500, NULL);
    s_inited = true;
    ESP_LOGI(TAG, "音乐界面已创建，共 %d 首歌 (音量 %d%%，循环 %d)", s_file_cnt, music_player_get_volume(), s_loop_mode);
}

int music_ui_rescan(void)
{
    if (!s_inited) return -1;
    char current[MUSIC_PATH_MAX] = {0};
    if (s_cur >= 0 && s_cur < s_file_cnt)
        snprintf(current, sizeof(current), "%s", s_files[s_cur].path);
    music_player_scan();
    s_files = music_player_files(&s_file_cnt);
    s_cur = find_file_index(current);
    if (s_cur < 0) {
        if (s_active) music_player_stop();
        s_active = s_have_resume = false;
        s_resume_ms = 0;
        if (current[0]) {
            cover_clear();
            lyrics_clear();
            music_meta_free(&s_meta);
            lv_label_set_text(s_title, "");
            lv_slider_set_value(s_bar, 0, LV_ANIM_OFF);
        }
    }
    playlist_rebuild();
    lv_obj_scroll_to_y(s_pl_list, 0, LV_ANIM_OFF);
    return music_player_scan_incomplete() ? -1 : s_file_cnt;
}

void music_ui_show(void)
{
    if (!s_inited) {
        return;
    }
    if (s_file_cnt == 0) {
        s_file_cnt = music_player_scan();
        s_files = music_player_files(&s_file_cnt);   /* music_player_init 里已扫描过 */
    }
    s_visible = true;
    music_theme_ensure_background();
    lv_obj_clear_flag(s_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_page);
    settings_set_pullup_cb(music_menu_open_from_swipe);
    update_bt_label();
    update_play_label();
    if (s_cur < 0 && s_file_cnt > 0) {
        restore_last_track();
    } else if (s_cur >= 0) {
        /* 离开期间封面已释放，回到页面时重新加载 */
        cover_show_meta();
        if (!s_active) {
            /* 视频等共享音频路径停止音乐后，页面仍显示保存的曲目和进度。 */
            show_resume_progress();
        }
    }
    if (s_cur < 0 && s_file_cnt > 0) {
        playlist_rebuild();
        playlist_show();
    }
}

void music_ui_hide(void)
{
    s_visible = false;
    settings_set_pullup_cb(NULL);
    if (s_page) {
        lv_obj_add_flag(s_page, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_pl_page) {
        lv_obj_add_flag(s_pl_page, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_set_page) {
        lv_obj_add_flag(s_set_page, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_menu) {
        lv_obj_add_flag(s_menu, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_vol_page) {
        lv_obj_add_flag(s_vol_page, LV_OBJ_FLAG_HIDDEN);
    }
    /* 页面隐藏后释放大块 UI 缓存；后台播放继续进行 */
    cover_clear();
    music_theme_release_background();
}

void music_ui_stop_playback(void)
{
    if (s_active && s_cur >= 0 && s_cur < s_file_cnt) {
        uint32_t pos = music_player_position_ms();
        s_resume_ms = pos;
        s_have_resume = true;
        s_last_saved_pos = pos;
        appcfg_set_last_music(s_files[s_cur].path, (int)pos);
    }
    s_active = false;
    music_player_stop();
    update_play_label();
    ESP_LOGI(TAG, "音乐已停止（互斥）");
}

bool music_ui_is_active(void)
{
    return s_active;
}
