#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    THEME_ELEM_BACKGROUND = 0,
    THEME_ELEM_TOPBAR,
    THEME_ELEM_COVER,
    THEME_ELEM_TITLE,
    THEME_ELEM_ARTIST,
    THEME_ELEM_ALBUM,
    THEME_ELEM_LYRICS,
    THEME_ELEM_TAP,
    THEME_ELEM_SLIDER,
    THEME_ELEM_POS,
    THEME_ELEM_DUR,
    THEME_ELEM_GRABBER,
    THEME_ELEM_CONTROLS,
    /* 底栏左右四个图标键；旧主题缺少时可回退到固件默认位置。 */
    THEME_ELEM_SIDE_LIST,
    THEME_ELEM_SIDE_LOOP,
    THEME_ELEM_SIDE_VOLUME,
    THEME_ELEM_SIDE_OUTPUT,
    THEME_ELEM_BACK,
    THEME_ELEM_MENU,
    THEME_ELEM_SETTINGS,
    THEME_ELEM_COUNT
} theme_elem_id_t;

typedef enum {
    THEME_FILL_DEFAULT = 0,
    THEME_FILL_SOLID,
    THEME_FILL_GRADIENT,
    THEME_FILL_PATTERN,
    THEME_FILL_IMAGE,
} theme_fill_type_t;

typedef enum {
    THEME_FIT_COVER = 0,
    THEME_FIT_CONTAIN,
    THEME_FIT_STRETCH,
    THEME_FIT_TILE,
} theme_fit_t;

typedef struct {
    uint8_t *png;
    size_t len;
} theme_png_t;

typedef struct {
    theme_png_t fill, art;
    uint32_t start, end;
    bool gradient, horizontal, hide_title;
} theme_button_style_t;

typedef struct {
    int x, y, w, h;
    int z;
    int brightness;         /* 0..200，100 原色 */
    int opacity;            /* 0..100 */
    float blur;             /* cover blur radius in px */
    theme_fill_type_t fill_type;
    uint32_t fill_color;    /* 0xRRGGBB */
    theme_fit_t fit;
    bool has_image;         /* fill.type == image and image string non-empty */
    int radius;             /* 视频页圆角；音乐页暂未使用 */
    uint32_t text_color;    /* 视频页文字/图标色；音乐页暂未使用 */
    theme_button_style_t button;
} theme_elem_t;

/* 视频页固定元素（pages.video.elements）。 */
typedef enum {
    THEME_VIDEO_ELEM_BACKGROUND = 0,
    THEME_VIDEO_ELEM_TOPBAR,
    THEME_VIDEO_ELEM_TITLE,
    THEME_VIDEO_ELEM_BACK,
    THEME_VIDEO_ELEM_LIST,
    THEME_VIDEO_ELEM_SETTINGS,
    THEME_VIDEO_ELEM_VIDEO,
    THEME_VIDEO_ELEM_BOTTOM,
    THEME_VIDEO_ELEM_SLIDER,
    THEME_VIDEO_ELEM_GRABBER,
    THEME_VIDEO_ELEM_POS,
    THEME_VIDEO_ELEM_TAP,
    THEME_VIDEO_ELEM_CONTROLS,
    THEME_VIDEO_ELEM_COUNT
} theme_video_elem_id_t;

/* 音乐页/视频页额外自定义图层（kind == "custom"）。 */
#define THEME_CUSTOM_MAX 16

typedef enum {
    THEME_SHAPE_RECT = 0,
    THEME_SHAPE_ROUNDED,
    THEME_SHAPE_CIRCLE,
    THEME_SHAPE_LINE,
} theme_shape_t;

typedef enum {
    THEME_ACTION_NONE = 0,
    THEME_ACTION_HOME,
    THEME_ACTION_MUSIC_LIST,
    THEME_ACTION_MUSIC_MENU,
    THEME_ACTION_MUSIC_SETTINGS,
    THEME_ACTION_LOOP_CYCLE,
    THEME_ACTION_VOLUME,
    THEME_ACTION_BLUETOOTH,
    THEME_ACTION_PREV,
    THEME_ACTION_PLAY_PAUSE,
    THEME_ACTION_NEXT,
    THEME_ACTION_VIDEO_LIST,
    THEME_ACTION_VIDEO_MENU,
    THEME_ACTION_VIDEO_SETTINGS,
    THEME_ACTION_VIDEO_FIT,
    THEME_ACTION_VIDEO_RES,
} theme_action_t;

typedef struct {
    int x, y, w, h;
    int z;
    int brightness;         /* 0..200，100 原色 */
    int opacity;
    int radius;
    theme_shape_t shape;
    theme_fill_type_t fill_type;
    uint32_t fill_color;
    int border_width;
    uint32_t border_color;
    theme_action_t action;
    bool visible;
} theme_custom_t;

/* 首页横向滑动应用的页面/磁贴。 */
#define THEME_HOME_MAX_PAGES 6
#define THEME_HOME_MAX_TILES 32
#define THEME_HOME_TITLE_MAX 96

typedef enum {
    THEME_HOME_ACTION_NONE = 0,
    THEME_HOME_ACTION_FILEMGR,
    THEME_HOME_ACTION_MUSIC,
    THEME_HOME_ACTION_VIDEO,
    THEME_HOME_ACTION_SETTINGS,
    THEME_HOME_ACTION_WIFI,
    THEME_HOME_ACTION_BLUETOOTH,
    THEME_HOME_ACTION_RESCAN,
    THEME_HOME_ACTION_ABOUT,
    THEME_HOME_ACTION_BOOKS,
    THEME_HOME_ACTION_GALLERY,
    THEME_HOME_ACTION_TRANSFER,
    THEME_HOME_ACTION_PET,
    THEME_HOME_ACTION_CLOCK,
} theme_home_action_t;

typedef struct {
    int page;
    int x, y, w, h;
    int z;
    int brightness;         /* 0..200，100 原色 */
    int opacity;
    int radius;
    uint32_t fill_color;
    uint32_t text_color;
    uint8_t *art_png;
    size_t art_len;
    bool hide_title;
    theme_button_style_t button;
    theme_home_action_t action;
    char title[THEME_HOME_TITLE_MAX];
} theme_home_tile_t;

typedef struct {
    int page_count;
    int tile_count;
    theme_home_tile_t tiles[THEME_HOME_MAX_TILES];
} theme_home_t;

enum { THEME_ICON_PREV, THEME_ICON_PLAY, THEME_ICON_PAUSE, THEME_ICON_NEXT,
       THEME_ICON_REPLAY, THEME_ICON_COUNT };

typedef struct {
    bool loaded;
    theme_png_t icons[THEME_ICON_COUNT];
    theme_elem_t elem[THEME_VIDEO_ELEM_COUNT];
    theme_custom_t custom[THEME_CUSTOM_MAX];
    int custom_count;
    int btn_size;
    int btn_gap;
    uint8_t *background_jpeg;
    size_t background_jpeg_len;
} theme_video_t;

typedef struct {
    bool loaded;
    char source[64];
    theme_png_t icons[THEME_ICON_COUNT];
    theme_elem_t elem[THEME_ELEM_COUNT];
    int btn_size;
    int btn_gap;
    theme_custom_t custom[THEME_CUSTOM_MAX];
    int custom_count;
    theme_home_t home;
    theme_video_t video;
    uint8_t *background_jpeg;
    size_t background_jpeg_len;
} theme_music_t;

/* 菜单的控件类型、ID 和文案来自内嵌主题，TF 卡只覆盖样式。 */
typedef enum { MENU_MUSIC, MENU_VIDEO, MENU_QUICK, MENU_SETTINGS, MENU_APPS, MENU_SHELF, MENU_READER, MENU_GALLERY, MENU_VIEWER, MENU_TRANSFER, MENU_COUNT } theme_menu_id_t;
typedef enum { MENU_PANEL, MENU_TEXT, MENU_BUTTON, MENU_SLIDER } theme_menu_kind_t;
typedef struct {
    char id[24], title[128];
    theme_menu_kind_t kind;
    theme_elem_t style;
    uint32_t active_color;
} theme_menu_element_t;
typedef struct {
    int count;
    theme_menu_element_t *items;
} theme_menu_t;
const theme_menu_t *theme_menu_get(theme_menu_id_t id);

/* Load theme from /sdcard/theme.json (or /sdcard/theme/theme.json),
 * falling back to the JSON embedded in the firmware. Safe to call once. */
void theme_init(void);

/* Never NULL. If loaded == false, firmware default layout is used. */
const theme_music_t *theme_music_get(void);

/* 首页主题（pages.home）。缺失或旧主题时返回固件内置的 2×2 单页默认布局。 */
const theme_home_t *theme_home_get(void);
void theme_release_home_art(const theme_home_tile_t *tile);

/* 视频页主题（pages.video）。缺失时 loaded=false，但 elem 已填好固件默认布局；
 * 视频页可据此回退背景图到音乐主题。 */
const theme_video_t *theme_video_get(void);

#ifdef __cplusplus
}
#endif
