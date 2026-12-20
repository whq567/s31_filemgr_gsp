/*
 * Lightweight theme loader for the player UI.
 *
 * Source: /sdcard/theme.json (or /sdcard/theme/theme.json), falling back to the
 * JSON embedded in the firmware. The theme format is the one exported by
 * tools/layout_editor.html (version 7).
 *
 * Music page layout/styles, the video page's fully editable layout, and the
 * home page's paged app tiles are consumed.
 */

#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <ctype.h>

#include "esp_log.h"
#include "theme.h"
#include "sys_diag.h"

static const char *TAG = "theme";

#include "app_resource.h"

#define THEME_MAX_DEPTH       32
#define THEME_MAX_JSON_BYTES  (2 * 1024 * 1024)

/* ------------------------------------------------------------------ */
/* Minimal JSON parser (objects, arrays, strings, numbers, literals)  */
/* ------------------------------------------------------------------ */

typedef enum {
    J_NULL = 0,
    J_BOOL,
    J_NUM,
    J_STR,
    J_ARR,
    J_OBJ,
} jtype_t;

typedef struct jnode {
    jtype_t type;
    char *key;
    char *str;
    double num;
    int boolean;
    struct jnode *child;
    struct jnode *next;
} jnode_t;

typedef struct {
    const char *base;
    const char *p;
    int depth;
} jctx_t;

static void jskip(jctx_t *c)
{
    while (*c->p == ' ' || *c->p == '\t' || *c->p == '\n' || *c->p == '\r') {
        c->p++;
    }
}

static int jhexval(int ch)
{
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return ch - 'a' + 10;
    }
    if (ch >= 'A' && ch <= 'F') {
        return ch - 'A' + 10;
    }
    return -1;
}

static jnode_t *jnew(jtype_t type)
{
    jnode_t *n = (jnode_t *)calloc(1, sizeof(*n));
    if (n) {
        n->type = type;
    }
    return n;
}

static void jfree(jnode_t *n)
{
    while (n) {
        jnode_t *next = n->next;
        jfree(n->child);
        free(n->key);
        free(n->str);
        free(n);
        n = next;
    }
}

/* Parse a JSON string. Returns a malloc'ed UTF-8 string. */
static char *jparse_string(jctx_t *c)
{
    if (*c->p != '"') {
        return NULL;
    }
    const char *start = c->p + 1;
    const char *q = start;

    while (*q) {
        unsigned char ch = (unsigned char)*q;
        if (ch == '"') {
            break;
        }
        if (ch == '\\') {
            if (!q[1]) {
                return NULL;
            }
            q += 2;
        } else if (ch < 0x20) {
            return NULL;
        } else {
            q++;
        }
    }
    if (*q != '"') {
        return NULL;
    }

    size_t cap = (size_t)(q - start) + 1;
    char *out = (char *)malloc(cap);
    if (!out) {
        return NULL;
    }

    char *o = out;
    const char *r = start;
    while (r < q) {
        unsigned char ch = (unsigned char)*r++;
        if (ch != '\\') {
            *o++ = (char)ch;
            continue;
        }
        if (r >= q) {
            free(out);
            return NULL;
        }
        unsigned char esc = (unsigned char)*r++;
        switch (esc) {
        case '"':  *o++ = '"';  break;
        case '\\': *o++ = '\\'; break;
        case '/':  *o++ = '/';  break;
        case 'b':  *o++ = '\b'; break;
        case 'f':  *o++ = '\f'; break;
        case 'n':  *o++ = '\n'; break;
        case 'r':  *o++ = '\r'; break;
        case 't':  *o++ = '\t'; break;
        case 'u': {
            if (q - r < 4) {
                free(out);
                return NULL;
            }
            int cp = 0;
            for (int i = 0; i < 4; i++) {
                int h = jhexval((int)r[i]);
                if (h < 0) {
                    free(out);
                    return NULL;
                }
                cp = (cp << 4) | h;
            }
            r += 4;
            if (cp >= 0xD800 && cp <= 0xDBFF) {
                if (q - r < 6 || r[0] != '\\' || r[1] != 'u') {
                    free(out);
                    return NULL;
                }
                int lo = 0;
                for (int i = 0; i < 4; i++) {
                    int h = jhexval((int)r[2 + i]);
                    if (h < 0) {
                        free(out);
                        return NULL;
                    }
                    lo = (lo << 4) | h;
                }
                if (lo < 0xDC00 || lo > 0xDFFF) {
                    free(out);
                    return NULL;
                }
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                r += 6;
            } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                free(out);
                return NULL;
            }

            if (cp <= 0x7F) {
                *o++ = (char)cp;
            } else if (cp <= 0x7FF) {
                *o++ = (char)(0xC0 | (cp >> 6));
                *o++ = (char)(0x80 | (cp & 0x3F));
            } else if (cp <= 0xFFFF) {
                *o++ = (char)(0xE0 | (cp >> 12));
                *o++ = (char)(0x80 | ((cp >> 6) & 0x3F));
                *o++ = (char)(0x80 | (cp & 0x3F));
            } else {
                *o++ = (char)(0xF0 | (cp >> 18));
                *o++ = (char)(0x80 | ((cp >> 12) & 0x3F));
                *o++ = (char)(0x80 | ((cp >> 6) & 0x3F));
                *o++ = (char)(0x80 | (cp & 0x3F));
            }
            break;
        }
        default:
            free(out);
            return NULL;
        }
    }
    *o = 0;
    c->p = q + 1;
    return out;
}

static jnode_t *jparse_value(jctx_t *c);

static jnode_t *jparse_object(jctx_t *c)
{
    if (c->depth >= THEME_MAX_DEPTH) {
        return NULL;
    }
    c->depth++;
    jnode_t *obj = jnew(J_OBJ);
    if (!obj) {
        c->depth--;
        return NULL;
    }
    c->p++; /* '{' */
    jskip(c);
    if (*c->p == '}') {
        c->p++;
        c->depth--;
        return obj;
    }

    jnode_t *tail = NULL;
    while (1) {
        jskip(c);
        char *key = jparse_string(c);
        if (!key) {
            goto fail;
        }
        jskip(c);
        if (*c->p != ':') {
            free(key);
            goto fail;
        }
        c->p++;
        jskip(c);
        jnode_t *val = jparse_value(c);
        if (!val) {
            free(key);
            goto fail;
        }
        val->key = key;
        if (tail) {
            tail->next = val;
        } else {
            obj->child = val;
        }
        tail = val;
        jskip(c);
        if (*c->p == ',') {
            c->p++;
            continue;
        }
        if (*c->p == '}') {
            c->p++;
            c->depth--;
            return obj;
        }
        goto fail;
    }

fail:
    jfree(obj);
    c->depth--;
    return NULL;
}

static jnode_t *jparse_array(jctx_t *c)
{
    if (c->depth >= THEME_MAX_DEPTH) {
        return NULL;
    }
    c->depth++;
    jnode_t *arr = jnew(J_ARR);
    if (!arr) {
        c->depth--;
        return NULL;
    }
    c->p++; /* '[' */
    jskip(c);
    if (*c->p == ']') {
        c->p++;
        c->depth--;
        return arr;
    }

    jnode_t *tail = NULL;
    while (1) {
        jskip(c);
        jnode_t *val = jparse_value(c);
        if (!val) {
            goto fail;
        }
        if (tail) {
            tail->next = val;
        } else {
            arr->child = val;
        }
        tail = val;
        jskip(c);
        if (*c->p == ',') {
            c->p++;
            continue;
        }
        if (*c->p == ']') {
            c->p++;
            c->depth--;
            return arr;
        }
        goto fail;
    }

fail:
    jfree(arr);
    c->depth--;
    return NULL;
}

static jnode_t *jparse_value(jctx_t *c)
{
    jskip(c);
    char ch = *c->p;

    if (ch == '{') {
        return jparse_object(c);
    }
    if (ch == '[') {
        return jparse_array(c);
    }
    if (ch == '"') {
        char *s = jparse_string(c);
        if (!s) {
            return NULL;
        }
        jnode_t *n = jnew(J_STR);
        if (!n) {
            free(s);
            return NULL;
        }
        n->str = s;
        return n;
    }
    if (ch == 't' && strncmp(c->p, "true", 4) == 0) {
        c->p += 4;
        jnode_t *n = jnew(J_BOOL);
        if (n) {
            n->boolean = 1;
        }
        return n;
    }
    if (ch == 'f' && strncmp(c->p, "false", 5) == 0) {
        c->p += 5;
        return jnew(J_BOOL);
    }
    if (ch == 'n' && strncmp(c->p, "null", 4) == 0) {
        c->p += 4;
        return jnew(J_NULL);
    }
    if (ch == '-' || isdigit((unsigned char)ch)) {
        char *end = NULL;
        double d = strtod(c->p, &end);
        if (!end || end == c->p) {
            return NULL;
        }
        c->p = end;
        jnode_t *n = jnew(J_NUM);
        if (n) {
            n->num = d;
        }
        return n;
    }
    return NULL;
}

static jnode_t *jparse(const char *text)
{
    jctx_t c;
    c.base = text;
    c.p = text;
    c.depth = 0;

    jskip(&c);
    jnode_t *root = jparse_value(&c);
    if (!root) {
        ESP_LOGE(TAG, "JSON parse error near offset %u", (unsigned)(c.p - c.base));
        return NULL;
    }
    jskip(&c);
    if (*c.p != 0) {
        ESP_LOGE(TAG, "JSON trailing data near offset %u", (unsigned)(c.p - c.base));
        jfree(root);
        return NULL;
    }
    return root;
}

static jnode_t *jget(jnode_t *obj, const char *key)
{
    if (!obj || obj->type != J_OBJ) {
        return NULL;
    }
    for (jnode_t *n = obj->child; n; n = n->next) {
        if (n->key && strcmp(n->key, key) == 0) {
            return n;
        }
    }
    return NULL;
}

static const char *jstr(jnode_t *n)
{
    return (n && n->type == J_STR) ? n->str : NULL;
}

static double jnum(jnode_t *n, double def)
{
    return (n && n->type == J_NUM) ? n->num : def;
}

/* ------------------------------------------------------------------ */
/* Base64                                                             */
/* ------------------------------------------------------------------ */

static int b64val(int ch)
{
    if (ch >= 'A' && ch <= 'Z') {
        return ch - 'A';
    }
    if (ch >= 'a' && ch <= 'z') {
        return ch - 'a' + 26;
    }
    if (ch >= '0' && ch <= '9') {
        return ch - '0' + 52;
    }
    if (ch == '+') {
        return 62;
    }
    if (ch == '/') {
        return 63;
    }
    return -1;
}

static uint8_t *b64_decode(const char *s, size_t *out_len)
{
    if (!s) {
        return NULL;
    }
    const char *data = s;
    if (strncmp(s, "data:", 5) == 0) {
        const char *comma = strchr(s, ',');
        if (!comma) {
            return NULL;
        }
        data = comma + 1;
    }

    size_t n = strlen(data);
    uint8_t *out = (uint8_t *)malloc(n / 4 * 3 + 4);
    if (!out) {
        return NULL;
    }

    size_t o = 0;
    int q[4];
    int qi = 0;
    for (size_t i = 0; i < n; i++) {
        int ch = (unsigned char)data[i];
        int v;
        if (ch == '=') {
            v = -2;
        } else {
            v = b64val(ch);
            if (v < 0) {
                continue; /* ignore whitespace / CR / LF */
            }
        }
        q[qi++] = v;
        if (qi == 4) {
            if (q[0] < 0 || q[1] < 0) {
                free(out);
                return NULL;
            }
            uint32_t x = ((uint32_t)q[0] << 18) | ((uint32_t)q[1] << 12) |
                         ((uint32_t)(q[2] > 0 ? q[2] : 0) << 6) |
                         (uint32_t)(q[3] > 0 ? q[3] : 0);
            out[o++] = (uint8_t)(x >> 16);
            if (q[2] != -2) {
                out[o++] = (uint8_t)(x >> 8);
            }
            if (q[3] != -2) {
                out[o++] = (uint8_t)x;
            }
            qi = 0;
            if (q[2] == -2 || q[3] == -2) {
                break;
            }
        }
    }
    *out_len = o;
    return out;
}

/* ------------------------------------------------------------------ */
/* Theme parsing                                                      */
/* ------------------------------------------------------------------ */

static const char *const s_elem_names[THEME_ELEM_COUNT] = {
    "background",
    "topbar",
    "cover",
    "title",
    "artist",
    "album",
    "lyrics",
    "tap",
    "slider",
    "pos",
    "dur",
    "grabber",
    "controls",
    "side_list",
    "side_loop",
    "side_volume",
    "side_output",
    "back",
    "menu",
    "settings",
};

static int clamp_i(int v, int lo, int hi)
{
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

static uint32_t parse_color(const char *s);

static void read_button_png(theme_png_t *out, const char *data)
{
    free(out->png);
    *out = (theme_png_t){0};
    if (data && strncmp(data, "data:image/png;base64,", 22) == 0)
        out->png = b64_decode(data, &out->len);
}

static void read_button_style(theme_button_style_t *out, jnode_t *node)
{
    jnode_t *fill = jget(node, "fill");
    if (fill) {
        const char *type = jstr(jget(fill, "type"));
        out->gradient = type && !strcmp(type, "gradient");
        if (out->gradient) {
            const char *start = jstr(jget(fill, "c1"));
            const char *end = jstr(jget(fill, "c2"));
            out->start = start ? parse_color(start) : 0x2f81f7;
            out->end = end ? parse_color(end) : 0x0d1117;
            int angle = ((clamp_i((int)jnum(jget(fill, "angle"), 0), 0, 360) + 45) / 90) % 4;
            out->horizontal = angle == 1 || angle == 3;
            if (angle == 0 || angle == 3) {
                uint32_t color = out->start;
                out->start = out->end;
                out->end = color;
            }
        }
        read_button_png(&out->fill, type && !strcmp(type, "image") ? jstr(jget(fill, "image")) : NULL);
    }
    if (jget(node, "art")) {
        read_button_png(&out->art, jstr(jget(node, "art")));
        jnode_t *hide = jget(node, "hideTitle");
        out->hide_title = hide && hide->type == J_BOOL && hide->boolean;
    }
}

static theme_fill_type_t parse_fill_type(const char *s)
{
    if (!s) {
        return THEME_FILL_DEFAULT;
    }
    if (strcmp(s, "solid") == 0) {
        return THEME_FILL_SOLID;
    }
    if (strcmp(s, "gradient") == 0) {
        return THEME_FILL_GRADIENT;
    }
    if (strcmp(s, "pattern") == 0) {
        return THEME_FILL_PATTERN;
    }
    if (strcmp(s, "image") == 0) {
        return THEME_FILL_IMAGE;
    }
    return THEME_FILL_DEFAULT;
}

static theme_fit_t parse_fit(const char *s)
{
    if (!s) {
        return THEME_FIT_COVER;
    }
    if (strcmp(s, "contain") == 0) {
        return THEME_FIT_CONTAIN;
    }
    if (strcmp(s, "stretch") == 0) {
        return THEME_FIT_STRETCH;
    }
    if (strcmp(s, "tile") == 0) {
        return THEME_FIT_TILE;
    }
    return THEME_FIT_COVER;
}

static uint32_t parse_color(const char *s)
{
    if (!s || s[0] != '#') {
        return 0;
    }
    char *end = NULL;
    unsigned long v = strtoul(s + 1, &end, 16);
    if (end == s + 1) {
        return 0;
    }
    return (uint32_t)(v & 0xFFFFFF);
}

static const char *const s_shape_ids[] = {
    "rect", "rounded", "circle", "line",
};

static const char *const s_action_ids[] = {
    "none", "home", "music_list", "music_menu", "music_settings",
    "loop_cycle", "volume", "bluetooth", "prev", "play_pause", "next",
    "video_list", "video_menu", "video_settings", "video_fit", "video_res",
};

static const char *const s_video_elem_names[THEME_VIDEO_ELEM_COUNT] = {
    "background",
    "topbar",
    "title",
    "back",
    "list",
    "settings",
    "video",
    "bottom",
    "slider",
    "grabber",
    "pos",
    "tap",
    "controls",
};

static const char *const s_home_action_ids[] = {
    "none", "filemgr", "music", "video", "settings",
    "wifi", "bluetooth", "rescan", "about", "books", "gallery", "transfer", "pet", "clock",
};

static bool is_fixed_elem_key(const char *key)
{
    for (int i = 0; i < THEME_ELEM_COUNT; i++) {
        if (strcmp(key, s_elem_names[i]) == 0) {
            return true;
        }
    }
    return false;
}

static bool is_fixed_video_elem_key(const char *key)
{
    for (int i = 0; i < THEME_VIDEO_ELEM_COUNT; i++) {
        if (strcmp(key, s_video_elem_names[i]) == 0) {
            return true;
        }
    }
    return false;
}

static theme_shape_t parse_shape(const char *s)
{
    for (size_t i = 0; i < sizeof(s_shape_ids) / sizeof(s_shape_ids[0]); i++) {
        if (s && strcmp(s, s_shape_ids[i]) == 0) {
            return (theme_shape_t)i;
        }
    }
    return THEME_SHAPE_ROUNDED;
}

static theme_action_t parse_action(const char *s)
{
    for (size_t i = 0; i < sizeof(s_action_ids) / sizeof(s_action_ids[0]); i++) {
        if (s && strcmp(s, s_action_ids[i]) == 0) {
            return (theme_action_t)i;
        }
    }
    return THEME_ACTION_NONE;
}

static theme_home_action_t parse_home_action(const char *s)
{
    for (size_t i = 0; i < sizeof(s_home_action_ids) / sizeof(s_home_action_ids[0]); i++) {
        if (s && strcmp(s, s_home_action_ids[i]) == 0) {
            return (theme_home_action_t)i;
        }
    }
    return THEME_HOME_ACTION_NONE;
}

static void home_tile_set(theme_home_t *home, int page, int x, int y, int w, int h, int z,
                          uint32_t fill_color, theme_home_action_t action, const char *title)
{
    if (home->tile_count >= THEME_HOME_MAX_TILES) {
        return;
    }
    theme_home_tile_t *t = &home->tiles[home->tile_count++];
    memset(t, 0, sizeof(*t));
    t->brightness = 100;
    t->page = page;
    t->x = x;
    t->y = y;
    t->w = w;
    t->h = h;
    t->z = z;
    t->opacity = 100;
    t->radius = 22;
    t->fill_color = fill_color;
    t->text_color = 0xe6edf3;
    t->action = action;
    snprintf(t->title, sizeof(t->title), "%s", title ? title : "应用");
}

static void home_set_defaults(theme_home_t *home)
{
    memset(home, 0, sizeof(*home));
    home->page_count = 1;
    /* 第 1 页：2×2 大磁贴 */
    home_tile_set(home, 0, 12, 60, 210, 160, 10, 0x1f6feb, THEME_HOME_ACTION_FILEMGR, "文件管理");
    home_tile_set(home, 0, 238, 60, 210, 160, 20, 0x8250df, THEME_HOME_ACTION_MUSIC, "音乐");
    home_tile_set(home, 0, 12, 236, 210, 160, 30, 0xd29922, THEME_HOME_ACTION_VIDEO, "视频");
    home_tile_set(home, 0, 238, 236, 210, 160, 40, 0x2da44e, THEME_HOME_ACTION_SETTINGS, "设置");

}

static bool parse_home_tile(jnode_t *n, theme_home_tile_t *t)
{
    if (!n || n->type != J_OBJ || !t) {
        return false;
    }
    memset(t, 0, sizeof(*t));
    t->page = 0;
    t->x = 12;
    t->y = 60;
    t->w = 210;
    t->h = 160;
    t->z = 10;
    t->opacity = 100;
    t->radius = 22;
    t->fill_color = 0x21262d;
    t->text_color = 0xe6edf3;
    t->action = THEME_HOME_ACTION_NONE;
    snprintf(t->title, sizeof(t->title), "应用");

    jnode_t *v;
    if ((v = jget(n, "page"))) {
        t->page = clamp_i((int)jnum(v, t->page), 0, THEME_HOME_MAX_PAGES - 1);
    }
    if ((v = jget(n, "x"))) {
        t->x = clamp_i((int)jnum(v, t->x), 0, 460);
    }
    if ((v = jget(n, "y"))) {
        t->y = clamp_i((int)jnum(v, t->y), 0, 460);
    }
    if ((v = jget(n, "w"))) {
        t->w = clamp_i((int)jnum(v, t->w), 1, 460);
    }
    if ((v = jget(n, "h"))) {
        t->h = clamp_i((int)jnum(v, t->h), 1, 460);
    }
    if ((v = jget(n, "z"))) {
        t->z = clamp_i((int)jnum(v, t->z), 0, 1000);
    }
    if ((v = jget(n, "opacity"))) {
        t->opacity = clamp_i((int)jnum(v, t->opacity), 0, 100);
    }
    if ((v = jget(n, "radius"))) {
        t->radius = clamp_i((int)jnum(v, t->radius), 0, 230);
    }
    t->brightness = clamp_i((int)jnum(jget(n, "brightness"), 100), 0, 200);
    read_button_style(&t->button, n);
    free(t->button.art.png);
    t->button.art = (theme_png_t){0};
    const char *art = jstr(jget(n, "art"));
    if (art && strncmp(art, "data:image/png;base64,", 22) == 0) {
        t->art_png = b64_decode(art, &t->art_len);
        jnode_t *hide = jget(n, "hideTitle");
        t->hide_title = hide && hide->type == J_BOOL && hide->boolean;
    }
    const char *title = jstr(jget(n, "title"));
    if (title && title[0]) {
        snprintf(t->title, sizeof(t->title), "%s", title);
    }
    jnode_t *f = jget(n, "fill");
    if (f && f->type == J_OBJ) {
        const char *col = jstr(jget(f, "color"));
        if (col && col[0] == '#') {
            t->fill_color = parse_color(col);
        }
    }
    const char *tc = jstr(jget(n, "textColor"));
    if (tc && tc[0] == '#') {
        t->text_color = parse_color(tc);
    }
    jnode_t *act = jget(n, "action");
    if (act && act->type == J_OBJ) {
        const char *aid = jstr(jget(act, "id"));
        if (aid) {
            t->action = parse_home_action(aid);
        }
    } else if (act && act->type == J_STR) {
        t->action = parse_home_action(act->str);
    }
    return true;
}

static bool parse_home_section(jnode_t *home, theme_music_t *out)
{
    if (!home || home->type != J_OBJ) {
        return false;
    }
    jnode_t *els = jget(home, "elements");
    if (!els || els->type != J_OBJ) {
        return false;
    }

    memset(&out->home, 0, sizeof(out->home));
    bool has_pages = false;
    int pages = 1;
    jnode_t *pc = jget(home, "pageCount");
    if (pc) {
        has_pages = true;
        pages = clamp_i((int)jnum(pc, 1), 1, THEME_HOME_MAX_PAGES);
    }

    int count = 0;
    int max_page = 0;
    for (jnode_t *tn = els->child; tn; tn = tn->next) {
        if (!tn->key) {
            continue;
        }
        const char *kind = jstr(jget(tn, "kind"));
        if (!kind || strcmp(kind, "home_tile") != 0) {
            continue;
        }
        if (count >= THEME_HOME_MAX_TILES) {
            ESP_LOGW(TAG, "Too many home tiles; maximum %d, ignore rest", THEME_HOME_MAX_TILES);
            break;
        }
        theme_home_tile_t *t = &out->home.tiles[count];
        if (parse_home_tile(tn, t)) {
            if (t->page > max_page) {
                max_page = t->page;
            }
            count++;
        }
    }
    if (!has_pages) {
        pages = clamp_i(max_page + 1, 1, THEME_HOME_MAX_PAGES);
    }
    int w = 0;
    for (int i = 0; i < count; i++) {
        if (out->home.tiles[i].page >= 0 && out->home.tiles[i].page < pages) {
            if (w != i) {
                out->home.tiles[w] = out->home.tiles[i];
            }
            w++;
        } else {
            free(out->home.tiles[i].art_png);
            free(out->home.tiles[i].button.fill.png);
        }
    }
    out->home.page_count = pages;
    out->home.tile_count = w;
    return true;
}

/* 与编辑器一致，仅折叠旧版默认的四个系统入口。 */
static void migrate_legacy_home(theme_home_t *home)
{
    if (home->page_count != 2 || home->tile_count != 8) return;
    static const char *const names[] = {"无线网络", "蓝牙", "重新扫描", "关于"};
    static const uint32_t colors[] = {0x1f6feb, 0xbf8700, 0x1f883d, 0x6e7681};
    bool has_settings = false;
    for (int i = 0; i < 4; ++i) {
        const theme_home_tile_t *first = &home->tiles[i];
        if (first->page != 0) return;
        if (first->action == THEME_HOME_ACTION_SETTINGS && first->opacity > 0) has_settings = true;
        const theme_home_tile_t *t = &home->tiles[i+4];
        if (t->page != 1 || (int)t->action != THEME_HOME_ACTION_WIFI+i || strcmp(t->title,names[i]) ||
            t->x != 12 + 226*(i%2) || t->y != (i < 2 ? 60 : 236) || t->w != 210 || t->h != 160 ||
            t->z != 50+i*10 || t->radius != 22 || t->opacity != 100 || t->brightness != 100 ||
            t->art_png || t->button.fill.png || t->button.gradient || t->fill_color != colors[i] || t->text_color != 0xe6edf3) return;
    }
    if (has_settings) {
        home->page_count = 1;
        home->tile_count = 4;
    }
}

static bool parse_custom_layer(jnode_t *n, theme_custom_t *c)
{
    if (!n || n->type != J_OBJ || !c) {
        return false;
    }
    memset(c, 0, sizeof(*c));
    c->w = 64;
    c->h = 64;
    c->z = 140;
    c->brightness = clamp_i((int)jnum(jget(n,"brightness"),100),0,200);
    c->opacity = 100;
    c->radius = 16;
    c->shape = THEME_SHAPE_ROUNDED;
    c->fill_type = THEME_FILL_DEFAULT;
    c->fill_color = 0x21262d;
    c->border_color = 0xffffff;
    c->action = THEME_ACTION_NONE;
    c->visible = true;

    jnode_t *v;
    if ((v = jget(n, "x"))) {
        c->x = (int)jnum(v, c->x);
    }
    if ((v = jget(n, "y"))) {
        c->y = (int)jnum(v, c->y);
    }
    if ((v = jget(n, "w"))) {
        c->w = (int)jnum(v, c->w);
    }
    if ((v = jget(n, "h"))) {
        c->h = (int)jnum(v, c->h);
    }
    c->x = clamp_i(c->x, 0, 460);
    c->y = clamp_i(c->y, 0, 460);
    c->w = clamp_i(c->w, 1, 460);
    c->h = clamp_i(c->h, 1, 460);
    if ((v = jget(n, "z"))) {
        c->z = clamp_i((int)jnum(v, c->z), 0, 1000);
    }
    if ((v = jget(n, "opacity"))) {
        c->opacity = clamp_i((int)jnum(v, c->opacity), 0, 100);
    }
    if ((v = jget(n, "radius"))) {
        c->radius = clamp_i((int)jnum(v, c->radius), 0, 230);
    }
    const char *shape = jstr(jget(n, "shape"));
    if (shape) {
        c->shape = parse_shape(shape);
    }
    jnode_t *act = jget(n, "action");
    if (act && act->type == J_OBJ) {
        const char *aid = jstr(jget(act, "id"));
        if (aid) {
            c->action = parse_action(aid);
        }
    } else if (act && act->type == J_STR) {
        c->action = parse_action(act->str);
    }

    jnode_t *f = jget(n, "fill");
    if (f && f->type == J_OBJ) {
        const char *ft = jstr(jget(f, "type"));
        if (ft && strcmp(ft, "solid") == 0) {
            c->fill_type = THEME_FILL_SOLID;
            const char *col = jstr(jget(f, "color"));
            if (col && col[0] == '#') {
                c->fill_color = parse_color(col);
            }
        } else if (ft && strcmp(ft, "default") == 0) {
            c->fill_type = THEME_FILL_DEFAULT;
        } else if (ft) {
            ESP_LOGW(TAG, "Custom layer fill type '%s' is not supported", ft);
            c->fill_type = THEME_FILL_DEFAULT;
        }
    }
    jnode_t *b = jget(n, "border");
    if (b && b->type == J_OBJ) {
        jnode_t *bw = jget(b, "width");
        if (bw) {
            c->border_width = clamp_i((int)jnum(bw, 0), 0, 20);
        }
        const char *bc = jstr(jget(b, "color"));
        if (bc && bc[0] == '#') {
            c->border_color = parse_color(bc);
        }
    }
    v = jget(n, "visible");
    if (v && v->type == J_BOOL) {
        c->visible = v->boolean != 0;
    }
    return true;
}

static void video_set_defaults(theme_video_t *v)
{
    memset(v, 0, sizeof(*v));
    v->loaded = false;
    v->btn_size = 64;
    v->btn_gap = 12;

    theme_elem_t *e = v->elem;
    e[THEME_VIDEO_ELEM_BACKGROUND] = (theme_elem_t){
        .x = 0, .y = 0, .w = 460, .h = 460, .z = 0, .opacity = 55, .blur = 0.0f,
        .fill_type = THEME_FILL_DEFAULT, .fill_color = 0x0d1117,
        .fit = THEME_FIT_COVER, .has_image = false, .radius = 0, .text_color = 0xffffff,
    };
    e[THEME_VIDEO_ELEM_TOPBAR] = (theme_elem_t){
        .x = 0, .y = 0, .w = 460, .h = 40, .z = 20, .opacity = 40, .blur = 0.0f,
        .fill_type = THEME_FILL_DEFAULT, .fill_color = 0x0d1117,
        .radius = 0, .text_color = 0xffffff,
    };
    e[THEME_VIDEO_ELEM_TITLE] = (theme_elem_t){
        .x = 54, .y = 8, .w = 300, .h = 28, .z = 21, .opacity = 100, .blur = 0.0f,
        .fill_type = THEME_FILL_DEFAULT, .radius = 0, .text_color = 0xffffff,
    };
    e[THEME_VIDEO_ELEM_BACK] = (theme_elem_t){
        .x = 10, .y = 2, .w = 36, .h = 36, .z = 22, .opacity = 100, .blur = 0.0f,
        .fill_type = THEME_FILL_SOLID, .fill_color = 0x253b5c,
        .radius = 18, .text_color = 0xffffff,
    };
    e[THEME_VIDEO_ELEM_LIST] = (theme_elem_t){
        .x = 370, .y = 2, .w = 36, .h = 36, .z = 23, .opacity = 100, .blur = 0.0f,
        .fill_type = THEME_FILL_DEFAULT, .radius = 18, .text_color = 0xffffff,
    };
    e[THEME_VIDEO_ELEM_SETTINGS] = (theme_elem_t){
        .x = 414, .y = 2, .w = 36, .h = 36, .z = 24, .opacity = 100, .blur = 0.0f,
        .fill_type = THEME_FILL_DEFAULT, .radius = 18, .text_color = 0xffffff,
    };
    e[THEME_VIDEO_ELEM_VIDEO] = (theme_elem_t){
        .x = 0, .y = 40, .w = 460, .h = 340, .z = 5, .opacity = 100, .blur = 0.0f,
        .fill_type = THEME_FILL_DEFAULT, .fill_color = 0x000000,
        .radius = 18, .text_color = 0xffffff,
    };
    e[THEME_VIDEO_ELEM_BOTTOM] = (theme_elem_t){
        .x = 0, .y = 380, .w = 460, .h = 80, .z = 25, .opacity = 50, .blur = 0.0f,
        .fill_type = THEME_FILL_DEFAULT, .fill_color = 0x0d1117,
        .radius = 22, .text_color = 0xffffff,
    };
    e[THEME_VIDEO_ELEM_SLIDER] = (theme_elem_t){
        .x = 8, .y = 386, .w = 444, .h = 16, .z = 30, .opacity = 100, .blur = 0.0f,
        .fill_type = THEME_FILL_DEFAULT, .radius = 8, .text_color = 0xffffff,
    };
    e[THEME_VIDEO_ELEM_GRABBER] = (theme_elem_t){
        .x = 160, .y = 438, .w = 140, .h = 22, .z = 31, .opacity = 100, .blur = 0.0f,
        .fill_type = THEME_FILL_DEFAULT, .radius = 11, .text_color = 0xffffff,
    };
    e[THEME_VIDEO_ELEM_POS] = (theme_elem_t){
        .x = 16, .y = 406, .w = 160, .h = 20, .z = 32, .opacity = 80, .blur = 0.0f,
        .fill_type = THEME_FILL_DEFAULT, .radius = 0, .text_color = 0xffffff,
    };
    e[THEME_VIDEO_ELEM_TAP] = (theme_elem_t){
        .x = 0, .y = 40, .w = 460, .h = 340, .z = 40, .opacity = 100, .blur = 0.0f,
        .fill_type = THEME_FILL_DEFAULT, .radius = 0, .text_color = 0xffffff,
    };
    e[THEME_VIDEO_ELEM_CONTROLS] = (theme_elem_t){
        .x = 122, .y = 198, .w = 216, .h = 64, .z = 50, .opacity = 100, .blur = 0.0f,
        .fill_type = THEME_FILL_DEFAULT, .radius = 32, .text_color = 0xffffff,
    };
}

static void set_defaults(theme_music_t *t)
{
    static const theme_elem_t defaults[THEME_ELEM_COUNT] = {
        [THEME_ELEM_BACK] = {.x=14,.y=10,.w=44,.h=44,.z=25,.opacity=100},
        [THEME_ELEM_MENU] = {.x=370,.y=12,.w=40,.h=40,.z=26,.opacity=100},
        [THEME_ELEM_SETTINGS] = {.x=412,.y=12,.w=40,.h=40,.z=27,.opacity=100},
        [THEME_ELEM_BACKGROUND] = { .x = 0,   .y = 0,   .w = 460, .h = 460, .z = 0,
                                    .opacity = 100, .blur = 0.0f,
                                    .fill_type = THEME_FILL_DEFAULT, .fill_color = 0x0d1117,
                                    .fit = THEME_FIT_COVER, .has_image = false },
        [THEME_ELEM_TOPBAR]     = { .x = 0,   .y = 0,   .w = 460, .h = 40,  .z = 20,
                                    .opacity = 100, .blur = 0.0f },
        [THEME_ELEM_COVER]      = { .x = 10,  .y = 44,  .w = 140, .h = 140, .z = 10,
                                    .opacity = 100, .blur = 0.0f },
        [THEME_ELEM_TITLE]      = { .x = 160, .y = 44,  .w = 290, .h = 28,  .z = 11,
                                    .opacity = 100, .blur = 0.0f },
        [THEME_ELEM_ARTIST]     = { .x = 160, .y = 86,  .w = 290, .h = 24,  .z = 12,
                                    .opacity = 100, .blur = 0.0f },
        [THEME_ELEM_ALBUM]      = { .x = 160, .y = 116, .w = 290, .h = 24,  .z = 13,
                                    .opacity = 100, .blur = 0.0f },
        [THEME_ELEM_LYRICS]     = { .x = 0,   .y = 190, .w = 460, .h = 140, .z = 14,
                                    .opacity = 100, .blur = 0.0f },
        [THEME_ELEM_TAP]        = { .x = 0,   .y = 40,  .w = 460, .h = 290, .z = 40,
                                    .opacity = 100, .blur = 0.0f },
        [THEME_ELEM_SLIDER]     = { .x = 10,  .y = 354, .w = 440, .h = 16,  .z = 30,
                                    .opacity = 100, .blur = 0.0f },
        [THEME_ELEM_POS]        = { .x = 10,  .y = 374, .w = 90,  .h = 28,  .z = 21,
                                    .opacity = 100, .blur = 0.0f },
        [THEME_ELEM_DUR]        = { .x = 360, .y = 374, .w = 90,  .h = 28,  .z = 22,
                                    .opacity = 100, .blur = 0.0f },
        [THEME_ELEM_GRABBER]    = { .x = 160, .y = 436, .w = 140, .h = 22,  .z = 31,
                                    .opacity = 100, .blur = 0.0f },
        [THEME_ELEM_CONTROLS]   = { .x = 82,  .y = 188, .w = 296, .h = 84,  .z = 50,
                                    .opacity = 100, .blur = 0.0f },
        [THEME_ELEM_SIDE_LIST]  = { .x = 34,  .y = 400, .w = 44,  .h = 44,  .z = 131,
                                    .opacity = 100, .blur = 0.0f },
        [THEME_ELEM_SIDE_LOOP]  = { .x = 86,  .y = 400, .w = 44,  .h = 44,  .z = 132,
                                    .opacity = 100, .blur = 0.0f },
        [THEME_ELEM_SIDE_VOLUME] = { .x = 330, .y = 400, .w = 44, .h = 44,  .z = 133,
                                    .opacity = 100, .blur = 0.0f },
        [THEME_ELEM_SIDE_OUTPUT] = { .x = 384, .y = 400, .w = 44, .h = 44,  .z = 134,
                                    .opacity = 100, .blur = 0.0f },
    };

    memset(t, 0, sizeof(*t));
    memcpy(t->elem, defaults, sizeof(defaults));
    t->btn_size = 84;
    t->btn_gap = 22;
    home_set_defaults(&t->home);
    video_set_defaults(&t->video);
    for (int i = 0; i < THEME_ELEM_COUNT; ++i) t->elem[i].brightness = 100;
    for (int i = 0; i < THEME_VIDEO_ELEM_COUNT; ++i) t->video.elem[i].brightness = 100;
}

/* Parse one element object into *e. Background image data is decoded into
 * *bg_jpeg / *bg_len; other elements currently only support solid/default fills. */
static void parse_elem_common(jnode_t *n, theme_elem_t *e, const char *elem_name,
                              bool is_background, uint8_t **bg_jpeg, size_t *bg_len)
{
    if (!n || n->type != J_OBJ || !e) {
        return;
    }
    jnode_t *v;

    if ((v = jget(n, "x"))) {
        e->x = (int)jnum(v, e->x);
    }
    if ((v = jget(n, "y"))) {
        e->y = (int)jnum(v, e->y);
    }
    if ((v = jget(n, "w"))) {
        e->w = (int)jnum(v, e->w);
    }
    if ((v = jget(n, "h"))) {
        e->h = (int)jnum(v, e->h);
    }
    e->brightness = clamp_i((int)jnum(jget(n, "brightness"), e->brightness), 0, 200);
    e->x = clamp_i(e->x, 0, 460);
    e->y = clamp_i(e->y, 0, 460);
    e->w = clamp_i(e->w, 1, 460);
    e->h = clamp_i(e->h, 1, 460);

    if ((v = jget(n, "z"))) {
        e->z = clamp_i((int)jnum(v, e->z), 0, 1000);
    }
    if ((v = jget(n, "opacity"))) {
        e->opacity = clamp_i((int)jnum(v, e->opacity), 0, 100);
    }
    if ((v = jget(n, "blur"))) {
        double b = jnum(v, e->blur);
        if (b < 0.0) {
            b = 0.0;
        }
        if (b > 20.0) {
            b = 20.0;
        }
        e->blur = (float)b;
    }
    if ((v = jget(n, "radius"))) {
        e->radius = clamp_i((int)jnum(v, e->radius), 0, 230);
    }
    if ((v = jget(n, "textColor"))) {
        const char *tc = jstr(v);
        if (tc && tc[0] == '#') {
            e->text_color = parse_color(tc);
        }
    }

    v = jget(n, "fill");
    if (v && v->type == J_OBJ) {
        jnode_t *f = jget(v, "type");
        const char *s = jstr(f);
        if (s) {
            e->fill_type = parse_fill_type(s);
        }

        f = jget(v, "color");
        s = jstr(f);
        if (s && s[0] == '#') {
            e->fill_color = parse_color(s);
        }

        f = jget(v, "fit");
        s = jstr(f);
        if (s) {
            e->fit = parse_fit(s);
        }

        f = jget(v, "image");
        s = jstr(f);
        e->has_image = (s && s[0] != 0);

        if (is_background) {
            if (e->fill_type == THEME_FILL_IMAGE && e->has_image) {
                if (strncmp(s, "data:image/jpeg", 15) == 0 ||
                    strncmp(s, "data:image/jpg", 14) == 0) {
                    size_t len = 0;
                    uint8_t *jpg = b64_decode(s, &len);
                    if (jpg && len >= 2 && jpg[0] == 0xFF && jpg[1] == 0xD8) {
                        free(*bg_jpeg);
                        *bg_jpeg = jpg;
                        *bg_len = len;
                        ESP_LOGI(TAG, "Theme background JPEG decoded: %u bytes (%s)",
                                 (unsigned)len, elem_name);
                    } else {
                        if (jpg) {
                            free(jpg);
                        }
                        e->has_image = false;
                        ESP_LOGW(TAG, "Theme background image decode failed (%s)", elem_name);
                    }
                } else {
                    e->has_image = false;
                    ESP_LOGW(TAG, "Theme background image is not JPEG (not supported, %s)", elem_name);
                }
            }
        }
    }
}

static void parse_element(jnode_t *n, int id, theme_music_t *out)
{
    const char *fill = jstr(jget(jget(n, "fill"), "type"));
    if (id >= THEME_ELEM_CONTROLS ||
        ((id == THEME_ELEM_COVER || id == THEME_ELEM_LYRICS || id == THEME_ELEM_TOPBAR) &&
         fill && !strcmp(fill, "gradient"))) {
        read_button_style(&out->elem[id].button, n);
    }
    parse_elem_common(n, &out->elem[id], s_elem_names[id], id == THEME_ELEM_BACKGROUND,
                      &out->background_jpeg, &out->background_jpeg_len);
}

static void parse_video_element(jnode_t *n, int id, theme_video_t *out)
{
    if (id == THEME_VIDEO_ELEM_CONTROLS || (id >= THEME_VIDEO_ELEM_BACK && id <= THEME_VIDEO_ELEM_SETTINGS))
        read_button_style(&out->elem[id].button, n);
    parse_elem_common(n, &out->elem[id], s_video_elem_names[id],
                      id == THEME_VIDEO_ELEM_BACKGROUND,
                      &out->background_jpeg, &out->background_jpeg_len);
}

static void read_control_buttons(jnode_t *page, const char *page_name, theme_png_t *out)
{
    if (!page || page->type != J_OBJ) {
        return;
    }
    jnode_t *ba = jget(page, "buttonActions");
    if (ba && ba->type == J_OBJ) {
        static const char *const slots[3] = { "prev", "play", "next" };
        static const char *const defaults[3] = { "prev", "play_pause", "next" };
        for (int i = 0; i < 3; i++) {
            jnode_t *a = jget(ba, slots[i]);
            jnode_t *idn = jget(a, "id");
            const char *id = jstr(idn);
            if (id && strcmp(id, defaults[i]) != 0) {
                ESP_LOGW(TAG, "%s custom action '%s' for '%s' is not implemented",
                         page_name, id, slots[i]);
            }
        }
    }
    jnode_t *icons = jget(page, "buttonIcons");
    static const char *const slots[THEME_ICON_COUNT] = {"prev","play","pause","next","replay"};
    for (int i = 0; i < THEME_ICON_COUNT; i++)
        read_button_png(&out[i], jstr(jget(icons, slots[i])));
}

/* pages.video is optional; old themes keep the firmware default video layout. */
static bool parse_video_section(jnode_t *video, theme_music_t *out)
{
    if (!video || video->type != J_OBJ) {
        return false;
    }
    jnode_t *els = jget(video, "elements");
    if (!els || els->type != J_OBJ) {
        ESP_LOGW(TAG, "Theme video section missing elements");
        return false;
    }

    jnode_t *v;
    if ((v = jget(video, "btnSize"))) {
        out->video.btn_size = clamp_i((int)jnum(v, out->video.btn_size), 32, 140);
    }
    if ((v = jget(video, "btnGap"))) {
        out->video.btn_gap = clamp_i((int)jnum(v, out->video.btn_gap), 0, 80);
    }

    for (int i = 0; i < THEME_VIDEO_ELEM_COUNT; i++) {
        jnode_t *en = jget(els, s_video_elem_names[i]);
        if (en && en->type == J_OBJ) {
            parse_video_element(en, i, &out->video);
        }
    }

    int cc = 0;
    for (jnode_t *cn = els->child; cn; cn = cn->next) {
        if (!cn->key || is_fixed_video_elem_key(cn->key)) {
            continue;
        }
        const char *ks = jstr(jget(cn, "kind"));
        if (!ks || strcmp(ks, "custom") != 0) {
            continue;
        }
        if (cc >= THEME_CUSTOM_MAX) {
            ESP_LOGW(TAG, "Too many video custom layers; maximum %d, ignore '%s'",
                     THEME_CUSTOM_MAX, cn->key);
            break;
        }
        if (parse_custom_layer(cn, &out->video.custom[cc])) {
            cc++;
        }
    }
    out->video.custom_count = cc;
    if (cc > 0) {
        ESP_LOGI(TAG, "Video custom layers loaded: %d", cc);
    }
    read_control_buttons(video, "video", out->video.icons);
    out->video.loaded = true;
    return true;
}

static theme_menu_t s_menus[MENU_COUNT];
static const char *const menu_keys[MENU_COUNT] = {"musicMenu", "videoMenu", "quick", "settings", "apps", "shelf", "readerMenu", "gallery", "viewer", "transfer"};

const theme_menu_t *theme_menu_get(theme_menu_id_t id)
{
    return &s_menus[id];
}

static void menu_read_style(theme_menu_element_t *item, jnode_t *node)
{
    if (!node || node->type != J_OBJ) return;
    theme_elem_t *e = &item->style;
    parse_elem_common(node, e, item->id, false, NULL, NULL);
    if (item->kind == MENU_BUTTON) {
        read_button_style(&e->button, node);
        if (!strcmp(item->id, "wifiPower") || !strcmp(item->id, "btPower") || strstr(item->id, "Value"))
            e->button.hide_title = false;
    }
    if (e->x + e->w > 460) e->x = 460 - e->w;
    if (e->y + e->h > 460) e->y = 460 - e->h;
    const char *caption = jstr(jget(node, "caption"));
    if (caption && *caption && strlen(caption) < sizeof(item->title) &&
        (item->kind == MENU_TEXT || item->kind == MENU_BUTTON) && !strstr(item->id, "Value"))
        snprintf(item->title, sizeof(item->title), "%s", caption);
    const char *active = jstr(jget(node, "activeColor"));
    if (active && active[0] == '#') item->active_color = parse_color(active);
}

/* 单一默认布局来源。即使 TF 卡主题早于 v6，也能构造应用和菜单。 */
static void menu_defaults(void)
{
    jnode_t *root = jparse(resource_builtin("theme.json"));
    jnode_t *pages = jget(root, "pages");
    for (int i = 0; i < MENU_COUNT; ++i) {
        jnode_t *els = jget(jget(pages, menu_keys[i]), "elements");
        if (!els) continue;
        theme_menu_t *m = &s_menus[i];
        int count = 0;
        for (jnode_t *n = els->child; n; n = n->next) ++count;
        m->items = calloc(count, sizeof(*m->items));
        if (!m->items) {
            ESP_LOGE(TAG, "Cannot allocate menu %s", menu_keys[i]);
            continue;
        }
        for (jnode_t *n = els->child; n; n = n->next) {
            const char *kind = jstr(jget(n, "kind"));
            const char *title = jstr(jget(n, "name"));
            if (!n->key || !kind || !title) continue;
            theme_menu_element_t *item = &m->items[m->count++];
            snprintf(item->id, sizeof(item->id), "%s", n->key);
            snprintf(item->title, sizeof(item->title), "%s", title);
            item->kind = !strcmp(kind,"menuButton") ? MENU_BUTTON :
                         !strcmp(kind,"menuText") ? MENU_TEXT :
                         !strcmp(kind,"menuSlider") ? MENU_SLIDER : MENU_PANEL;
            item->style.brightness = item->style.opacity = 100;
            menu_read_style(item, n);
        }
    }
    jfree(root);
}

static void menu_overrides(jnode_t *pages)
{
    for (int i = 0; i < MENU_COUNT; ++i) {
        jnode_t *els = jget(jget(pages, menu_keys[i]), "elements");
        theme_menu_t *m = &s_menus[i];
        if (els) {
            for (int j = 0; j < m->count; ++j) {
                theme_menu_element_t *item = &m->items[j];
                menu_read_style(item, jget(els, item->id));
                /* Never strand users on a full-screen app without an exit. */
                if (i >= MENU_SHELF && !strcmp(item->id, "close")) {
                    theme_elem_t *e = &item->style;
                    if (!e->opacity) e->opacity = 100;
                    if (e->w < 32) e->w = 32;
                    if (e->h < 32) e->h = 32;
                    if (e->x + e->w > 460) e->x = 460 - e->w;
                    if (e->y + e->h > 460) e->y = 460 - e->h;
                }
            }
        }
        ESP_LOGI(TAG, "%s: %d elements (%s)", menu_keys[i], m->count, els ? "theme" : "default");
    }
}

static bool load_from_text(const char *text, const char *source, theme_music_t *out, int min_version)
{
    jnode_t *root = jparse(text);
    if (!root) {
        return false;
    }

    bool ok = false;
    if (root->type != J_OBJ) {
        ESP_LOGE(TAG, "Theme JSON root is not an object");
        goto done;
    }

    jnode_t *version = jget(root, "version");
    jnode_t *pages = jget(root, "pages");
    jnode_t *music = jget(pages, "music");
    jnode_t *els = jget(music, "elements");
    int theme_ver = (int)jnum(version, 0);
    if (theme_ver < min_version) {
        ESP_LOGI(TAG, "Theme v%d must be re-exported as v%d to override %s", theme_ver, min_version, source);
        goto done;
    }
    if (!music || music->type != J_OBJ || !els || els->type != J_OBJ) {
        ESP_LOGE(TAG, "Theme JSON missing pages.music.elements");
        goto done;
    }
    ESP_LOGI(TAG, "Parsing theme JSON v%d", theme_ver);

    jnode_t *bs = jget(music, "btnSize");
    jnode_t *bg = jget(music, "btnGap");
    out->btn_size = clamp_i((int)jnum(bs, out->btn_size), 32, 140);
    out->btn_gap = clamp_i((int)jnum(bg, out->btn_gap), 0, 80);

    for (int i = 0; i < THEME_ELEM_COUNT; i++) {
        jnode_t *en = jget(els, s_elem_names[i]);
        if (!en || en->type != J_OBJ) {
            /* 新增的底栏四键图层对旧主题可选，缺失时沿用 set_defaults() 的位置。 */
            if (i >= THEME_ELEM_SIDE_LIST) {
                ESP_LOGI(TAG, "Theme JSON missing optional element '%s'; using default", s_elem_names[i]);
                continue;
            }
            ESP_LOGE(TAG, "Theme JSON missing element '%s'", s_elem_names[i]);
            goto done;
        }
        parse_element(en, i, out);
    }

    /* 扫描额外的 kind=="custom" 元素；固定元素之后按原顺序保存，供音乐页创建。 */
    for (jnode_t *cn = els->child; cn; cn = cn->next) {
        if (!cn->key || is_fixed_elem_key(cn->key)) {
            continue;
        }
        jnode_t *kind = jget(cn, "kind");
        const char *ks = jstr(kind);
        if (!ks || strcmp(ks, "custom") != 0) {
            continue;
        }
        if (out->custom_count >= THEME_CUSTOM_MAX) {
            ESP_LOGW(TAG, "Too many custom layers; maximum %d, ignore '%s'",
                     THEME_CUSTOM_MAX, cn->key);
            break;
        }
        if (parse_custom_layer(cn, &out->custom[out->custom_count])) {
            out->custom_count++;
        }
    }
    if (out->custom_count > 0) {
        ESP_LOGI(TAG, "Custom layers loaded: %d", out->custom_count);
    }

    /* 首页 pages.home 可选；旧主题缺失时保持 set_defaults() 的单页默认布局。 */
    jnode_t *home = jget(pages, "home");
    if (home) {
        if (parse_home_section(home, out)) {
            if (theme_ver < 6) migrate_legacy_home(&out->home);
            ESP_LOGI(TAG, "Home layout loaded: %d pages, %d tiles",
                     out->home.page_count, out->home.tile_count);
        } else {
            ESP_LOGW(TAG, "Theme home section invalid; keeping default home layout");
        }
    }

    /* 视频页 pages.video 仅在 v5 起有效；v3/v4 的旧视频节（7 元素、84px 按钮）
     * 从未被旧固件应用过，这里忽略它并回退新默认布局/音乐背景，避免旧配置带偏新 UI。 */
    jnode_t *video = jget(pages, "video");
    if (video) {
        if (theme_ver >= 5) {
            if (parse_video_section(video, out)) {
                ESP_LOGI(TAG, "Video layout loaded: %d elements, %d custom layers",
                         THEME_VIDEO_ELEM_COUNT, out->video.custom_count);
            } else {
                ESP_LOGW(TAG, "Theme video section invalid; keeping default video layout");
            }
        } else {
            ESP_LOGI(TAG, "Ignoring legacy pages.video (theme v%d); using default video layout",
                     theme_ver);
        }
    }

    /* 图标覆盖播放控件的外观，动作继续使用播放器回调。 */
    read_control_buttons(music, "music", out->icons);
    menu_overrides(theme_ver >= 7 ? pages : NULL);

    snprintf(out->source, sizeof(out->source), "%s", source);
    out->loaded = true;
    ok = true;

done:
    jfree(root);
    if (!ok) {
        free(out->background_jpeg);
        out->background_jpeg = NULL;
        out->background_jpeg_len = 0;
        free(out->video.background_jpeg);
        out->video.background_jpeg = NULL;
        out->video.background_jpeg_len = 0;
        out->video.loaded = false;
        out->loaded = false;
    }
    return ok;
}

static char *read_text_file(const char *path)
{
    return (char *)resource_read(path, THEME_MAX_JSON_BYTES, true, NULL);
}

static theme_music_t s_theme;
static bool s_inited = false;

void theme_init(void)
{
    if (s_inited) {
        return;
    }
    s_inited = true;

    set_defaults(&s_theme);
    menu_defaults();

    /* theme_music_t 现含首页磁贴数组；静态临时对象避免占用主任务栈。 */
    static theme_music_t tmp;

    static const char *const paths[] = {
        "/sdcard/theme.json",
        "/sdcard/theme/theme.json",
    };
    for (size_t i = 0; !diag_safe() && i < sizeof(paths) / sizeof(paths[0]); i++) {
        char *text = read_text_file(paths[i]);
        if (!text) {
            continue;
        }
        set_defaults(&tmp);
        ESP_LOGI(TAG, "Trying theme file: %s", paths[i]);
        if (load_from_text(text, paths[i], &tmp, 7)) {
            s_theme = tmp;
            free(text);
            ESP_LOGI(TAG, "Theme loaded from %s, btn=%dx%d, bg=%u bytes, home=%dx%d",
                     s_theme.source, s_theme.btn_size, s_theme.btn_gap,
                     (unsigned)s_theme.background_jpeg_len,
                     s_theme.home.page_count, s_theme.home.tile_count);
            ESP_LOGI(TAG, "Video layout: %s, bg=%u bytes, custom=%d",
                     s_theme.video.loaded ? "theme" : "default",
                     (unsigned)s_theme.video.background_jpeg_len,
                     s_theme.video.custom_count);
            return;
        }
        free(text);
    }

    set_defaults(&tmp);
    ESP_LOGI(TAG, "Trying embedded theme JSON");
    if (load_from_text(resource_builtin("theme.json"), "embedded", &tmp, 7)) {
        s_theme = tmp;
        ESP_LOGI(TAG, "Theme loaded from embedded default, btn=%dx%d, bg=%u bytes, home=%dx%d",
                 s_theme.btn_size, s_theme.btn_gap,
                 (unsigned)s_theme.background_jpeg_len,
                 s_theme.home.page_count, s_theme.home.tile_count);
        ESP_LOGI(TAG, "Video layout: %s, bg=%u bytes, custom=%d",
                 s_theme.video.loaded ? "theme" : "default",
                 (unsigned)s_theme.video.background_jpeg_len,
                 s_theme.video.custom_count);
        return;
    }
    ESP_LOGE(TAG, "No valid theme found; firmware default layout will be used");
}

const theme_music_t *theme_music_get(void)
{
    return &s_theme;
}

void theme_release_home_art(const theme_home_tile_t *tile)
{
    for (int i = 0; i < s_theme.home.tile_count; ++i) {
        theme_home_tile_t *t = &s_theme.home.tiles[i];
        if (t != tile) continue;
        free(t->art_png);
        t->art_png = NULL;
        t->art_len = 0;
        return;
    }
}

const theme_home_t *theme_home_get(void)
{
    return &s_theme.home;
}

const theme_video_t *theme_video_get(void)
{
    return &s_theme.video;
}
