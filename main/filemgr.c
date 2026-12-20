/*
 * TF 卡文件管理器（LVGL 8，仿 Windows 资源管理器）
 *
 * 交互设计：
 *   - 单击：选中条目（高亮）
 *   - 双击 / 长按：弹出二级菜单（打开 / 重命名 / 删除 / 信息）
 *   - 顶部工具栏：返回上级 / 刷新 / 新建文件夹
 *   - 底部状态栏：条目数 + 剩余空间
 *
 * 字体：完整中日文字库 cjk_font_18（21,344 字形：CJK 2万字 + 假名 + 全角 + 拉丁）
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <sys/statvfs.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "app_resource.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "esp_heap_caps.h"
#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"
#include "ff.h"
#include "diskio_sdmmc.h"

#include "lvgl.h"
#include "filemgr.h"
#include "home.h"
#include "app_router.h"
#include "books.h"
#include "driver/jpeg_decode.h"
#include "esp_heap_caps.h"

static const char *TAG = "filemgr";

/* 大块内存优先用 PSRAM */
static void *ps_malloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
    return p ? p : malloc(n);
}

LV_FONT_DECLARE(cjk_font_24);

/* ---------------- SD 卡引脚 ---------------- */
#define PIN_SD_CLK   GPIO_NUM_24
#define PIN_SD_CMD   GPIO_NUM_25
#define PIN_SD_D0    GPIO_NUM_20
#define PIN_SD_D1    GPIO_NUM_21
#define PIN_SD_D2    GPIO_NUM_22
#define PIN_SD_D3    GPIO_NUM_23

#define MOUNT_POINT   "/sdcard"
#define MAX_ENTRIES   1000
#define PATH_MAX_LEN  512
#define TEXT_PREVIEW_MAX  (4 * 1024)   /* 文本预览上限，过长 LVGL 排版会卡 */

/* 界面尺寸（屏 460x460） */
#define TOOLBAR_H     92
#define STATUSBAR_H   46
#define ROW_H         74
#define PAGE_SIZE     40
#define BTN_H         66

/* 配色（仿 Windows 深色） */
#define C_BG        lv_color_hex(0x0b0f14)
#define C_BAR       lv_color_hex(0x1a222c)
#define C_TEXT      lv_color_hex(0xe6edf3)
#define C_MUTED     lv_color_hex(0x8b949e)
#define C_ACCENT    lv_color_hex(0x2f81f7)
#define C_SEL       lv_color_hex(0x1f3a5f)
#define C_DANGER    lv_color_hex(0xb62324)

typedef struct {
    char name[256];
    bool is_dir;
    uint32_t size;
} entry_t;

static char s_cwd[PATH_MAX_LEN] = MOUNT_POINT;
static entry_t *s_entries = NULL;
static int s_entry_count = 0;
static bool s_sd_ok = false;
static int s_selected = -1;
static bool s_suppress_click = false;

static lv_obj_t *s_root = NULL;   /* 文件管理器根容器（可整体隐藏） */
static lv_obj_t *s_list = NULL;
static lv_obj_t *s_path_label = NULL;
static lv_obj_t *s_status_label = NULL;
static lv_obj_t *s_modal = NULL;
static lv_obj_t *s_input_ta = NULL;

extern bool example_lvgl_lock(int timeout_ms);
extern void example_lvgl_unlock(void);

/* ---------------- 工具 ---------------- */
static void fmt_size(char *buf, size_t len, uint64_t bytes)
{
    if (bytes < 1024) {
        snprintf(buf, len, "%llu B", (unsigned long long)bytes);
    } else if (bytes < 1024 * 1024) {
        snprintf(buf, len, "%.0f KB", (double)bytes / 1024.0);
    } else if (bytes < 1024UL * 1024 * 1024) {
        snprintf(buf, len, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    } else {
        snprintf(buf, len, "%.2f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
    }
}

static void join_path(char *out, size_t len, const char *dir, const char *name)
{
    snprintf(out, len, "%.340s/%.150s", dir, name);
}

/* 递归套用中文字体 */
static void apply_cjk(lv_obj_t *obj)
{
    if (!obj) {
        return;
    }
    lv_obj_set_style_text_font(obj, &cjk_font_24, 0);
    uint32_t n = lv_obj_get_child_cnt(obj);
    for (uint32_t i = 0; i < n; i++) {
        apply_cjk(lv_obj_get_child(obj, i));
    }
}


/* 给某个子树单独设置字体（键盘按键含 LVGL 符号，需用 Montserrat） */
static void apply_font_to(lv_obj_t *obj, const lv_font_t *font)
{
    if (!obj) {
        return;
    }
    lv_obj_set_style_text_font(obj, font, 0);
    uint32_t n = lv_obj_get_child_cnt(obj);
    for (uint32_t i = 0; i < n; i++) {
        apply_font_to(lv_obj_get_child(obj, i), font);
    }
}

/* ---------------- 目录读取 ---------------- */
static int cmp_entry(const void *a, const void *b)
{
    const entry_t *x = (const entry_t *)a;
    const entry_t *y = (const entry_t *)b;
    if (x->is_dir != y->is_dir) {
        return x->is_dir ? -1 : 1;
    }
    return strcasecmp(x->name, y->name);
}

static int load_dir(const char *path)
{
    s_entry_count = 0;
    DIR *d = opendir(path);
    if (!d) {
        return -1;
    }
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL && s_entry_count < MAX_ENTRIES) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        /* 隐藏系统配置目录（/sdcard/config），防止误删 Wi-Fi / 蓝牙配置 */
        if (strcmp(path, MOUNT_POINT) == 0 && strcmp(ent->d_name, "config") == 0) {
            continue;
        }
        entry_t *e = &s_entries[s_entry_count];
        snprintf(e->name, sizeof(e->name), "%s", ent->d_name);
        char full[PATH_MAX_LEN * 2];
        join_path(full, sizeof(full), path, ent->d_name);
        struct stat st;
        if (stat(full, &st) == 0) {
            e->is_dir = S_ISDIR(st.st_mode);
            e->size = (uint32_t)st.st_size;
        } else {
            e->is_dir = false;
            e->size = 0;
        }
        s_entry_count++;
    }
    closedir(d);
    qsort(s_entries, s_entry_count, sizeof(entry_t), cmp_entry);
    return s_entry_count;
}

/* ---------------- 前向声明 ---------------- */
static int refresh_ui(void);
static void show_info(const char *title, const char *text);
static void show_confirm(const char *text, void (*on_ok)(void *), void *user);
static void show_input(const char *title, const char *initial, void (*on_ok)(const char *));
static void open_entry(int idx);
static void show_menu(int idx);

/* ---------------- 对话框基础 ---------------- */
static void free_img_buffers(void);
static void free_text_buffers(void);

static lv_obj_t *s_text_box = NULL;
static lv_obj_t *s_text_canvas = NULL;
static lv_obj_t *s_text_lbl = NULL;
static lv_obj_t *s_text_pos = NULL;
static lv_obj_t *s_img_obj = NULL;
static lv_obj_t *s_img_box = NULL;

static void modal_close(void)
{
    if (s_modal) {
        lv_obj_del(s_modal);
        s_modal = NULL;
        s_input_ta = NULL;
    }
    /* 弹窗已删，这些指向其子对象的指针必须清空，否则下次会用到悬空指针 */
    s_text_box = NULL;
    s_text_canvas = NULL;
    s_text_lbl = NULL;
    s_text_pos = NULL;
    s_img_obj = NULL;
    s_img_box = NULL;
}

static lv_obj_t *modal_panel(int w, int h, const char *title)
{
    modal_close();
    s_modal = lv_obj_create(lv_scr_act());
    lv_obj_set_size(s_modal, w, h);
    lv_obj_center(s_modal);
    lv_obj_set_style_bg_color(s_modal, C_BAR, 0);
    lv_obj_set_style_border_color(s_modal, C_ACCENT, 0);
    lv_obj_set_style_border_width(s_modal, 2, 0);
    lv_obj_set_style_radius(s_modal, 14, 0);
    lv_obj_set_style_pad_all(s_modal, 10, 0);
    lv_obj_clear_flag(s_modal, LV_OBJ_FLAG_SCROLLABLE);

    if (title) {
        lv_obj_t *t = lv_label_create(s_modal);
        lv_label_set_text(t, title);
        lv_obj_set_style_text_color(t, C_ACCENT, 0);
        lv_obj_align(t, LV_ALIGN_TOP_LEFT, 4, 0);
    }
    return s_modal;
}

static lv_obj_t *mk_button(lv_obj_t *parent, const char *txt, int w, int h, lv_color_t color)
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

/* ---------------- 信息框 ---------------- */
static void img_close_cb(lv_event_t *e)
{
    (void)e;
    modal_close();
    free_img_buffers();
    free_text_buffers();
    lv_img_cache_invalidate_src(NULL);
}

static void info_close_cb(lv_event_t *e)
{
    (void)e;
    modal_close();
    /* 关闭预览/提示框时立刻归还大图与文本缓存 */
    free_img_buffers();
    free_text_buffers();
    lv_img_cache_invalidate_src(NULL);
}

static void show_info(const char *title, const char *text)
{
    lv_obj_t *m = modal_panel(400, 280, title);
    lv_obj_t *c = lv_label_create(m);
    lv_label_set_text(c, text);
    lv_label_set_long_mode(c, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(c, 360);
    lv_obj_set_style_text_color(c, C_TEXT, 0);
    lv_obj_align(c, LV_ALIGN_TOP_LEFT, 4, 40);

    lv_obj_t *ok = mk_button(m, "确定", 140, 52, C_ACCENT);
    lv_obj_align(ok, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_add_event_cb(ok, info_close_cb, LV_EVENT_CLICKED, NULL);
}

/* ---------------- 确认框 ---------------- */
static void (*s_confirm_cb)(void *) = NULL;
static void *s_confirm_user = NULL;

static void confirm_cb(lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_target(e);
    const char *txt = lv_label_get_text(lv_obj_get_child(b, 0));
    bool yes = (strcmp(txt, "删除") == 0);
    void (*cb)(void *) = s_confirm_cb;
    void *user = s_confirm_user;
    modal_close();
    if (yes && cb) {
        cb(user);
    }
}

static void show_confirm(const char *text, void (*on_ok)(void *), void *user)
{
    s_confirm_cb = on_ok;
    s_confirm_user = user;

    lv_obj_t *m = modal_panel(400, 280, "确认删除");
    lv_obj_t *c = lv_label_create(m);
    lv_label_set_text(c, text);
    lv_label_set_long_mode(c, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(c, 360);
    lv_obj_set_style_text_color(c, C_TEXT, 0);
    lv_obj_align(c, LV_ALIGN_TOP_LEFT, 4, 40);

    lv_obj_t *del = mk_button(m, "删除", 140, 52, C_DANGER);
    lv_obj_align(del, LV_ALIGN_BOTTOM_LEFT, 10, 0);
    lv_obj_add_event_cb(del, confirm_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *cancel = mk_button(m, "取消", 140, 52, lv_color_hex(0x30363d));
    lv_obj_align(cancel, LV_ALIGN_BOTTOM_RIGHT, -10, 0);
    lv_obj_add_event_cb(cancel, confirm_cb, LV_EVENT_CLICKED, NULL);
}

/* ---------------- 输入框（带明确确定/取消） ---------------- */
static void (*s_input_cb)(const char *) = NULL;

static void input_ok_cb(lv_event_t *e)
{
    (void)e;
    const char *txt = s_input_ta ? lv_textarea_get_text(s_input_ta) : "";
    char *copy = strdup(txt ? txt : "");
    void (*cb)(const char *) = s_input_cb;
    modal_close();
    if (cb) {
        cb(copy);
    }
    free(copy);
}

static void input_cancel_cb(lv_event_t *e)
{
    (void)e;
    modal_close();
}

static void show_input(const char *title, const char *initial, void (*on_ok)(const char *))
{
    s_input_cb = on_ok;

    lv_obj_t *m = modal_panel(460, 460, NULL);
    lv_obj_set_style_radius(m, 0, 0);
    lv_obj_set_style_border_width(m, 0, 0);
    lv_obj_set_style_bg_color(m, lv_color_hex(0x0d1117), 0);
    lv_obj_set_style_pad_all(m, 6, 0);

    lv_obj_t *t = lv_label_create(m);
    lv_label_set_text(t, title);
    lv_obj_set_style_text_color(t, C_ACCENT, 0);
    lv_obj_align(t, LV_ALIGN_TOP_LEFT, 6, 0);

    s_input_ta = lv_textarea_create(m);
    lv_obj_set_size(s_input_ta, 430, 58);
    lv_obj_align(s_input_ta, LV_ALIGN_TOP_MID, 0, 36);
    lv_textarea_set_one_line(s_input_ta, true);
    lv_textarea_set_text(s_input_ta, initial ? initial : "");

    lv_obj_t *ok = mk_button(m, "确定", 140, 56, C_ACCENT);
    lv_obj_align(ok, LV_ALIGN_TOP_LEFT, 6, 100);
    lv_obj_add_event_cb(ok, input_ok_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *cancel = mk_button(m, "取消", 140, 56, lv_color_hex(0x30363d));
    lv_obj_align(cancel, LV_ALIGN_TOP_RIGHT, -6, 100);
    lv_obj_add_event_cb(cancel, input_cancel_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *kb = lv_keyboard_create(m);
    lv_obj_set_size(kb, 448, 292);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(kb, s_input_ta);

    apply_cjk(m);
    /* 键盘按键含 LVGL 符号（退格/回车等），用 Montserrat 才能正常显示 */
    apply_font_to(kb, &lv_font_montserrat_16);

    /* 按键尽量占满格子，减少误触 */
    lv_obj_set_style_pad_all(kb, 2, 0);
    lv_obj_set_style_pad_row(kb, 3, 0);
    lv_obj_set_style_pad_column(kb, 3, 0);
}

/* ---------------- 文件操作 ---------------- */
static void do_delete(void *user)
{
    int idx = (int)(intptr_t)user;
    if (idx < 0 || idx >= s_entry_count) {
        return;
    }
    static char full[PATH_MAX_LEN * 2];
    join_path(full, sizeof(full), s_cwd, s_entries[idx].name);
    if (remove(full) != 0) {
        ESP_LOGW(TAG, "删除失败(非空?): %s", full);
    }
    s_selected = -1;
    refresh_ui();
}

static void do_mkdir(const char *name)
{
    if (!name || !name[0]) {
        return;
    }
    static char full[PATH_MAX_LEN * 2];
    if (name[0] == '/') {
        snprintf(full, sizeof(full), "%s", name);
    } else {
        join_path(full, sizeof(full), s_cwd, name);
    }
    mkdir(full, 0777);
    refresh_ui();
}

static void do_rename(const char *newpath)
{
    if (!newpath || !newpath[0] || s_selected < 0 || s_selected >= s_entry_count) {
        return;
    }
    static char oldpath[PATH_MAX_LEN * 2];
    join_path(oldpath, sizeof(oldpath), s_cwd, s_entries[s_selected].name);

    static char target[PATH_MAX_LEN * 2];
    if (newpath[0] == '/') {
        snprintf(target, sizeof(target), "%s", newpath);
    } else {
        join_path(target, sizeof(target), s_cwd, newpath);
    }
    rename(oldpath, target);
    s_selected = -1;
    refresh_ui();
}


/* ================= 文件预览 ================= */

static bool ext_is(const char *name, const char *ext)
{
    size_t l = strlen(name), e = strlen(ext);
    if (l <= e) {
        return false;
    }
    return strcasecmp(name + l - e, ext) == 0;
}

static bool is_text_file(const char *name)
{
    static const char *exts[] = {
        ".txt", ".log", ".md", ".csv", ".json", ".ini", ".cfg", ".conf",
        ".c", ".h", ".cpp", ".py", ".lua", ".js", ".xml", ".yml", ".yaml", ".sh", NULL
    };
    for (int i = 0; exts[i]; i++) {
        if (ext_is(name, exts[i])) {
            return true;
        }
    }
    return false;
}

static bool is_image_file(const char *name)
{
    return ext_is(name, ".bmp") || ext_is(name, ".png");
}

/* 文本预览：整文件预加载到 PSRAM，预计算分页表，翻页零 I/O */
#define TEXT_PAGE_BYTES   (4 * 1024)          /* 每页 4KB（canvas 渲染，滚动仍顺） */
#define TEXT_MAX_BYTES    (4 * 1024 * 1024)   /* 最大预加载 4MB */

static char  s_text_name[256];
static char *s_text_data = NULL;      /* 整个文件的 UTF-8 内容（PSRAM） */
static char *s_text_pagebuf = NULL;   /* 当前页显示缓冲 */
static long  s_text_len = 0;
static long *s_page_off = NULL;       /* 每页起始偏移 */
static int   s_page_cnt = 0;
static int   s_page_cur = 0;
static void     *s_canvas_buf = NULL;
static size_t    s_canvas_buf_sz = 0;
static int        s_page_dir = 0;   /* +1 下一页，-1 上一页 */

static void free_text_buffers(void)
{
    if (s_text_data) {
        heap_caps_free(s_text_data);
        s_text_data = NULL;
    }
    if (s_text_pagebuf) {
        heap_caps_free(s_text_pagebuf);
        s_text_pagebuf = NULL;
    }
    if (s_page_off) {
        heap_caps_free(s_page_off);
        s_page_off = NULL;
    }
    if (s_canvas_buf) {
        heap_caps_free(s_canvas_buf);
        s_canvas_buf = NULL;
    }
    s_canvas_buf_sz = 0;
    s_text_len = 0;
    s_page_cnt = 0;
    s_page_cur = 0;
}

/* 预计算分页：按屏幕高度切成固定大小的页（约 11 行/页） */
#define TEXT_BOX_H     (372)
#define TEXT_LINE_H    (cjk_font_24.line_height + 2)
#define TEXT_CANVAS_W  (420)

static void build_pages(void)
{
    s_page_cnt = 0;
    if (!s_text_data || s_text_len <= 0 || !s_page_off) {
        return;
    }
    long off = 0;
    while (off < s_text_len && s_page_cnt < (int)(TEXT_MAX_BYTES / 256) + 8) {
        s_page_off[s_page_cnt++] = off;
        int lines = 0;
        int max_lines = (TEXT_BOX_H - 8) / TEXT_LINE_H;
        const char *lp = s_text_data + off;
        while (*lp) {
            lv_coord_t lw = 0;
            uint32_t n = _lv_txt_get_next_line(lp, &cjk_font_24, 0, TEXT_CANVAS_W, &lw, LV_TEXT_FLAG_NONE);
            if (n == 0) {
                break;
            }
            lp += n;
            if (++lines >= max_lines) {
                break;
            }
        }
        off = (long)(lp - s_text_data);
    }
}

static void render_page(void)
{
    if (!s_text_data || s_page_cnt <= 0 || !s_text_box) {
        return;
    }
    if (s_page_cur < 0) {
        s_page_cur = 0;
    }
    if (s_page_cur >= s_page_cnt) {
        s_page_cur = s_page_cnt - 1;
    }
    if (!s_canvas_buf) {
        return;
    }

    long start = s_page_off[s_page_cur];
    long end = (s_page_cur + 1 < s_page_cnt) ? s_page_off[s_page_cur + 1] : s_text_len;
    long len = end - start;
    if (len > TEXT_PAGE_BYTES + 300) {
        len = TEXT_PAGE_BYTES + 300;
    }

    const int canvas_h = TEXT_BOX_H;

    if (!s_text_canvas) {
        s_text_canvas = lv_canvas_create(s_text_box);
        lv_canvas_set_buffer(s_text_canvas, s_canvas_buf, TEXT_CANVAS_W, canvas_h, LV_IMG_CF_TRUE_COLOR);
        lv_obj_set_size(s_text_canvas, TEXT_CANVAS_W, canvas_h);
        lv_obj_clear_flag(s_text_canvas, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_align(s_text_canvas, LV_ALIGN_TOP_LEFT, 0, 0);
    }
    lv_canvas_fill_bg(s_text_canvas, lv_color_hex(0x0d1117), LV_OPA_COVER);

    int64_t t0 = esp_timer_get_time();

    lv_draw_label_dsc_t dsc;
    lv_draw_label_dsc_init(&dsc);
    dsc.font = &cjk_font_24;
    dsc.color = C_TEXT;
    dsc.align = LV_TEXT_ALIGN_LEFT;
    dsc.line_space = 2;

    /* 逐行绘制：从本页起始偏移开始，画到屏幕放不下为止 */
    const char *lp = s_text_data + start;
    const char *limit = s_text_data + start + len;
    int y = 4;
    while (lp < limit && *lp && y < canvas_h - 4) {
        lv_coord_t lw = 0;
        uint32_t n = _lv_txt_get_next_line(lp, &cjk_font_24, 0, TEXT_CANVAS_W, &lw, LV_TEXT_FLAG_NONE);
        if (n == 0) {
            break;
        }
        char *tmp = s_text_pagebuf;
        size_t cp = n;
        if (cp > 512) {
            cp = 512;
        }
        memcpy(tmp, lp, cp);
        tmp[cp] = 0;
        lv_canvas_draw_text(s_text_canvas, 0, y, TEXT_CANVAS_W, &dsc, tmp);
        lp += n;
        y += TEXT_LINE_H;
    }

    lv_img_cache_invalidate_src(NULL);
    lv_obj_update_layout(s_text_box);
    lv_obj_invalidate(s_text_canvas);
    lv_obj_invalidate(s_text_box);

    char pos[128];
    snprintf(pos, sizeof(pos), "第 %d / %d 页   %ld 字节   %lldms",
             s_page_cur + 1, s_page_cnt, s_text_len,
             (long long)((esp_timer_get_time() - t0) / 1000));
    lv_label_set_text(s_text_pos, pos);
}


/* 滑动翻页：自己记录按下/松开坐标算滑动距离（LVGL 手势要求对象可滚动） */
static lv_coord_t s_swipe_y0 = 0;
static bool s_swipe_tracking = false;

static void text_swipe_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = lv_indev_get_act();
    if (!indev) {
        return;
    }
    lv_point_t p;
    lv_indev_get_point(indev, &p);

    if (code == LV_EVENT_PRESSED) {
        s_swipe_y0 = p.y;
        s_swipe_tracking = true;
    } else if (code == LV_EVENT_RELEASED) {
        if (!s_swipe_tracking) {
            return;
        }
        s_swipe_tracking = false;
        lv_coord_t dy = p.y - s_swipe_y0;
        if (dy < -40) {             /* 手指向上滑 -> 下一页 */
            if (s_page_cur < s_page_cnt - 1) {
                s_page_cur++;
                render_page();
            }
        } else if (dy > 40) {       /* 手指向下滑 -> 上一页 */
            if (s_page_cur > 0) {
                s_page_cur--;
                render_page();
            }
        } else if (s_text_box) {    /* 单击：左半屏上一页，右半屏下一页 */
            lv_area_t a;
            lv_obj_get_coords(s_text_box, &a);
            lv_coord_t mid = (a.x1 + a.x2) / 2;
            if (p.x < mid) {
                if (s_page_cur > 0) {
                    s_page_cur--;
                    render_page();
                }
            } else {
                if (s_page_cur < s_page_cnt - 1) {
                    s_page_cur++;
                    render_page();
                }
            }
        }
    }
}

static void text_page_cb(lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_target(e);
    const char *txt = lv_label_get_text(lv_obj_get_child(b, 0));

    if (strcmp(txt, "上一页") == 0) {
        if (s_page_cur > 0) {
            s_page_cur--;
            render_page();
        }
    } else if (strcmp(txt, "下一页") == 0) {
        if (s_page_cur < s_page_cnt - 1) {
            s_page_cur++;
            render_page();
        }
    } else if (strcmp(txt, "关闭") == 0) {
        s_text_lbl = NULL;
        s_text_pos = NULL;
        modal_close();
        free_text_buffers();
    }
}

static void show_text_file(const char *path, const char *name)
{
    snprintf(s_text_name, sizeof(s_text_name), "%s", name);

    FILE *fp = resource_open(path);
    if (!fp) {
        show_info("无法打开", name);
        return;
    }
    fseek(fp, 0, SEEK_END);
    long fsz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (fsz <= 0) {
        fclose(fp);
        show_info("文本预览", "空文件");
        return;
    }

    long load = (fsz > TEXT_MAX_BYTES) ? TEXT_MAX_BYTES : fsz;

    /* 一次性读入 PSRAM */
    char *nbuf = ps_malloc(load + 1);
    if (!nbuf) {
        fclose(fp);
        show_info("文本预览", "内存不足");
        return;
    }
    size_t rd = fread(nbuf, 1, load, fp);
    fclose(fp);
    nbuf[rd] = 0;

    if (s_text_data) {
        heap_caps_free(s_text_data);
    }
    s_text_data = nbuf;
    s_text_len = (long)rd;

    /* 去掉 UTF-8 BOM */
    if (s_text_len >= 3 && (uint8_t)s_text_data[0] == 0xEF &&
        (uint8_t)s_text_data[1] == 0xBB && (uint8_t)s_text_data[2] == 0xBF) {
        memmove(s_text_data, s_text_data + 3, s_text_len - 3);
        s_text_len -= 3;
        s_text_data[s_text_len] = 0;
    }

    if (!s_page_off) {
        s_page_off = ps_malloc(sizeof(long) * ((TEXT_MAX_BYTES / 256) + 16));   /* 一屏一页，最多 ~16000 页 */
        if (!s_page_off) {
            show_info("文本预览", "内存不足");
            return;
        }
    }
    if (!s_canvas_buf) {
        s_canvas_buf = ps_malloc(TEXT_CANVAS_W * TEXT_BOX_H * 2);
        if (!s_canvas_buf) {
            show_info("文本预览", "内存不足");
            return;
        }
    }
    if (!s_text_pagebuf) {
        s_text_pagebuf = ps_malloc(1024);
        if (!s_text_pagebuf) {
            show_info("文本预览", "内存不足");
            return;
        }
    }

    build_pages();
    s_page_cur = 0;

    ESP_LOGI(TAG, "文本已载入 %ld 字节，%d 页，psram 剩余 %u",
             s_text_len, s_page_cnt,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    /* ---------- 界面 ---------- */
    lv_obj_t *m = modal_panel(460, 460, NULL);
    lv_obj_set_style_radius(m, 0, 0);
    lv_obj_set_style_border_width(m, 0, 0);
    lv_obj_set_style_pad_all(m, 6, 0);

    lv_obj_t *title = lv_label_create(m);
    lv_obj_set_style_text_font(title, &cjk_font_24, 0);
    /* 文本文件名不滚动，直接裁掉超出部分 */
    lv_label_set_long_mode(title, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(title, 330);
    lv_obj_set_height(title, LV_SIZE_CONTENT);
    lv_obj_set_style_text_color(title, C_ACCENT, 0);
    lv_label_set_text(title, name);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 2, -4);

    lv_obj_t *close = mk_button(m, "关闭", 56, 30, lv_color_hex(0x30363d));
    lv_obj_align(close, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_add_event_cb(close, text_page_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *box = lv_obj_create(m);
    s_text_box = box;
    lv_obj_set_size(box, 444, TEXT_BOX_H + 8);
    lv_obj_align(box, LV_ALIGN_TOP_MID, 0, 34);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);   /* 每页正好一屏，无需滚动 */
    lv_obj_add_flag(box, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(box, text_swipe_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(box, text_swipe_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_set_style_bg_color(box, lv_color_hex(0x0d1117), 0);
    lv_obj_set_style_border_width(box, 0, 0);
    lv_obj_set_style_pad_all(box, 6, 0);

    lv_obj_set_style_pad_all(box, 0, 0);
    /* 文本用 canvas 渲染（见 render_page），这里不再创建 label */

    s_text_pos = lv_label_create(m);
    lv_label_set_text(s_text_pos, "--");
    lv_obj_set_style_text_color(s_text_pos, C_MUTED, 0);
    lv_obj_align(s_text_pos, LV_ALIGN_BOTTOM_LEFT, 4, -8);

    lv_obj_t *prev = mk_button(m, "上一页", 96, 42, lv_color_hex(0x21262d));
    lv_obj_align(prev, LV_ALIGN_BOTTOM_MID, -60, -4);
    lv_obj_add_event_cb(prev, text_page_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *next = mk_button(m, "下一页", 96, 42, C_ACCENT);
    lv_obj_align(next, LV_ALIGN_BOTTOM_MID, 60, -4);
    lv_obj_add_event_cb(next, text_page_cb, LV_EVENT_CLICKED, NULL);

    apply_cjk(m);
    s_page_dir = 1;
    render_page();
}

/* 读 PNG 尺寸（IHDR），失败返回 false */
static bool png_get_size(const char *path, uint32_t *w, uint32_t *h)
{
    FILE *fp = resource_open(path);
    if (!fp) {
        return false;
    }
    uint8_t hdr[33];
    size_t n = fread(hdr, 1, sizeof(hdr), fp);
    fclose(fp);
    if (n < 24 || hdr[0] != 0x89 || hdr[1] != 'P' || hdr[2] != 'N' || hdr[3] != 'G') {
        return false;
    }
    *w = ((uint32_t)hdr[16] << 24) | ((uint32_t)hdr[17] << 16) | ((uint32_t)hdr[18] << 8) | hdr[19];
    *h = ((uint32_t)hdr[20] << 24) | ((uint32_t)hdr[21] << 16) | ((uint32_t)hdr[22] << 8) | hdr[23];
    return true;
}

/* 图片预览：用 LVGL 自带 BMP/PNG 解码器（POSIX FS，盘符 S:） */
static void show_image_file(const char *path, const char *name)
{
    lv_obj_t *m = modal_panel(460, 460, NULL);
    lv_obj_set_style_radius(m, 0, 0);
    lv_obj_set_style_border_width(m, 0, 0);
    lv_obj_set_style_pad_all(m, 4, 0);

    lv_obj_t *title = lv_label_create(m);
    lv_label_set_text(title, name);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_obj_set_width(title, 380);
    lv_obj_set_style_text_color(title, C_ACCENT, 0);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 4, 0);

    lv_obj_t *close = mk_button(m, "关闭", 70, 34, lv_color_hex(0x30363d));
    lv_obj_align(close, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_add_event_cb(close, info_close_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *box = lv_obj_create(m);
    lv_obj_set_size(box, 452, 412);
    lv_obj_align(box, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(box, lv_color_hex(0x0d1117), 0);
    lv_obj_set_style_border_width(box, 0, 0);
    lv_obj_set_style_pad_all(box, 0, 0);

    ESP_LOGI(TAG, "预览图片 heap=%u psram=%u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    /* PNG 解码需要 4 字节/像素的 ARGB8888，先按尺寸拦截过大图片 */
    if (ext_is(name, ".png")) {
        uint32_t pw = 0, ph = 0;
        if (png_get_size(path, &pw, &ph)) {
            uint64_t need = (uint64_t)pw * ph * 4;
            uint64_t avail = heap_caps_get_free_size(MALLOC_CAP_SPIRAM) +
                             heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
            ESP_LOGI(TAG, "PNG %lux%lu 需要约 %lu MB，可用 %lu MB",
                     (unsigned long)pw, (unsigned long)ph,
                     (unsigned long)(need / 1024 / 1024), (unsigned long)(avail / 1024 / 1024));
            if (need > avail * 7 / 10) {
                char msg[192];
                snprintf(msg, sizeof(msg),
                         "图片过大：%lux%lu\n\nPNG 解码需约 %lu MB，当前可用约 %lu MB\n请先缩小或改用 JPEG",
                         (unsigned long)pw, (unsigned long)ph,
                         (unsigned long)(need / 1024 / 1024), (unsigned long)(avail / 1024 / 1024));
                modal_close();
                show_info("图片过大", msg);
                return;
            }
        }
    }

    /* 路径前缀 S: 对应 LV_USE_FS_POSIX */
    char src[PATH_MAX_LEN + 8];
    snprintf(src, sizeof(src), "S:%.500s", path);

    lv_obj_t *img = lv_img_create(box);
    lv_img_cache_invalidate_src(NULL);
    lv_img_set_src(img, src);
    lv_obj_center(img);

    if (lv_img_get_src(img) == NULL) {
        lv_obj_t *err = lv_label_create(box);
        lv_label_set_text(err, "无法解码该图片");
        lv_obj_set_style_text_color(err, C_DANGER, 0);
        lv_obj_center(err);
    }
    apply_cjk(m);
}

/* ---------- 硬件 JPEG 解码预览（S31 内置 JPEG 编解码器） ---------- */
#define JPEG_MAX_OUT_BYTES   (8 * 1024 * 1024)   /* ≈400 万像素 RGB565 */

static uint8_t *s_img_file_buf = NULL;
static uint8_t *s_img_out_buf = NULL;
static uint8_t *s_img_scaled = NULL;    /* 缩放后的显示缓冲（100% 时不用） */
static uint32_t s_img_w = 0, s_img_h = 0;
static int      s_img_zoom = 256;       /* 256 = 100% */
static lv_img_dsc_t s_img_dsc;

static void free_img_buffers(void)
{
    if (s_img_file_buf) {
        heap_caps_free(s_img_file_buf);
        s_img_file_buf = NULL;
    }
    if (s_img_out_buf) {
        heap_caps_free(s_img_out_buf);
        s_img_out_buf = NULL;
    }
    if (s_img_scaled) {
        heap_caps_free(s_img_scaled);
        s_img_scaled = NULL;
    }
    s_img_obj = NULL;
    s_img_box = NULL;
}


/* 扫描 JPEG 的 SOF 标记，判断是否为渐进式（硬件解码器通常不支持） */
static int jpeg_sof_type(const uint8_t *d, size_t n)
{
    for (size_t i = 0; i + 9 < n; i++) {
        if (d[i] != 0xFF) {
            continue;
        }
        uint8_t m = d[i + 1];
        if (m == 0xC0 || m == 0xC1 || m == 0xC2 || m == 0xC3) {
            return m;   /* 0xC0 基线, 0xC2 渐进 */
        }
    }
    return 0;
}


typedef struct {
    int  marker;      /* 0xC0 基线 ... */
    int  width;
    int  height;
    int  nf;          /* 组件数：1=灰度, 3=YUV */
    int  h0, v0;      /* 第一个组件的采样因子 */
} jpeg_sof_info_t;

/* 自行遍历 JPEG 段，取 SOF 信息（硬件解码器拒绝时用于给出明确原因） */
static bool jpeg_parse_sof(const uint8_t *d, size_t n, jpeg_sof_info_t *out)
{
    memset(out, 0, sizeof(*out));
    size_t i = 2;               /* 跳过 SOI */
    while (i + 4 < n) {
        if (d[i] != 0xFF) {
            i++;
            continue;
        }
        uint8_t m = d[i + 1];
        if (m == 0xD8 || m == 0xD9) {
            i += 2;
            continue;
        }
        if (m == 0xFF) {
            i++;
            continue;
        }
        if (m == 0x00) {
            i += 2;
            continue;
        }
        uint16_t len = ((uint16_t)d[i + 2] << 8) | d[i + 3];
        if (m >= 0xC0 && m <= 0xC3) {
            if (i + 9 + 3 > n) {
                return false;
            }
            out->marker = m;
            out->height = ((uint16_t)d[i + 5] << 8) | d[i + 6];
            out->width  = ((uint16_t)d[i + 7] << 8) | d[i + 8];
            out->nf     = d[i + 9];
            if (out->nf >= 1 && i + 12 < n) {
                /* 分量描述: Ci(1) + HiVi(1) + Tq(1)，采样字节在 i+11 */
                out->h0 = (d[i + 11] >> 4) & 0x0F;
                out->v0 = d[i + 11] & 0x0F;
            }
            return true;
        }
        if (len < 2) {
            return false;
        }
        i += 2 + len;
    }
    return false;
}


/* 找到 SOF 中高度字段的文件内偏移，失败返回 0 */
static size_t jpeg_find_sof_height_offset(const uint8_t *d, size_t n)
{
    size_t i = 2;
    while (i + 4 < n) {
        if (d[i] != 0xFF) {
            i++;
            continue;
        }
        uint8_t m = d[i + 1];
        if (m == 0xFF) {
            i++;
            continue;
        }
        if (m == 0xD8 || m == 0xD9 || m == 0x00) {
            i += 2;
            continue;
        }
        uint16_t len = ((uint16_t)d[i + 2] << 8) | d[i + 3];
        if (m >= 0xC0 && m <= 0xC3) {
            return i + 5;   /* 高度字段起点（标记2 + 长度2 + 精度1） */
        }
        if (len < 2) {
            return 0;
        }
        i += 2 + len;
    }
    return 0;
}


/* ---------------- 图片缩放（软件最近邻） ---------------- */
static void img_apply_zoom(int zoom)
{
    if (!s_img_obj || s_img_w == 0) {
        return;
    }
    if (zoom < 32) {
        zoom = 32;
    }
    if (zoom > 512) {
        zoom = 512;
    }
    uint32_t sw = (uint32_t)((uint64_t)s_img_w * zoom / 256);
    uint32_t sh = (uint32_t)((uint64_t)s_img_h * zoom / 256);
    if (sw < 1) sw = 1;
    if (sh < 1) sh = 1;

    uint8_t *data = NULL;
    if (zoom == 256) {
        data = s_img_out_buf;
        if (s_img_scaled) {
            heap_caps_free(s_img_scaled);
            s_img_scaled = NULL;
        }
    } else {
        size_t need = (size_t)sw * sh * 2;
        if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < need + 512 * 1024) {
            show_info("缩放", "PSRAM 不足，无法按此比例显示");
            return;
        }
        uint8_t *nb = ps_malloc(need);
        if (!nb) {
            return;
        }
        for (uint32_t yy = 0; yy < sh; yy++) {
            uint32_t sy = (uint32_t)((uint64_t)yy * s_img_h / sh);
            for (uint32_t xx = 0; xx < sw; xx++) {
                uint32_t sx = (uint32_t)((uint64_t)xx * s_img_w / sw);
                const uint8_t *sp = s_img_out_buf + ((size_t)sy * s_img_w + sx) * 2;
                uint8_t *dp = nb + ((size_t)yy * sw + xx) * 2;
                dp[0] = sp[0];
                dp[1] = sp[1];
            }
        }
        if (s_img_scaled) {
            heap_caps_free(s_img_scaled);
        }
        s_img_scaled = nb;
        data = nb;
    }

    s_img_zoom = zoom;
    s_img_dsc.header.w = sw;
    s_img_dsc.header.h = sh;
    s_img_dsc.data_size = sw * sh * 2;
    s_img_dsc.data = data;

    lv_img_cache_invalidate_src(NULL);
    lv_obj_set_size(s_img_obj, sw, sh);
    lv_img_set_src(s_img_obj, &s_img_dsc);
    lv_obj_align(s_img_obj, LV_ALIGN_TOP_LEFT, 0, 0);
}

static void img_zoom_cb(lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_target(e);
    const char *txt = lv_label_get_text(lv_obj_get_child(b, 0));

    if (strcmp(txt, "放大") == 0) {
        img_apply_zoom(s_img_zoom * 5 / 4);
    } else if (strcmp(txt, "缩小") == 0) {
        img_apply_zoom(s_img_zoom * 4 / 5);
    } else if (strcmp(txt, "适应") == 0) {
        if (s_img_box && s_img_w) {
            lv_coord_t bw = lv_obj_get_width(s_img_box) - 4;
            lv_coord_t bh = lv_obj_get_height(s_img_box) - 4;
            int zx = (int)((uint64_t)bw * 256 / s_img_w);
            int zy = (int)((uint64_t)bh * 256 / s_img_h);
            int z = (zx < zy) ? zx : zy;
            if (z > 256) {
                z = 256;
            }
            img_apply_zoom(z);
        }
    } else if (strcmp(txt, "1:1") == 0) {
        img_apply_zoom(256);
    }
}

static void show_jpeg_file(const char *path, const char *name)
{
    modal_close();
    free_img_buffers();

    FILE *fp = resource_open(path);
    if (!fp) {
        show_info("无法打开", name);
        return;
    }
    fseek(fp, 0, SEEK_END);
    long fsz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (fsz <= 0 || fsz > 8 * 1024 * 1024) {
        fclose(fp);
        show_info("JPEG 预览", "文件过大或为空");
        return;
    }

    jpeg_decode_memory_alloc_cfg_t in_cfg = {
        .buffer_direction = JPEG_DEC_ALLOC_INPUT_BUFFER,
    };
    size_t in_alloc = 0;
    s_img_file_buf = (uint8_t *)jpeg_alloc_decoder_mem(fsz, &in_cfg, &in_alloc);
    if (!s_img_file_buf) {
        fclose(fp);
        show_info("JPEG 预览", "内存不足");
        return;
    }
    size_t rd = fread(s_img_file_buf, 1, fsz, fp);
    fclose(fp);
    if (rd != (size_t)fsz) {
        free_img_buffers();
        show_info("JPEG 预览", "读取失败");
        return;
    }

    int sof = jpeg_sof_type(s_img_file_buf, fsz);
    if (sof == 0xC2) {
        free_img_buffers();
        show_info("JPEG 预览",
                  "这是「渐进式 JPEG」，S31 硬件解码器不支持。\n\n"
                  "请在电脑上另存为「基线(Baseline) JPEG」再试，\n"
                  "或用画图/看图软件重新保存一次即可。");
        return;
    }
    if (sof == 0xC3) {
        free_img_buffers();
        show_info("JPEG 预览", "无损 JPEG（SOF3）不支持");
        return;
    }

    /* 自己解析 SOF，硬件拒绝时能给出准确原因 */
    jpeg_sof_info_t sof_info;
    jpeg_parse_sof(s_img_file_buf, fsz, &sof_info);

    jpeg_decode_picture_info_t info = {0};
    esp_err_t e = jpeg_decoder_get_info(s_img_file_buf, fsz, &info);
    if (e != ESP_OK) {
        free_img_buffers();
        show_info("JPEG 预览", "不是有效的 JPEG");
        return;
    }

    uint32_t w = info.width, h = info.height;

    /* 硬件限制：宽*高 必须能被 8 整除。不满足时把高度向下取整到 8 的倍数再试
       （仅裁掉最下面不到 8 行，其余内容不受影响） */
    if (((uint64_t)w * h) % 8 != 0) {
        size_t hoff = jpeg_find_sof_height_offset(s_img_file_buf, fsz);
        uint32_t h2 = h & ~7u;
        if (hoff && h2 >= 8) {
            s_img_file_buf[hoff]     = (uint8_t)(h2 >> 8);
            s_img_file_buf[hoff + 1] = (uint8_t)(h2 & 0xFF);

            /* 重新读一次尺寸（此时应已满足 8 的倍数） */
            jpeg_decode_picture_info_t info2 = {0};
            if (jpeg_decoder_get_info(s_img_file_buf, fsz, &info2) == ESP_OK) {
                w = info2.width;
                h = info2.height;
                ESP_LOGI(TAG, "JPEG 高度已从 %lu 裁到 %lu（满足 8 的倍数）",
                         (unsigned long)info2.width, (unsigned long)h);
            }
        }
        if (((uint64_t)w * h) % 8 != 0) {
            char msg[224];
            snprintf(msg, sizeof(msg),
                     "S31 硬件 JPEG 解码器要求：\n宽×高 必须是 8 的倍数\n\n当前 %lux%lu\n\n"
                     "请用电脑把图片缩小或重新保存后试",
                     (unsigned long)w, (unsigned long)h);
            free_img_buffers();
            show_info("图片尺寸不支持", msg);
            return;
        }
    }

    /* 硬件按 MCU 对齐输出：先算出 MCU 尺寸 */
    uint32_t mcu_w = 8, mcu_h = 8;
    if (sof_info.nf == 1) {
        mcu_w = 8; mcu_h = 8;
    } else if (sof_info.h0 == 2 && sof_info.v0 == 2) {
        mcu_w = 16; mcu_h = 16;      /* 4:2:0 */
    } else if (sof_info.h0 == 2 && sof_info.v0 == 1) {
        mcu_w = 16; mcu_h = 8;       /* 4:2:2 */
    } else {
        mcu_w = 8; mcu_h = 8;        /* 4:4:4 */
    }
    uint32_t aw = (w + mcu_w - 1) / mcu_w * mcu_w;
    uint32_t ah = (h + mcu_h - 1) / mcu_h * mcu_h;
    ESP_LOGI(TAG, "JPEG %lux%lu h0=%d v0=%d MCU=%ux%u 对齐 %lux%lu",
             (unsigned long)w, (unsigned long)h, sof_info.h0, sof_info.v0,
             (unsigned)mcu_w, (unsigned)mcu_h, (unsigned long)aw, (unsigned long)ah);

    /* 灰度 JPEG：硬件必须以 GRAY 输出，再自己转成 RGB565 */
    bool is_gray = (sof_info.nf == 1);
    uint32_t gray_out_size = 0;
    uint8_t *gray_buf = NULL;

    if (is_gray) {
        gray_out_size = aw * ah;
        gray_buf = heap_caps_malloc(gray_out_size, MALLOC_CAP_SPIRAM);
        if (!gray_buf) {
            free_img_buffers();
            show_info("JPEG 预览", "灰度缓冲分配失败");
            return;
        }
    }
    /* 缓冲按 MCU 对齐后的尺寸分配（硬件实际输出就是这个大小） */
    uint32_t out_size = aw * ah * 2;
    /* 驱动要求 outbuf_size 必须按 cache line 对齐（否则 ESP_ERR_INVALID_ARG） */
    out_size = (out_size + 127u) & ~127u;
    if (out_size > JPEG_MAX_OUT_BYTES) {
        char msg[160];
        snprintf(msg, sizeof(msg), "图片过大：%lux%lu（%lu 万像素）\n\nRGB565 需 %lu MB，上限 8MB（约 400 万像素）\n请先用电脑缩小",
                 (unsigned long)w, (unsigned long)h,
                 (unsigned long)((uint64_t)w * h / 10000),
                 (unsigned long)(out_size / 1024 / 1024));
        free_img_buffers();
        show_info("JPEG 预览", msg);
        return;
    }

    /* 官方分配函数：保证 DMA 对齐与 cache 属性 */
    jpeg_decode_memory_alloc_cfg_t mem_cfg = {
        .buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER,
    };
    size_t alloc_sz = 0;
    if (is_gray) {
        s_img_out_buf = gray_buf;   /* 先解成灰度，稍后转 RGB565 */
        alloc_sz = gray_out_size;
    } else {
        s_img_out_buf = (uint8_t *)jpeg_alloc_decoder_mem(out_size, &mem_cfg, &alloc_sz);
    }
    if (!s_img_out_buf) {
        free_img_buffers();
        show_info("JPEG 预览", "解码缓冲分配失败");
        return;
    }

    jpeg_decode_engine_cfg_t eng = { .intr_priority = 0, .timeout_ms = 3000 };
    jpeg_decoder_handle_t dec = NULL;
    e = jpeg_new_decoder_engine(&eng, &dec);
    if (e != ESP_OK) {
        free_img_buffers();
        show_info("JPEG 预览", "解码引擎创建失败");
        return;
    }

    jpeg_decode_cfg_t cfg = {
        .output_format = is_gray ? JPEG_DECODE_OUT_FORMAT_GRAY : JPEG_DECODE_OUT_FORMAT_RGB565,
        .rgb_order = JPEG_DEC_RGB_ELEMENT_ORDER_BGR,
        .conv_std = JPEG_YUV_RGB_CONV_STD_BT601,
    };
    uint32_t got = 0;
    e = jpeg_decoder_process(dec, &cfg, s_img_file_buf, fsz, s_img_out_buf, out_size, &got);
    jpeg_del_decoder_engine(dec);

    if (e != ESP_OK || got == 0) {
        if (gray_buf) {
            heap_caps_free(gray_buf);
            s_img_out_buf = NULL;
        }
        ESP_LOGE(TAG, "JPEG 解码失败 err=%s sof=0x%02X got=%lu (w=%lu h=%lu need=%lu)",
                 esp_err_to_name(e), sof, (unsigned long)got,
                 (unsigned long)w, (unsigned long)h, (unsigned long)out_size);
        char msg[160];
        snprintf(msg, sizeof(msg), "解码失败\n\n错误：%s\nSOF标记：0x%02X\n尺寸：%lux%lu\n需要缓冲：%lu 字节",
                 esp_err_to_name(e), sof, (unsigned long)w, (unsigned long)h, (unsigned long)out_size);
        free_img_buffers();
        show_info("JPEG 预览", msg);
        return;
    }

    if (is_gray) {
        /* 灰度 -> RGB565：每像素 1 字节变成 2 字节 */
        s_img_out_buf = heap_caps_malloc((size_t)w * h * 2, MALLOC_CAP_SPIRAM);
        if (!s_img_out_buf) {
            heap_caps_free(gray_buf);
            free_img_buffers();
            show_info("JPEG 预览", "灰度转换缓冲失败");
            return;
        }
        for (uint32_t yy = 0; yy < h; yy++) {
            for (uint32_t xx = 0; xx < w; xx++) {
                uint8_t g = gray_buf[yy * w + xx];
                uint16_t c = (uint16_t)(((g >> 3) << 11) | ((g >> 2) << 5) | (g >> 3));
                s_img_out_buf[(yy * w + xx) * 2] = (uint8_t)(c & 0xFF);
                s_img_out_buf[(yy * w + xx) * 2 + 1] = (uint8_t)(c >> 8);
            }
        }
        heap_caps_free(gray_buf);
        got = w * h * 2;
    }

    /* 解码输出带宽是 aw（MCU 对齐），这里原地压缩成 w 宽 */
    if (aw != w) {
        for (uint32_t y = 0; y < h; y++) {
            memmove(s_img_out_buf + (size_t)y * w * 2,
                    s_img_out_buf + (size_t)y * aw * 2,
                    (size_t)w * 2);
        }
        got = w * h * 2;
    }

#if LV_COLOR_16_SWAP
    /* LVGL 配置为 16 位色字节交换，硬件输出的 RGB565 需交换高低字节 */
    {
        uint8_t *p2 = s_img_out_buf;
        for (uint32_t i = 0; i + 1 < got; i += 2) {
            uint8_t t = p2[i];
            p2[i] = p2[i + 1];
            p2[i + 1] = t;
        }
    }
#endif

    s_img_dsc.header.always_zero = 0;
    s_img_dsc.header.w = w;
    s_img_dsc.header.h = h;
    s_img_dsc.header.cf = LV_IMG_CF_TRUE_COLOR;
    s_img_dsc.data_size = got;
    s_img_dsc.data = s_img_out_buf;

    lv_obj_t *m = modal_panel(460, 460, NULL);
    lv_obj_set_style_radius(m, 0, 0);
    lv_obj_set_style_border_width(m, 0, 0);
    lv_obj_set_style_pad_all(m, 4, 0);

    lv_obj_t *title = lv_label_create(m);
    lv_obj_set_style_text_font(title, &cjk_font_24, 0);
    /* 文件名过长时循环滚动显示 */
    lv_label_set_long_mode(title, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_width(title, 360);
    lv_obj_set_height(title, LV_SIZE_CONTENT);
    lv_obj_set_style_text_color(title, C_ACCENT, 0);
    lv_label_set_text(title, name);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 4, 0);

    lv_obj_t *close = mk_button(m, "关闭", 70, 34, lv_color_hex(0x30363d));
    lv_obj_align(close, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_add_event_cb(close, img_close_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *box = lv_obj_create(m);
    lv_obj_set_size(box, 452, 366);
    lv_obj_align(box, LV_ALIGN_TOP_MID, 0, 32);
    lv_obj_set_style_bg_color(box, lv_color_hex(0x0d1117), 0);
    lv_obj_set_style_border_width(box, 0, 0);
    lv_obj_set_style_pad_all(box, 0, 0);
    s_img_box = box;

    lv_obj_t *img = lv_img_create(box);
    lv_img_cache_invalidate_src(NULL);
    lv_img_set_src(img, &s_img_dsc);
    lv_obj_set_size(img, w, h);
    lv_obj_align(img, LV_ALIGN_TOP_LEFT, 0, 0);
    s_img_obj = img;
    s_img_w = w;
    s_img_h = h;

    /* 缩放按钮 */
    const char *zbtn[] = {"放大", "缩小", "适应", "1:1"};
    for (int i = 0; i < 4; i++) {
        lv_obj_t *zb = mk_button(m, zbtn[i], 100, 44, lv_color_hex(0x21262d));
        lv_obj_align(zb, LV_ALIGN_BOTTOM_LEFT, 4 + i * 108, -4);
        lv_obj_add_event_cb(zb, img_zoom_cb, LV_EVENT_CLICKED, NULL);
    }

    apply_cjk(m);

    /* 图片比显示区大时自动适应 */
    if (s_img_box) {
        lv_coord_t bw = lv_obj_get_width(s_img_box) - 4;
        lv_coord_t bh = lv_obj_get_height(s_img_box) - 4;
        if ((int)w > bw || (int)h > bh) {
            int zx = (int)((uint64_t)bw * 256 / w);
            int zy = (int)((uint64_t)bh * 256 / h);
            int z = (zx < zy) ? zx : zy;
            if (z < 32) z = 32;
            img_apply_zoom(z);
        }
    }
}

/* ---------------- 二级菜单 ---------------- */
static void menu_action_cb(lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_target(e);
    const char *txt = lv_label_get_text(lv_obj_get_child(b, 0));
    int idx = s_selected;

    if (idx < 0 || idx >= s_entry_count) {
        modal_close();
        return;
    }

    if (strcmp(txt, "打开") == 0) {
        int i = idx;
        modal_close();
        open_entry(i);
        return;
    }
    if (strcmp(txt, "重命名") == 0) {
        char init[260];
        snprintf(init, sizeof(init), "%s", s_entries[idx].name);
        modal_close();
        show_input("重命名（可输入完整路径以移动）", init, do_rename);
        return;
    }
    if (strcmp(txt, "删除") == 0) {
        char msg[400];
        snprintf(msg, sizeof(msg), "确定删除吗？\n\n%s", s_entries[idx].name);
        modal_close();
        show_confirm(msg, do_delete, (void *)(intptr_t)idx);
        return;
    }
    if (strcmp(txt, "信息") == 0) {
        char info[1024], sz[32];
        if (s_entries[idx].is_dir) {
            snprintf(sz, sizeof(sz), "文件夹");
        } else {
            fmt_size(sz, sizeof(sz), s_entries[idx].size);
        }
        snprintf(info, sizeof(info), "名称：%.60s\n\n类型：%.10s\n\n大小：%.20s\n\n位置：%.200s",
                 s_entries[idx].name, s_entries[idx].is_dir ? "文件夹" : "文件",
                 sz, s_cwd);
        modal_close();
        show_info("属性", info);
        return;
    }
    modal_close();
}

static void show_menu(int idx)
{
    if (idx < 0 || idx >= s_entry_count) {
        return;
    }
    s_selected = idx;

    lv_obj_t *m = modal_panel(340, 380, s_entries[idx].is_dir ? "文件夹" : "文件");
    lv_obj_clear_flag(m, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *nm = lv_label_create(m);
    lv_label_set_text(nm, s_entries[idx].name);
    lv_label_set_long_mode(nm, LV_LABEL_LONG_DOT);
    lv_obj_set_width(nm, 300);
    lv_obj_set_style_text_color(nm, C_TEXT, 0);
    lv_obj_align(nm, LV_ALIGN_TOP_LEFT, 4, 34);

    const char *items[] = {"打开", "重命名", "删除", "信息", "取消"};
    lv_color_t colors[] = {C_ACCENT, lv_color_hex(0x21262d), C_DANGER,
                           lv_color_hex(0x21262d), lv_color_hex(0x30363d)};
    for (int i = 0; i < 5; i++) {
        lv_obj_t *b = mk_button(m, items[i], 300, 50, colors[i]);
        lv_obj_align(b, LV_ALIGN_TOP_MID, 0, 72 + i * 58);
        lv_obj_add_event_cb(b, menu_action_cb, LV_EVENT_CLICKED, NULL);
    }
    apply_cjk(m);
}

/* ---------------- 条目事件 ---------------- */
static void open_entry(int idx)
{
    if (idx < 0 || idx >= s_entry_count) {
        return;
    }
    if (s_entries[idx].is_dir) {
        static char next[PATH_MAX_LEN];
        join_path(next, sizeof(next), s_cwd, s_entries[idx].name);
        snprintf(s_cwd, sizeof(s_cwd), "%s", next);
        s_selected = -1;
        refresh_ui();
        lv_obj_scroll_to_y(s_list, 0, LV_ANIM_OFF);
    } else {
        static char path[PATH_MAX_LEN * 2];
        join_path(path, sizeof(path), s_cwd, s_entries[idx].name);

        if (ext_is(path, ".epub") || ext_is(path, ".txt")) {
            if (app_open(APP_BOOKS)) books_open_path(path);
            return;
        }
        if (is_text_file(s_entries[idx].name)) {
            show_text_file(path, s_entries[idx].name);
            return;
        }
        if (is_image_file(s_entries[idx].name)) {
            show_image_file(path, s_entries[idx].name);
            return;
        }
        if (ext_is(s_entries[idx].name, ".jpg") || ext_is(s_entries[idx].name, ".jpeg")) {
            show_jpeg_file(path, s_entries[idx].name);
            return;
        }

        char info[1024], sz[32];
        fmt_size(sz, sizeof(sz), s_entries[idx].size);
        snprintf(info, sizeof(info), "名称：%.60s\n\n大小：%.20s\n\n位置：%.200s",
                 s_entries[idx].name, sz, s_cwd);
        show_info("文件信息", info);
    }
}

static void row_event_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *row = lv_event_get_target(e);
    int idx = (int)(intptr_t)lv_obj_get_user_data(row);

    if (code == LV_EVENT_CLICKED) {
        /* 长按刚处理过，松手时 LVGL 还会发 CLICKED，这里忽略 */
        if (s_suppress_click) {
            s_suppress_click = false;
            return;
        }
        /* 单击 = 直接打开（文件夹进入，文件显示信息） */
        s_selected = idx;
        open_entry(idx);
    } else if (code == LV_EVENT_LONG_PRESSED) {
        s_suppress_click = true;   /* 防止松手时触发 CLICKED 把菜单顶掉 */
        show_menu(idx);
    }
}

static void toolbar_cb(lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_target(e);
    const char *txt = lv_label_get_text(lv_obj_get_child(b, 0));

    if (strcmp(txt, "主页") == 0) {
        app_open(APP_HOME);
    } else if (strcmp(txt, "返回") == 0) {
        if (strcmp(s_cwd, MOUNT_POINT) != 0) {
            char *slash = strrchr(s_cwd, '/');
            if (slash && (size_t)(slash - s_cwd) >= strlen(MOUNT_POINT)) {
                *slash = 0;
            } else {
                snprintf(s_cwd, sizeof(s_cwd), "%s", MOUNT_POINT);
            }
            if (strlen(s_cwd) < strlen(MOUNT_POINT)) {
                snprintf(s_cwd, sizeof(s_cwd), "%s", MOUNT_POINT);
            }
            s_selected = -1;
            refresh_ui();
        }
    } else if (strcmp(txt, "刷新") == 0) {
        s_selected = -1;
        refresh_ui();
    } else if (strcmp(txt, "新建") == 0) {
        show_input("新建文件夹（可输入完整路径）", "", do_mkdir);
    }
}

/* ---------------- 列表刷新 ---------------- */
static int refresh_ui(void)
{
    if (!s_list) {
        return -1;
    }
    int n = s_sd_ok ? load_dir(s_cwd) : 0;
    if (s_selected >= n) {
        s_selected = -1;
    }

    lv_obj_clean(s_list);

    for (int i = 0; i < n; i++) {
        entry_t *en = &s_entries[i];

        lv_obj_t *row = lv_obj_create(s_list);
        lv_obj_set_size(row, lv_pct(100), ROW_H);
        lv_obj_set_style_bg_color(row, (i == s_selected) ? C_SEL
                                    : (i % 2 ? lv_color_hex(0x11161d) : lv_color_hex(0x161d26)), 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_radius(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_user_data(row, (void *)(intptr_t)i);
        lv_obj_add_event_cb(row, row_event_cb, LV_EVENT_CLICKED, NULL);
        lv_obj_add_event_cb(row, row_event_cb, LV_EVENT_LONG_PRESSED, NULL);
        lv_obj_set_ext_click_area(row, 0);

        lv_obj_t *icon = lv_label_create(row);
        lv_label_set_text(icon, en->is_dir ? "夹" : "文");
        lv_obj_set_style_text_color(icon, en->is_dir ? lv_color_hex(0xe3b341) : lv_color_hex(0x9aa4b2), 0);
        lv_obj_align(icon, LV_ALIGN_LEFT_MID, 14, 0);

        lv_obj_t *name = lv_label_create(row);
        lv_label_set_text(name, en->name);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        lv_obj_set_width(name, 250);
        lv_obj_set_style_text_color(name, C_TEXT, 0);
        lv_obj_align(name, LV_ALIGN_LEFT_MID, 56, 0);

        char sz[32];
        if (en->is_dir) {
            snprintf(sz, sizeof(sz), "文件夹");
        } else {
            fmt_size(sz, sizeof(sz), en->size);
        }
        lv_obj_t *s = lv_label_create(row);
        lv_label_set_text(s, sz);
        lv_obj_set_style_text_color(s, C_MUTED, 0);
        lv_obj_align(s, LV_ALIGN_RIGHT_MID, -12, 0);
    }

    if (n == 0) {
        lv_obj_t *empty = lv_label_create(s_list);
        lv_label_set_text(empty, s_sd_ok ? "此文件夹为空" : "未检测到 TF 卡");
        lv_obj_set_style_text_color(empty, C_MUTED, 0);
        lv_obj_align(empty, LV_ALIGN_CENTER, 0, 0);
    }

    lv_label_set_text(s_path_label, s_cwd);

    char st[160];
    uint64_t free_b = 0, total_b = 0;
    if (s_sd_ok) {
        esp_vfs_fat_info(MOUNT_POINT, &total_b, &free_b);
    }
    char fs[32], ts[32];
    fmt_size(fs, sizeof(fs), free_b);
    fmt_size(ts, sizeof(ts), total_b);
    snprintf(st, sizeof(st), "%d 项    %s 可用", n, fs);
    lv_label_set_text(s_status_label, st);

    apply_cjk(s_root);
    return s_sd_ok ? n : -1;
}

/* ---------------- 快速跳转 ---------------- */
static bool s_nav_suppress = false;

/* 单击翻一页；长按持续翻页（LV_EVENT_LONG_PRESSED_REPEAT） */
static void scroll_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *b = lv_event_get_target(e);
    const char *txt = lv_label_get_text(lv_obj_get_child(b, 0));
    if (!s_list) {
        return;
    }

    if (code == LV_EVENT_LONG_PRESSED) {
        s_nav_suppress = true;      /* 长按结束后会有一次 CLICKED，忽略它 */
        return;                     /* 第一次长按不动作，避免双击感 */
    }
    if (code == LV_EVENT_CLICKED) {
        if (s_nav_suppress) {
            s_nav_suppress = false;
            return;
        }
    }

    lv_coord_t y = lv_obj_get_scroll_y(s_list);
    lv_coord_t remain = lv_obj_get_scroll_bottom(s_list);
    lv_coord_t max_y = y + remain;
    if (max_y < 0) {
        max_y = 0;
    }

    lv_coord_t page = lv_obj_get_height(s_list) - 20;
    lv_coord_t target = y;
    if (strcmp(txt, "首") == 0) {
        target = 0;
    } else if (strcmp(txt, "上") == 0) {
        target = y - page;
    } else if (strcmp(txt, "下") == 0) {
        target = y + page;
    }

    if (target < 0) {
        target = 0;
    }
    if (target > max_y) {
        target = max_y;
    }
    lv_obj_scroll_to_y(s_list, target, LV_ANIM_ON);
}

/* ---------------- 界面构建 ---------------- */
static void build_ui(void)
{
    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, C_BG, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    /* 根容器：整个文件管理器作为一个“应用页”，便于隐藏/显示 */
    lv_obj_t *root = lv_obj_create(scr);
    lv_obj_set_size(root, 460, 460);
    lv_obj_set_pos(root, 0, 0);
    lv_obj_set_style_bg_color(root, C_BG, 0);
    lv_obj_set_style_border_width(root, 0, 0);
    lv_obj_set_style_radius(root, 0, 0);
    lv_obj_set_style_pad_all(root, 0, 0);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    s_root = root;
    scr = root;

    /* 工具栏：主页 / 返回 / 刷新 / 新建 */
    lv_obj_t *top = lv_obj_create(scr);
    lv_obj_set_size(top, lv_pct(100), TOOLBAR_H);
    lv_obj_align(top, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_bg_color(top, C_BAR, 0);
    lv_obj_set_style_border_width(top, 0, 0);
    lv_obj_set_style_radius(top, 0, 0);
    lv_obj_set_style_pad_all(top, 0, 0);
    lv_obj_clear_flag(top, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *b0 = mk_button(top, "主页", 100, BTN_H, lv_color_hex(0x30363d));
    lv_obj_align(b0, LV_ALIGN_TOP_LEFT, 8, 8);
    lv_obj_add_event_cb(b0, toolbar_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *b1 = mk_button(top, "返回", 100, BTN_H, C_ACCENT);
    lv_obj_align(b1, LV_ALIGN_TOP_LEFT, 116, 8);
    lv_obj_add_event_cb(b1, toolbar_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *b2 = mk_button(top, "刷新", 100, BTN_H, lv_color_hex(0x21262d));
    lv_obj_align(b2, LV_ALIGN_TOP_LEFT, 224, 8);
    lv_obj_add_event_cb(b2, toolbar_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *b3 = mk_button(top, "新建", 100, BTN_H, lv_color_hex(0x238636));
    lv_obj_align(b3, LV_ALIGN_TOP_RIGHT, -8, 8);
    lv_obj_add_event_cb(b3, toolbar_cb, LV_EVENT_CLICKED, NULL);

    /* 列表 */
    s_list = lv_obj_create(scr);
    lv_obj_set_size(s_list, 460 - 66, 460 - TOOLBAR_H - STATUSBAR_H);
    lv_obj_align(s_list, LV_ALIGN_TOP_LEFT, 0, TOOLBAR_H);
    lv_obj_set_style_bg_color(s_list, C_BG, 0);
    lv_obj_set_style_border_width(s_list, 0, 0);
    lv_obj_set_style_radius(s_list, 0, 0);
    lv_obj_set_style_pad_all(s_list, 0, 0);
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollbar_mode(s_list, LV_SCROLLBAR_MODE_AUTO);

    /* 右侧快速跳转列 */
    lv_obj_t *nav = lv_obj_create(scr);
    lv_obj_set_size(nav, 66, 460 - TOOLBAR_H - STATUSBAR_H);
    lv_obj_align(nav, LV_ALIGN_TOP_RIGHT, 0, TOOLBAR_H);
    lv_obj_set_style_bg_color(nav, lv_color_hex(0x141a22), 0);
    lv_obj_set_style_border_width(nav, 0, 0);
    lv_obj_set_style_radius(nav, 0, 0);
    lv_obj_set_style_pad_all(nav, 0, 0);
    lv_obj_clear_flag(nav, LV_OBJ_FLAG_SCROLLABLE);

    const char *nav_txt[] = {"首", "上", "下"};
    for (int i = 0; i < 3; i++) {
        lv_obj_t *nb = mk_button(nav, nav_txt[i], 60, 92, lv_color_hex(0x21262d));
        lv_obj_align(nb, LV_ALIGN_TOP_MID, 0, 8 + i * 100);
        lv_obj_add_event_cb(nb, scroll_cb, LV_EVENT_CLICKED, NULL);
        if (i > 0) {   /* 上/下 支持长按连续翻页 */
            lv_obj_add_event_cb(nb, scroll_cb, LV_EVENT_LONG_PRESSED, NULL);
            lv_obj_add_event_cb(nb, scroll_cb, LV_EVENT_LONG_PRESSED_REPEAT, NULL);
        }
    }

    /* 状态栏 */
    lv_obj_t *bot = lv_obj_create(scr);
    lv_obj_set_size(bot, lv_pct(100), STATUSBAR_H);
    lv_obj_align(bot, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(bot, C_BAR, 0);
    lv_obj_set_style_border_width(bot, 0, 0);
    lv_obj_set_style_radius(bot, 0, 0);
    lv_obj_set_style_pad_all(bot, 0, 0);
    lv_obj_clear_flag(bot, LV_OBJ_FLAG_SCROLLABLE);

    s_status_label = lv_label_create(bot);
    lv_label_set_text(s_status_label, "--");
    lv_obj_set_style_text_color(s_status_label, C_ACCENT, 0);
    lv_obj_align(s_status_label, LV_ALIGN_LEFT_MID, 10, 0);

    /* 路径显示在状态栏右侧 */
    s_path_label = lv_label_create(bot);
    lv_label_set_text(s_path_label, s_cwd);
    lv_label_set_long_mode(s_path_label, LV_LABEL_LONG_DOT);
    lv_obj_set_width(s_path_label, 200);
    lv_obj_set_style_text_color(s_path_label, C_MUTED, 0);
    lv_obj_align(s_path_label, LV_ALIGN_RIGHT_MID, -10, 0);
}

/* ---------------- SD 挂载 ---------------- */
static int s_sd_drive = -1;
int filemgr_sd_drive(void) { return s_sd_drive; }

static esp_err_t mount_sd(void)
{
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.clk = PIN_SD_CLK;
    slot.cmd = PIN_SD_CMD;
    slot.d0 = PIN_SD_D0;
    slot.d1 = PIN_SD_D1;
    slot.d2 = PIN_SD_D2;
    slot.d3 = PIN_SD_D3;
    slot.width = 4;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;

    esp_vfs_fat_sdmmc_mount_config_t cfg = {
        .format_if_mount_failed = false,
        .max_files = 8,
        .allocation_unit_size = 16 * 1024,
    };
    /* 先尝试高速（避免像之前那样第一次 400kHz 探测成功就整车跑在低速下），失败再逐级降速 */
    static const int speeds[] = { SDMMC_FREQ_DEFAULT, SDMMC_FREQ_PROBING, SDMMC_FREQ_PROBING };
    sdmmc_card_t *card = NULL;
    esp_err_t e = ESP_FAIL;
    for (int i = 0; i < 3; i++) {
        host.max_freq_khz = speeds[i];
        e = esp_vfs_fat_sdmmc_mount(MOUNT_POINT, &host, &slot, &cfg, &card);
        if (e == ESP_OK) {
            s_sd_drive = ff_diskio_get_pdrv_card(card);
            ESP_LOGI(TAG, "TF 卡挂载成功 @%d kHz", speeds[i]);
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(300));
    }
    ESP_LOGE(TAG, "TF 卡挂载失败: %s", esp_err_to_name(e));
    return e;
}

void filemgr_init(void)
{
    s_entries = ps_malloc(sizeof(entry_t) * MAX_ENTRIES);
    if (!s_entries) {
        ESP_LOGE(TAG, "内存不足");
        return;
    }
    s_sd_ok = (mount_sd() == ESP_OK);

    build_ui();       /* 调用方已持有 LVGL 锁 */
    refresh_ui();
    ESP_LOGI(TAG, "文件管理器就绪");
}

/* 重新扫描当前目录（供设置界面的「重新扫描存储」调用） */
int filemgr_rescan(void)
{
    s_selected = -1;
    return refresh_ui();
}

/* 应用页显示/隐藏（供桌面启动器调用） */
void filemgr_show(void)
{
    if (s_root) {
        lv_obj_clear_flag(s_root, LV_OBJ_FLAG_HIDDEN);
    }
}

void filemgr_hide(void)
{
    /* 离开文件管理器时关闭预览并归还图片/文本大缓冲 */
    if (s_modal) {
        modal_close();
    }
    free_img_buffers();
    free_text_buffers();
    lv_img_cache_invalidate_src(NULL);
    if (s_root) {
        lv_obj_add_flag(s_root, LV_OBJ_FLAG_HIDDEN);
    }
}
