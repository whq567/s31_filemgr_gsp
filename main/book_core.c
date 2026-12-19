/*
 * 图书解析核心：EPUB2/3 (ZIP stored/deflate)、XHTML 正文、UTF-8 TXT、
 * 书架扫描和阅读进度存储。所有大块缓冲使用 PSRAM，解析过程中不落盘。
 */
#include "book_core.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

#if defined(BOOK_HOST_TEST)
#include <zlib.h>
#else
#include "miniz.h"
#endif

#define BK_ZIP_MAX_ENTRIES      512
#define BK_ZIP_MAX_CENTRAL      (2u * 1024u * 1024u)
#define BK_ZIP_EOCD_MAX         (22u + 65535u)
#define BK_ID_MAX               64
#define BK_SCAN_MAX_DEPTH       4
#define BK_PROGRESS_FILE_MAX    (64u * 1024u)

#define BK_EOCD_SIG             0x06054b50u
#define BK_CENTRAL_SIG          0x02014b50u
#define BK_LOCAL_SIG            0x04034b50u

typedef struct {
    char name[BOOK_PATH_MAX];
    uint32_t local_off;
    uint32_t comp_size;
    uint32_t uncomp_size;
    uint32_t crc;
    uint16_t method;
} bk_zip_entry_t;

struct book {
    FILE *fp;
    bool is_txt;
    uint32_t file_size;
    char path[BOOK_PATH_MAX];
    bk_zip_entry_t *entries;
    int entry_count;
    char (*chapters)[BOOK_PATH_MAX];
    int chapter_count;
};

static void *bk_alloc(size_t n)
{
    if (!n) {
        n = 1;
    }
#ifdef ESP_PLATFORM
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) {
        return p;
    }
#endif
    return malloc(n);
}

static void bk_free(void *p)
{
    free(p);
}

static int bk_ascii_lower(int c)
{
    return (c >= 'A' && c <= 'Z') ? c + ('a' - 'A') : c;
}

static bool bk_is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static bool bk_is_text_space(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}

static bool bk_ends_with_ci(const char *s, const char *suffix)
{
    if (!s || !suffix) {
        return false;
    }
    size_t sl = strlen(s);
    size_t xl = strlen(suffix);
    if (sl < xl) {
        return false;
    }
    const char *p = s + sl - xl;
    for (size_t i = 0; i < xl; i++) {
        if (bk_ascii_lower((unsigned char)p[i]) !=
            bk_ascii_lower((unsigned char)suffix[i])) {
            return false;
        }
    }
    return true;
}

static bool bk_ci_equal_n(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (bk_ascii_lower((unsigned char)a[i]) !=
            bk_ascii_lower((unsigned char)b[i])) {
            return false;
        }
    }
    return true;
}

static bool bk_ci_equal(const char *a, const char *b)
{
    if (!a || !b) {
        return false;
    }
    size_t al = strlen(a);
    return strlen(b) == al && bk_ci_equal_n(a, b, al);
}

static int bk_ci_cmp(const char *a, const char *b)
{
    while (*a && *b) {
        int ca = bk_ascii_lower((unsigned char)*a++);
        int cb = bk_ascii_lower((unsigned char)*b++);
        if (ca != cb) {
            return ca - cb;
        }
    }
    return (unsigned char)*a - (unsigned char)*b;
}

static uint16_t bk_get16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t bk_get32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* ---------------- UTF-8 ---------------- */

typedef struct {
    uint8_t need;
    uint8_t lo;
    uint8_t hi;
} bk_utf8_t;

static bool bk_utf8_feed(bk_utf8_t *st, const uint8_t *data, size_t len, bool reject_nul)
{
    for (size_t i = 0; i < len; i++) {
        uint8_t b = data[i];
        if (st->need) {
            if (b < st->lo || b > st->hi) {
                return false;
            }
            st->need--;
            st->lo = 0x80;
            st->hi = 0xBF;
            continue;
        }
        if (b == 0 && reject_nul) {
            return false;
        }
        if (b < 0x80) {
            continue;
        }
        if (b >= 0xC2 && b <= 0xDF) {
            st->need = 1;
            st->lo = 0x80;
            st->hi = 0xBF;
        } else if (b == 0xE0) {
            st->need = 2;
            st->lo = 0xA0;
            st->hi = 0xBF;
        } else if (b >= 0xE1 && b <= 0xEC) {
            st->need = 2;
            st->lo = 0x80;
            st->hi = 0xBF;
        } else if (b == 0xED) {
            st->need = 2;
            st->lo = 0x80;
            st->hi = 0x9F;
        } else if (b >= 0xEE && b <= 0xEF) {
            st->need = 2;
            st->lo = 0x80;
            st->hi = 0xBF;
        } else if (b == 0xF0) {
            st->need = 3;
            st->lo = 0x90;
            st->hi = 0xBF;
        } else if (b >= 0xF1 && b <= 0xF3) {
            st->need = 3;
            st->lo = 0x80;
            st->hi = 0xBF;
        } else if (b == 0xF4) {
            st->need = 3;
            st->lo = 0x80;
            st->hi = 0x8F;
        } else {
            return false;
        }
    }
    return true;
}

static bool bk_utf8_valid(const char *data, size_t len, bool reject_nul)
{
    bk_utf8_t st = {0, 0, 0};
    return bk_utf8_feed(&st, (const uint8_t *)data, len, reject_nul) && st.need == 0;
}

static size_t bk_utf8_encode(uint32_t cp, char out[4])
{
    if (cp <= 0x7F) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp <= 0x7FF) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp <= 0xFFFF) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

static bool bk_txt_file_utf8(const char *path)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return false;
    }
    bk_utf8_t st = {0, 0, 0};
    uint8_t buf[1024];
    bool ok = true;
    for (;;) {
        size_t n = fread(buf, 1, sizeof(buf), fp);
        if (n && !bk_utf8_feed(&st, buf, n, true)) {
            ok = false;
            break;
        }
        if (n < sizeof(buf)) {
            if (ferror(fp)) {
                ok = false;
            }
            break;
        }
    }
    if (ok && st.need) {
        ok = false;
    }
    fclose(fp);
    return ok;
}

/* ---------------- 路径 ---------------- */

static bool bk_hex_digit(char c, unsigned *v)
{
    if (c >= '0' && c <= '9') {
        *v = (unsigned)(c - '0');
        return true;
    }
    if (c >= 'a' && c <= 'f') {
        *v = (unsigned)(c - 'a' + 10);
        return true;
    }
    if (c >= 'A' && c <= 'F') {
        *v = (unsigned)(c - 'A' + 10);
        return true;
    }
    return false;
}

/*
 * 把 rel 解析到归档路径：base 为目录（可为空），uri=true 时按 OPF href
 * 处理（去掉 #/?? 并解析 %XX）。结果不含前导 '/'，不允许越出归档根。
 */
static book_err_t bk_resolve_path(const char *base, const char *rel, bool uri,
                                  char *out, size_t out_sz)
{
    if (!rel || !out || !out_sz) {
        return BOOK_ERR_ARG;
    }
    out[0] = 0;
    char decoded[BOOK_PATH_MAX];
    const char *src = rel;
    if (uri) {
        size_t raw_len = strcspn(rel, "#?");
        if (raw_len >= sizeof(decoded)) {
            return BOOK_ERR_TOO_LARGE;
        }
        size_t di = 0;
        for (size_t i = 0; i < raw_len; i++) {
            unsigned char c = (unsigned char)rel[i];
            if (c == '%' && i + 2 < raw_len) {
                unsigned hi = 0, lo = 0;
                if (bk_hex_digit(rel[i + 1], &hi) && bk_hex_digit(rel[i + 2], &lo)) {
                    c = (unsigned char)((hi << 4) | lo);
                    i += 2;
                }
            }
            if (!c) {
                return BOOK_ERR_FORMAT;
            }
            decoded[di++] = (char)c;
        }
        decoded[di] = 0;
        src = decoded;
    }
    if (src[0] == '/') {
        base = "";
        src++;
    }
    if (base && base[0]) {
        size_t bl = strlen(base);
        if (bl >= out_sz) {
            return BOOK_ERR_TOO_LARGE;
        }
        memcpy(out, base, bl + 1);
    }
    const char *p = src;
    while (*p) {
        while (*p == '/') {
            p++;
        }
        if (!*p) {
            break;
        }
        const char *e = p;
        while (*e && *e != '/') {
            e++;
        }
        size_t n = (size_t)(e - p);
        if (n == 1 && p[0] == '.') {
            /* current component */
        } else if (n == 2 && p[0] == '.' && p[1] == '.') {
            if (!out[0]) {
                return BOOK_ERR_FORMAT;
            }
            char *slash = strrchr(out, '/');
            if (slash) {
                *slash = 0;
            } else {
                out[0] = 0;
            }
        } else {
            for (size_t i = 0; i < n; i++) {
                unsigned char c = (unsigned char)p[i];
                if (c == '\\' || c < 0x20 || c == 0x7F) {
                    return BOOK_ERR_FORMAT;
                }
            }
            size_t olen = strlen(out);
            if (olen + (olen ? 1 : 0) + n >= out_sz) {
                return BOOK_ERR_TOO_LARGE;
            }
            if (olen) {
                out[olen++] = '/';
            }
            memcpy(out + olen, p, n);
            out[olen + n] = 0;
        }
        p = e;
        if (*p == '/') {
            p++;
        }
    }
    if (!out[0]) {
        return BOOK_ERR_FORMAT;
    }
    return BOOK_OK;
}

static void bk_dirname(const char *path, char *out, size_t out_sz)
{
    const char *slash = strrchr(path, '/');
    if (!slash || !out_sz) {
        if (out && out_sz) {
            out[0] = 0;
        }
        return;
    }
    size_t n = (size_t)(slash - path);
    if (n >= out_sz) {
        n = out_sz - 1;
    }
    memcpy(out, path, n);
    out[n] = 0;
}

/* ---------------- XML tokenizer ---------------- */

typedef enum {
    BK_TOK_TEXT,
    BK_TOK_CDATA,
    BK_TOK_START,
    BK_TOK_END,
} bk_tok_kind_t;

typedef struct {
    bk_tok_kind_t kind;
    const char *ptr;
    size_t len;
    const char *name;
    size_t name_len;
    const char *attrs;
    size_t attrs_len;
    bool self_closing;
} bk_tok_t;

static const char *bk_find_seq(const char *p, const char *end, const char *needle, size_t n)
{
    if (!n || (size_t)(end - p) < n) {
        return NULL;
    }
    const char *limit = end - n;
    for (; p <= limit; p++) {
        if (p[0] == needle[0] && memcmp(p, needle, n) == 0) {
            return p;
        }
    }
    return NULL;
}

static int bk_xml_next(const char **cursor, const char *end, bk_tok_t *tok)
{
    const char *p = *cursor;
    while (p < end) {
        if (*p != '<') {
            const char *q = memchr(p, '<', (size_t)(end - p));
            if (!q) {
                q = end;
            }
            if (q > p) {
                memset(tok, 0, sizeof(*tok));
                tok->kind = BK_TOK_TEXT;
                tok->ptr = p;
                tok->len = (size_t)(q - p);
                *cursor = q;
                return 1;
            }
            p = q;
            if (p >= end) {
                break;
            }
        }
        if ((size_t)(end - p) >= 4 && memcmp(p, "<!--", 4) == 0) {
            const char *q = bk_find_seq(p + 4, end, "-->", 3);
            if (!q) {
                return -1;
            }
            p = q + 3;
            continue;
        }
        if ((size_t)(end - p) >= 9 && memcmp(p, "<![CDATA[", 9) == 0) {
            const char *q = bk_find_seq(p + 9, end, "]]>", 3);
            if (!q) {
                return -1;
            }
            memset(tok, 0, sizeof(*tok));
            tok->kind = BK_TOK_CDATA;
            tok->ptr = p + 9;
            tok->len = (size_t)(q - (p + 9));
            *cursor = q + 3;
            return 1;
        }
        if ((size_t)(end - p) >= 2 && p[1] == '?') {
            const char *q = bk_find_seq(p + 2, end, "?>", 2);
            if (!q) {
                return -1;
            }
            p = q + 2;
            continue;
        }
        if ((size_t)(end - p) >= 2 && p[1] == '!') {
            const char *q = p + 2;
            int bracket = 0;
            int quote = 0;
            bool closed = false;
            while (q < end) {
                char c = *q++;
                if (quote) {
                    if (c == quote) {
                        quote = 0;
                    }
                } else if (c == '"' || c == '\'') {
                    quote = c;
                } else if (c == '[') {
                    bracket++;
                } else if (c == ']') {
                    if (bracket) {
                        bracket--;
                    }
                } else if (c == '>' && bracket == 0) {
                    closed = true;
                    break;
                }
            }
            if (!closed) {
                return -1;
            }
            p = q;
            continue;
        }
        {
            bool closing = false;
            const char *q = p + 1;
            if (q < end && *q == '/') {
                closing = true;
                q++;
            }
            while (q < end && bk_is_space(*q)) {
                q++;
            }
            const char *name = q;
            while (q < end && !bk_is_space(*q) && *q != '/' && *q != '>') {
                q++;
            }
            if (q == name) {
                return -1;
            }
            const char *name_end = q;
            const char *attrs_start = name_end;
            int quote = 0;
            const char *gt = NULL;
            while (q < end) {
                char c = *q;
                if (quote) {
                    if (c == quote) {
                        quote = 0;
                    }
                } else if (c == '"' || c == '\'') {
                    quote = c;
                } else if (c == '>') {
                    gt = q;
                    break;
                }
                q++;
            }
            if (!gt) {
                return -1;
            }
            const char *attrs_end = gt;
            while (attrs_end > attrs_start && bk_is_space(attrs_end[-1])) {
                attrs_end--;
            }
            bool self_closing = false;
            if (!closing && attrs_end > attrs_start && attrs_end[-1] == '/') {
                self_closing = true;
                attrs_end--;
                while (attrs_end > attrs_start && bk_is_space(attrs_end[-1])) {
                    attrs_end--;
                }
            }
            memset(tok, 0, sizeof(*tok));
            tok->kind = closing ? BK_TOK_END : BK_TOK_START;
            tok->name = name;
            tok->name_len = (size_t)(name_end - name);
            tok->attrs = attrs_start;
            tok->attrs_len = (size_t)(attrs_end - attrs_start);
            tok->self_closing = self_closing;
            *cursor = gt + 1;
            return 1;
        }
    }
    *cursor = end;
    return 0;
}

static void bk_local_name(const char *name, size_t len, const char **local, size_t *local_len)
{
    const char *last = NULL;
    for (size_t i = 0; i < len; i++) {
        if (name[i] == ':') {
            last = &name[i];
        }
    }
    if (last) {
        *local = last + 1;
        *local_len = len - (size_t)(last - name) - 1;
    } else {
        *local = name;
        *local_len = len;
    }
}

static bool bk_name_is(const char *name, size_t len, const char *literal)
{
    size_t n = strlen(literal);
    return len == n && bk_ci_equal_n(name, literal, n);
}

/* ---------------- 实体与 XHTML 正文 ---------------- */

typedef struct {
    const char *name;
    uint32_t cp;
} bk_entity_t;

static const bk_entity_t bk_entities[] = {
    {"amp", 0x26}, {"lt", 0x3C}, {"gt", 0x3E}, {"quot", 0x22}, {"apos", 0x27},
    {"nbsp", 0xA0}, {"iexcl", 0xA1}, {"cent", 0xA2}, {"pound", 0xA3},
    {"curren", 0xA4}, {"yen", 0xA5}, {"brvbar", 0xA6}, {"sect", 0xA7},
    {"uml", 0xA8}, {"copy", 0xA9}, {"ordf", 0xAA}, {"laquo", 0xAB},
    {"not", 0xAC}, {"shy", 0xAD}, {"reg", 0xAE}, {"macr", 0xAF},
    {"deg", 0xB0}, {"plusmn", 0xB1}, {"sup2", 0xB2}, {"sup3", 0xB3},
    {"acute", 0xB4}, {"micro", 0xB5}, {"para", 0xB6}, {"middot", 0xB7},
    {"cedil", 0xB8}, {"sup1", 0xB9}, {"ordm", 0xBA}, {"raquo", 0xBB},
    {"frac14", 0xBC}, {"frac12", 0xBD}, {"frac34", 0xBE}, {"iquest", 0xBF},
    {"times", 0xD7}, {"divide", 0xF7},
    {"ensp", 0x2002}, {"emsp", 0x2003}, {"thinsp", 0x2009},
    {"zwnj", 0x200C}, {"zwj", 0x200D}, {"lrm", 0x200E}, {"rlm", 0x200F},
    {"ndash", 0x2013}, {"mdash", 0x2014}, {"lsquo", 0x2018},
    {"rsquo", 0x2019}, {"sbquo", 0x201A}, {"ldquo", 0x201C},
    {"rdquo", 0x201D}, {"bdquo", 0x201E}, {"dagger", 0x2020},
    {"Dagger", 0x2021}, {"bull", 0x2022}, {"hellip", 0x2026},
    {"permil", 0x2030}, {"prime", 0x2032}, {"Prime", 0x2033},
    {"lsaquo", 0x2039}, {"rsaquo", 0x203A}, {"oline", 0x203E},
    {"euro", 0x20AC}, {"trade", 0x2122},
    {"larr", 0x2190}, {"uarr", 0x2191}, {"rarr", 0x2192},
    {"darr", 0x2193}, {"harr", 0x2194}, {"crarr", 0x21B5},
    {"forall", 0x2200}, {"part", 0x2202}, {"exist", 0x2203},
    {"empty", 0x2205}, {"nabla", 0x2207}, {"isin", 0x2208},
    {"notin", 0x2209}, {"ni", 0x220B}, {"prod", 0x220F},
    {"sum", 0x2211}, {"minus", 0x2212}, {"lowast", 0x2217},
    {"radic", 0x221A}, {"prop", 0x221D}, {"infin", 0x221E},
    {"ang", 0x2220}, {"and", 0x2227}, {"or", 0x2228}, {"cap", 0x2229},
    {"cup", 0x222A}, {"int", 0x222B}, {"there4", 0x2234},
    {"sim", 0x223C}, {"cong", 0x2245}, {"asymp", 0x2248},
    {"ne", 0x2260}, {"equiv", 0x2261}, {"le", 0x2264}, {"ge", 0x2265},
    {"sub", 0x2282}, {"sup", 0x2283}, {"nsub", 0x2284},
    {"sube", 0x2286}, {"supe", 0x2287}, {"oplus", 0x2295},
    {"otimes", 0x2297}, {"perp", 0x22A5}, {"sdot", 0x22C5},
    {"lceil", 0x2308}, {"rceil", 0x2309}, {"lfloor", 0x230A},
    {"rfloor", 0x230B}, {"lang", 0x2329}, {"rang", 0x232A},
    {"loz", 0x25CA}, {"spades", 0x2660}, {"clubs", 0x2663},
    {"hearts", 0x2665}, {"diams", 0x2666},
    {"alpha", 0x3B1}, {"beta", 0x3B2}, {"gamma", 0x3B3},
    {"delta", 0x3B4}, {"epsilon", 0x3B5}, {"zeta", 0x3B6},
    {"eta", 0x3B7}, {"theta", 0x3B8}, {"iota", 0x3B9},
    {"kappa", 0x3BA}, {"lambda", 0x3BB}, {"mu", 0x3BC},
    {"nu", 0x3BD}, {"xi", 0x3BE}, {"omicron", 0x3BF},
    {"pi", 0x3C0}, {"rho", 0x3C1}, {"sigma", 0x3C3},
    {"tau", 0x3C4}, {"upsilon", 0x3C5}, {"phi", 0x3C6},
    {"chi", 0x3C7}, {"psi", 0x3C8}, {"omega", 0x3C9},
    {"Alpha", 0x391}, {"Beta", 0x392}, {"Gamma", 0x393},
    {"Delta", 0x394}, {"Theta", 0x398}, {"Lambda", 0x39B},
    {"Pi", 0x3A0}, {"Sigma", 0x3A3}, {"Phi", 0x3A6},
    {"Psi", 0x3A8}, {"Omega", 0x3A9},
};

static bool bk_entity_at(const char *p, const char *end, uint32_t *cp, size_t *used)
{
    if (p >= end || *p != '&' || p + 1 >= end) {
        return false;
    }
    const char *q = p + 1;
    if (*q == '#') {
        q++;
        bool hex = false;
        if (q < end && (*q == 'x' || *q == 'X')) {
            hex = true;
            q++;
        }
        uint32_t v = 0;
        unsigned digits = 0;
        while (q < end && digits < 8) {
            unsigned d = 0;
            if (hex) {
                if (!bk_hex_digit(*q, &d)) {
                    break;
                }
            } else {
                if (*q < '0' || *q > '9') {
                    break;
                }
                d = (unsigned)(*q - '0');
            }
            v = v * (hex ? 16u : 10u) + d;
            q++;
            digits++;
        }
        if (!digits || q >= end || *q != ';') {
            return false;
        }
        q++;
        if (!v || v > 0x10FFFFu || (v >= 0xD800u && v <= 0xDFFFu)) {
            v = 0xFFFDu;
        }
        *cp = v;
        *used = (size_t)(q - p);
        return true;
    }
    const char *name = q;
    while (q < end && (size_t)(q - name) < 12 &&
           ((*q >= 'A' && *q <= 'Z') || (*q >= 'a' && *q <= 'z') ||
            (*q >= '0' && *q <= '9'))) {
        q++;
    }
    if (q == name || q >= end || *q != ';') {
        return false;
    }
    size_t n = (size_t)(q - name);
    for (size_t i = 0; i < sizeof(bk_entities) / sizeof(bk_entities[0]); i++) {
        if (strlen(bk_entities[i].name) == n &&
            memcmp(bk_entities[i].name, name, n) == 0) {
            *cp = bk_entities[i].cp;
            *used = n + 2;
            return true;
        }
    }
    return false;
}

static int bk_xml_attr(const char *attrs, size_t len, const char *wanted,
                       char *out, size_t out_sz)
{
    if (!attrs || !wanted || !out || !out_sz) {
        return -1;
    }
    size_t wlen = strlen(wanted);
    size_t i = 0;
    while (i < len) {
        while (i < len && bk_is_space(attrs[i])) {
            i++;
        }
        if (i >= len) {
            break;
        }
        size_t name_start = i;
        while (i < len && !bk_is_space(attrs[i]) && attrs[i] != '=') {
            i++;
        }
        size_t nlen = i - name_start;
        if (!nlen) {
            i++;
            continue;
        }
        while (i < len && bk_is_space(attrs[i])) {
            i++;
        }
        if (i >= len || attrs[i] != '=') {
            continue;
        }
        i++;
        while (i < len && bk_is_space(attrs[i])) {
            i++;
        }
        if (i >= len || (attrs[i] != '"' && attrs[i] != '\'')) {
            return -1;
        }
        char quote = attrs[i++];
        size_t val_start = i;
        while (i < len && attrs[i] != quote) {
            i++;
        }
        if (i >= len) {
            return -1;
        }
        size_t val_len = i - val_start;
        i++;
        if (nlen != wlen || !bk_ci_equal_n(attrs + name_start, wanted, wlen)) {
            continue;
        }
        size_t olen = 0;
        for (size_t k = 0; k < val_len;) {
            char c = attrs[val_start + k];
            if (c == '&') {
                uint32_t cp = 0;
                size_t used = 0;
                if (bk_entity_at(attrs + val_start + k, attrs + val_start + val_len,
                                 &cp, &used)) {
                    char tmp[4];
                    size_t n = bk_utf8_encode(cp, tmp);
                    if (olen + n >= out_sz) {
                        return -1;
                    }
                    memcpy(out + olen, tmp, n);
                    olen += n;
                    k += used;
                    continue;
                }
            }
            if (!c || olen + 1 >= out_sz) {
                return -1;
            }
            out[olen++] = c;
            k++;
        }
        out[olen] = 0;
        return 1;
    }
    return 0;
}

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    bool overflow;
} bk_text_t;

static void bk_tb_byte(bk_text_t *t, char c)
{
    if (t->len < t->cap) {
        t->buf[t->len++] = c;
    } else {
        t->overflow = true;
    }
}

static void bk_tb_utf8(bk_text_t *t, uint32_t cp)
{
    char tmp[4];
    size_t n = bk_utf8_encode(cp, tmp);
    for (size_t i = 0; i < n; i++) {
        bk_tb_byte(t, tmp[i]);
    }
}

static void bk_tb_space(bk_text_t *t)
{
    if (!t->len) {
        return;
    }
    char last = t->buf[t->len - 1];
    if (last == ' ' || last == '\n' || last == '\t') {
        return;
    }
    bk_tb_byte(t, ' ');
}

static void bk_tb_break(bk_text_t *t)
{
    while (t->len && (t->buf[t->len - 1] == ' ' || t->buf[t->len - 1] == '\t')) {
        t->len--;
    }
    if (t->len && t->buf[t->len - 1] != '\n') {
        bk_tb_byte(t, '\n');
    }
}

static void bk_append_plain(bk_text_t *t, const char *p, size_t n, bool decode)
{
    size_t i = 0;
    while (i < n) {
        unsigned char c = (unsigned char)p[i];
        if (bk_is_text_space(c)) {
            bk_tb_space(t);
            i++;
            continue;
        }
        if (decode && c == '&') {
            uint32_t cp = 0;
            size_t used = 0;
            if (bk_entity_at(p + i, p + n, &cp, &used)) {
                if (cp == ' ' || cp == '\t' || cp == '\r' || cp == '\n' || cp == '\f') {
                    bk_tb_space(t);
                } else {
                    bk_tb_utf8(t, cp);
                }
                i += used;
                continue;
            }
        }
        if (c < 0x80) {
            bk_tb_byte(t, (char)c);
            i++;
        } else {
            size_t need = 1;
            if (c >= 0xF0) {
                need = 4;
            } else if (c >= 0xE0) {
                need = 3;
            } else if (c >= 0xC0) {
                need = 2;
            }
            if (need > n - i) {
                need = n - i;
            }
            for (size_t k = 0; k < need; k++) {
                bk_tb_byte(t, p[i + k]);
            }
            i += need;
        }
    }
}

static bool bk_tag_in(const char *name, size_t len, const char *const *list)
{
    for (size_t i = 0; list[i]; i++) {
        if (bk_name_is(name, len, list[i])) {
            return true;
        }
    }
    return false;
}

static const char *const bk_skip_tags[] = {
    "head", "title", "script", "style", "svg", "noscript", NULL
};

static const char *const bk_block_tags[] = {
    "p", "div", "li", "ul", "ol", "blockquote", "pre", "address",
    "h1", "h2", "h3", "h4", "h5", "h6", "section", "article", "header",
    "footer", "aside", "main", "figure", "figcaption", "table", "tr",
    "td", "th", "dt", "dd", "hr", "br", NULL
};

static book_err_t bk_xhtml_to_text(const char *input, size_t len, char **out, size_t *out_len)
{
    if (!input || !out || !out_len) {
        return BOOK_ERR_ARG;
    }
    *out = NULL;
    *out_len = 0;
    if (!bk_utf8_valid(input, len, true)) {
        return BOOK_ERR_UTF8;
    }
    const char *p = input;
    const char *end = input + len;
    if (len >= 3 && (unsigned char)p[0] == 0xEF &&
        (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) {
        p += 3;
    }
    char *buf = bk_alloc(len + 1);
    if (!buf) {
        return BOOK_ERR_NO_MEM;
    }
    bk_text_t t = {buf, 0, len, false};
    int skip_depth = 0;
    bk_tok_t tok;
    int r;
    while ((r = bk_xml_next(&p, end, &tok)) != 0) {
        if (r < 0) {
            bk_free(buf);
            return BOOK_ERR_FORMAT;
        }
        if (tok.kind == BK_TOK_START || tok.kind == BK_TOK_END) {
            const char *local = NULL;
            size_t local_len = 0;
            bk_local_name(tok.name, tok.name_len, &local, &local_len);
            bool start = tok.kind == BK_TOK_START;
            if (bk_tag_in(local, local_len, bk_skip_tags)) {
                if (start) {
                    if (!tok.self_closing) {
                        skip_depth++;
                    }
                } else if (skip_depth > 0) {
                    skip_depth--;
                }
                continue;
            }
            if (skip_depth > 0) {
                continue;
            }
            bool block = bk_tag_in(local, local_len, bk_block_tags);
            if (block) {
                bk_tb_break(&t);
            }
        } else if (skip_depth == 0) {
            bk_append_plain(&t, tok.ptr, tok.len, tok.kind == BK_TOK_TEXT);
        }
    }
    if (t.overflow) {
        bk_free(buf);
        return BOOK_ERR_TOO_LARGE;
    }
    while (t.len && (t.buf[t.len - 1] == ' ' || t.buf[t.len - 1] == '\n' ||
                     t.buf[t.len - 1] == '\t')) {
        t.len--;
    }
    buf[t.len] = 0;
    *out = buf;
    *out_len = t.len;
    return BOOK_OK;
}

/* ---------------- ZIP / 无损解压 ---------------- */

static bool bk_read_at(FILE *fp, uint64_t off, void *buf, size_t n)
{
    if (!fp || off > (uint64_t)LONG_MAX) {
        return false;
    }
    if (fseek(fp, (long)off, SEEK_SET) != 0) {
        return false;
    }
    return !n || fread(buf, 1, n, fp) == n;
}

static book_err_t bk_file_size(FILE *fp, uint64_t *size)
{
    if (!fp || !size) {
        return BOOK_ERR_ARG;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        return BOOK_ERR_IO;
    }
    long n = ftell(fp);
    if (n < 0) {
        return BOOK_ERR_IO;
    }
    if (fseek(fp, 0, SEEK_SET) != 0) {
        return BOOK_ERR_IO;
    }
    *size = (uint64_t)n;
    return BOOK_OK;
}

#if defined(BOOK_HOST_TEST)
static uint32_t bk_crc32(const void *data, size_t len)
{
    return (uint32_t)crc32(0L, (const Bytef *)data, (uInt)len);
}
#else
static uint32_t bk_crc32(const void *data, size_t len)
{
    return (uint32_t)mz_crc32(MZ_CRC32_INIT, (const unsigned char *)data, len);
}
#endif

static bool bk_inflate_raw(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_len)
{
#if defined(BOOK_HOST_TEST)
    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
        return false;
    }
    zs.next_in = (Bytef *)src;
    zs.avail_in = (uInt)src_len;
    uint8_t dummy[1];
    zs.next_out = dst_len ? (Bytef *)dst : dummy;
    zs.avail_out = dst_len ? (uInt)dst_len : 1u;
    int rc;
    do {
        rc = inflate(&zs, Z_FINISH);
    } while (rc == Z_OK && zs.avail_out != 0);
    bool ok = rc == Z_STREAM_END && (size_t)zs.total_out == dst_len;
    inflateEnd(&zs);
    return ok;
#else
    tinfl_decompressor *d = bk_alloc(sizeof(*d));
    if (!d) {
        return false;
    }
    tinfl_init(d);
    const mz_uint8 *in = (const mz_uint8 *)src;
    size_t in_left = src_len;
    size_t made = 0;
    bool ok = false;
    for (;;) {
        size_t in_bytes = in_left;
        size_t out_bytes = dst_len - made;
        tinfl_status st = tinfl_decompress(d, in, &in_bytes, (mz_uint8 *)dst,
                                           (mz_uint8 *)dst + made, &out_bytes,
                                           TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
        in += in_bytes;
        in_left -= in_bytes;
        made += out_bytes;
        if (st == TINFL_STATUS_DONE) {
            ok = made == dst_len;
            break;
        }
        if (st == TINFL_STATUS_NEEDS_MORE_INPUT) {
            if (!in_left) {
                break;
            }
            continue;
        }
        if (st == TINFL_STATUS_HAS_MORE_OUTPUT) {
            if (made == dst_len) {
                break;
            }
            continue;
        }
        break;
    }
    bk_free(d);
    return ok;
#endif
}

static book_err_t bk_zip_load(book_t *book)
{
    if (!book || !book->fp || book->file_size < 22) {
        return BOOK_ERR_FORMAT;
    }
    size_t tail_len = book->file_size < BK_ZIP_EOCD_MAX
                          ? (size_t)book->file_size
                          : (size_t)BK_ZIP_EOCD_MAX;
    uint8_t *tail = bk_alloc(tail_len);
    if (!tail) {
        return BOOK_ERR_NO_MEM;
    }
    book_err_t err = BOOK_OK;
    if (!bk_read_at(book->fp, (uint64_t)book->file_size - tail_len, tail, tail_len)) {
        bk_free(tail);
        return BOOK_ERR_IO;
    }
    const uint8_t *eocd = NULL;
    for (int i = (int)tail_len - 22; i >= 0; --i) {
        const uint8_t *p = tail + i;
        if (bk_get32(p) == BK_EOCD_SIG) {
            uint16_t comment_len = bk_get16(p + 20);
            if ((size_t)i + 22u + comment_len == tail_len) {
                eocd = p;
                break;
            }
        }
    }
    if (!eocd) {
        bk_free(tail);
        return BOOK_ERR_FORMAT;
    }
    uint16_t disk_no = bk_get16(eocd + 4);
    uint16_t cd_disk = bk_get16(eocd + 6);
    uint16_t this_disk = bk_get16(eocd + 8);
    uint16_t total = bk_get16(eocd + 10);
    uint32_t cd_size = bk_get32(eocd + 12);
    uint32_t cd_off = bk_get32(eocd + 16);
    bk_free(tail);

    if (disk_no == 0xFFFFu || cd_disk == 0xFFFFu || this_disk == 0xFFFFu ||
        total == 0xFFFFu || cd_size == 0xFFFFFFFFu || cd_off == 0xFFFFFFFFu) {
        return BOOK_ERR_UNSUPPORTED;
    }
    if (disk_no != 0 || cd_disk != 0 || this_disk != total) {
        return BOOK_ERR_UNSUPPORTED;
    }
    if (!total) {
        return BOOK_ERR_FORMAT;
    }
    if (total > BK_ZIP_MAX_ENTRIES) {
        return BOOK_ERR_TOO_MANY;
    }
    if (!cd_size || cd_size > BK_ZIP_MAX_CENTRAL ||
        (uint64_t)cd_off + cd_size > book->file_size) {
        return BOOK_ERR_FORMAT;
    }
    uint8_t *cd = bk_alloc(cd_size);
    if (!cd) {
        return BOOK_ERR_NO_MEM;
    }
    if (!bk_read_at(book->fp, cd_off, cd, cd_size)) {
        bk_free(cd);
        return BOOK_ERR_IO;
    }
    bk_zip_entry_t *entries = bk_alloc((size_t)total * sizeof(*entries));
    if (!entries) {
        bk_free(cd);
        return BOOK_ERR_NO_MEM;
    }
    size_t pos = 0;
    int stored = 0;
    for (uint16_t i = 0; i < total; i++) {
        if (pos + 46u > cd_size) {
            err = BOOK_ERR_FORMAT;
            break;
        }
        const uint8_t *h = cd + pos;
        if (bk_get32(h) != BK_CENTRAL_SIG) {
            err = BOOK_ERR_FORMAT;
            break;
        }
        uint16_t flags = bk_get16(h + 8);
        uint16_t method = bk_get16(h + 10);
        uint32_t crc = bk_get32(h + 16);
        uint32_t comp = bk_get32(h + 20);
        uint32_t uncomp = bk_get32(h + 24);
        uint16_t nlen = bk_get16(h + 28);
        uint16_t elen = bk_get16(h + 30);
        uint16_t clen = bk_get16(h + 32);
        uint16_t disk_start = bk_get16(h + 34);
        uint32_t local_off = bk_get32(h + 42);
        if (flags & 0x0001u || flags & 0x0040u || method == 99u) {
            err = BOOK_ERR_ENCRYPTED;
            break;
        }
        if (method != 0u && method != 8u) {
            err = BOOK_ERR_UNSUPPORTED;
            break;
        }
        if (comp == 0xFFFFFFFFu || uncomp == 0xFFFFFFFFu ||
            local_off == 0xFFFFFFFFu || disk_start != 0) {
            err = BOOK_ERR_UNSUPPORTED;
            break;
        }
        if (!nlen || nlen >= BOOK_PATH_MAX) {
            err = BOOK_ERR_TOO_LARGE;
            break;
        }
        size_t variable = (size_t)nlen + elen + clen;
        if (pos + 46u + variable > cd_size) {
            err = BOOK_ERR_FORMAT;
            break;
        }
        const char *raw = (const char *)(h + 46);
        if (memchr(raw, 0, nlen)) {
            err = BOOK_ERR_FORMAT;
            break;
        }
        if ((uint64_t)local_off + 30u > book->file_size) {
            err = BOOK_ERR_FORMAT;
            break;
        }
        pos += 46u + variable;
        if (raw[nlen - 1] == '/') {
            continue;
        }
        char raw_name[BOOK_PATH_MAX];
        memcpy(raw_name, raw, nlen);
        raw_name[nlen] = 0;
        bk_zip_entry_t *e = &entries[stored];
        memset(e, 0, sizeof(*e));
        if (bk_resolve_path("", raw_name, false, e->name, sizeof(e->name)) != BOOK_OK) {
            err = BOOK_ERR_FORMAT;
            break;
        }
        e->local_off = local_off;
        e->comp_size = comp;
        e->uncomp_size = uncomp;
        e->crc = crc;
        e->method = method;
        stored++;
    }
    bk_free(cd);
    if (err != BOOK_OK) {
        bk_free(entries);
        return err;
    }
    book->entries = entries;
    book->entry_count = stored;
    return BOOK_OK;
}

static bk_zip_entry_t *bk_zip_find(book_t *book, const char *name)
{
    if (!book || !name) {
        return NULL;
    }
    for (int i = 0; i < book->entry_count; i++) {
        if (strcmp(book->entries[i].name, name) == 0) {
            return &book->entries[i];
        }
    }
    for (int i = 0; i < book->entry_count; i++) {
        if (bk_ci_equal(book->entries[i].name, name)) {
            return &book->entries[i];
        }
    }
    return NULL;
}

static book_err_t bk_zip_read(book_t *book, const bk_zip_entry_t *e, size_t cap,
                              uint8_t **out, size_t *out_len)
{
    if (!book || !book->fp || !e || !out || !out_len) {
        return BOOK_ERR_ARG;
    }
    *out = NULL;
    *out_len = 0;
    if ((uint64_t)e->uncomp_size > cap) {
        return BOOK_ERR_TOO_LARGE;
    }
    uint64_t comp_limit = (uint64_t)cap + cap / 8u + 65536u;
    if ((uint64_t)e->comp_size > comp_limit) {
        return BOOK_ERR_TOO_LARGE;
    }
    uint8_t local[30];
    if (!bk_read_at(book->fp, e->local_off, local, sizeof(local)) ||
        bk_get32(local) != BK_LOCAL_SIG) {
        return BOOK_ERR_FORMAT;
    }
    uint16_t nlen = bk_get16(local + 26);
    uint16_t elen = bk_get16(local + 28);
    uint64_t data_off = (uint64_t)e->local_off + 30u + nlen + elen;
    if (data_off + e->comp_size > book->file_size) {
        return BOOK_ERR_FORMAT;
    }
    size_t need = (size_t)e->uncomp_size;
    uint8_t *dst = bk_alloc(need + 1);
    if (!dst) {
        return BOOK_ERR_NO_MEM;
    }
    if (e->method == 0) {
        if (e->comp_size != e->uncomp_size) {
            bk_free(dst);
            return BOOK_ERR_FORMAT;
        }
        if (need && !bk_read_at(book->fp, data_off, dst, need)) {
            bk_free(dst);
            return BOOK_ERR_IO;
        }
    } else if (e->method == 8) {
        if (!e->comp_size) {
            bk_free(dst);
            return BOOK_ERR_FORMAT;
        }
        uint8_t *src = bk_alloc(e->comp_size);
        if (!src) {
            bk_free(dst);
            return BOOK_ERR_NO_MEM;
        }
        if (!bk_read_at(book->fp, data_off, src, e->comp_size)) {
            bk_free(src);
            bk_free(dst);
            return BOOK_ERR_IO;
        }
        bool ok = bk_inflate_raw(src, e->comp_size, dst, need);
        bk_free(src);
        if (!ok) {
            bk_free(dst);
            return BOOK_ERR_FORMAT;
        }
    } else {
        bk_free(dst);
        return BOOK_ERR_UNSUPPORTED;
    }
    if (bk_crc32(dst, need) != e->crc) {
        bk_free(dst);
        return BOOK_ERR_FORMAT;
    }
    dst[need] = 0;
    *out = dst;
    *out_len = need;
    return BOOK_OK;
}

/* ---------------- OPF / container ---------------- */

static book_err_t bk_zip_read_name(book_t *book, const char *name, size_t cap,
                                   char **out, size_t *out_len)
{
    bk_zip_entry_t *e = bk_zip_find(book, name);
    if (!e) {
        return BOOK_ERR_FORMAT;
    }
    uint8_t *data = NULL;
    size_t len = 0;
    book_err_t err = bk_zip_read(book, e, cap, &data, &len);
    if (err != BOOK_OK) {
        return err;
    }
    *out = (char *)data;
    *out_len = len;
    return BOOK_OK;
}

static const char *bk_skip_bom(const char *data, size_t *len)
{
    if (*len >= 3 && (unsigned char)data[0] == 0xEF &&
        (unsigned char)data[1] == 0xBB && (unsigned char)data[2] == 0xBF) {
        *len -= 3;
        return data + 3;
    }
    return data;
}

static bool bk_has_text_suffix(const char *href)
{
    return bk_ends_with_ci(href, ".xhtml") || bk_ends_with_ci(href, ".html") ||
           bk_ends_with_ci(href, ".htm");
}

static bool bk_media_is_xhtml(const char *mt)
{
    if (!mt) {
        return false;
    }
    while (bk_is_space(*mt)) {
        mt++;
    }
    size_t n = 0;
    while (mt[n] && mt[n] != ';' && !bk_is_space(mt[n])) {
        n++;
    }
    return (n == 21 && bk_ci_equal_n(mt, "application/xhtml+xml", 21)) ||
           (n == 9 && bk_ci_equal_n(mt, "text/html", 9));
}

static book_err_t bk_parse_container(book_t *book, char *opf_path, size_t opf_sz)
{
    char *data = NULL;
    size_t len = 0;
    book_err_t err = bk_zip_read_name(book, "META-INF/container.xml",
                                      BOOK_MAX_META_BYTES, &data, &len);
    if (err != BOOK_OK) {
        return err;
    }
    if (memchr(data, 0, len) || !bk_utf8_valid(data, len, true)) {
        bk_free(data);
        return BOOK_ERR_UTF8;
    }
    const char *p = bk_skip_bom(data, &len);
    const char *end = p + len;
    char first[BOOK_PATH_MAX] = {0};
    char preferred[BOOK_PATH_MAX] = {0};
    bk_tok_t tok;
    int r;
    while ((r = bk_xml_next(&p, end, &tok)) != 0) {
        if (r < 0) {
            bk_free(data);
            return BOOK_ERR_FORMAT;
        }
        if (tok.kind != BK_TOK_START) {
            continue;
        }
        const char *local = NULL;
        size_t local_len = 0;
        bk_local_name(tok.name, tok.name_len, &local, &local_len);
        if (!bk_name_is(local, local_len, "rootfile")) {
            continue;
        }
        char raw[BOOK_PATH_MAX];
        char media[96];
        int a = bk_xml_attr(tok.attrs, tok.attrs_len, "full-path", raw, sizeof(raw));
        if (a < 0) {
            bk_free(data);
            return BOOK_ERR_FORMAT;
        }
        if (a != 1 || !raw[0]) {
            continue;
        }
        int m = bk_xml_attr(tok.attrs, tok.attrs_len, "media-type", media, sizeof(media));
        if (m < 0) {
            bk_free(data);
            return BOOK_ERR_FORMAT;
        }
        char resolved[BOOK_PATH_MAX];
        err = bk_resolve_path("", raw, true, resolved, sizeof(resolved));
        if (err != BOOK_OK) {
            bk_free(data);
            return err;
        }
        bool wanted = m == 1 &&
                      bk_ci_equal(media, "application/oebps-package+xml");
        if (wanted && !preferred[0]) {
            snprintf(preferred, sizeof(preferred), "%s", resolved);
        } else if (!first[0]) {
            snprintf(first, sizeof(first), "%s", resolved);
        }
    }
    const char *choice = preferred[0] ? preferred : first;
    if (!choice[0] || !bk_zip_find(book, choice) || strlen(choice) >= opf_sz) {
        bk_free(data);
        return BOOK_ERR_FORMAT;
    }
    memcpy(opf_path, choice, strlen(choice) + 1);
    bk_free(data);
    return BOOK_OK;
}

static book_err_t bk_parse_opf(book_t *book, const char *opf_path)
{
    char *data = NULL;
    size_t len = 0;
    book_err_t err = bk_zip_read_name(book, opf_path, BOOK_MAX_META_BYTES, &data, &len);
    if (err != BOOK_OK) {
        return err;
    }
    if (memchr(data, 0, len) || !bk_utf8_valid(data, len, true)) {
        bk_free(data);
        return BOOK_ERR_UTF8;
    }
    const char *doc = bk_skip_bom(data, &len);
    const char *end = doc + len;
    char *ids = bk_alloc((size_t)BOOK_MAX_CHAPTERS * BK_ID_MAX);
    if (!ids) {
        bk_free(data);
        return BOOK_ERR_NO_MEM;
    }
    const char *p = doc;
    bk_tok_t tok;
    bool in_spine = false;
    int count = 0;
    int r;
    while ((r = bk_xml_next(&p, end, &tok)) != 0) {
        if (r < 0) {
            err = BOOK_ERR_FORMAT;
            break;
        }
        if (tok.kind != BK_TOK_START && tok.kind != BK_TOK_END) {
            continue;
        }
        const char *local = NULL;
        size_t local_len = 0;
        bk_local_name(tok.name, tok.name_len, &local, &local_len);
        if (bk_name_is(local, local_len, "spine")) {
            in_spine = tok.kind == BK_TOK_START && !tok.self_closing;
            continue;
        }
        if (!in_spine || tok.kind != BK_TOK_START ||
            !bk_name_is(local, local_len, "itemref")) {
            continue;
        }
        char idref[BK_ID_MAX];
        char linear[8];
        int a = bk_xml_attr(tok.attrs, tok.attrs_len, "idref", idref, sizeof(idref));
        if (a != 1 || !idref[0]) {
            err = BOOK_ERR_FORMAT;
            break;
        }
        int l = bk_xml_attr(tok.attrs, tok.attrs_len, "linear", linear, sizeof(linear));
        if (l < 0) {
            err = BOOK_ERR_FORMAT;
            break;
        }
        if (l == 1 && bk_ci_equal(linear, "no")) {
            continue;
        }
        if (count >= BOOK_MAX_CHAPTERS) {
            err = BOOK_ERR_TOO_MANY;
            break;
        }
        memcpy(ids + (size_t)count * BK_ID_MAX, idref, strlen(idref) + 1);
        count++;
    }
    if (err == BOOK_OK && count == 0) {
        err = BOOK_ERR_NO_CHAPTERS;
    }
    char (*chapters)[BOOK_PATH_MAX] = NULL;
    if (err == BOOK_OK) {
        chapters = bk_alloc((size_t)count * BOOK_PATH_MAX);
        if (!chapters) {
            err = BOOK_ERR_NO_MEM;
        } else {
            memset(chapters, 0, (size_t)count * BOOK_PATH_MAX);
        }
    }
    if (err == BOOK_OK) {
        char base[BOOK_PATH_MAX];
        bk_dirname(opf_path, base, sizeof(base));
        p = doc;
        bool in_manifest = false;
        int filled = 0;
        while ((r = bk_xml_next(&p, end, &tok)) != 0) {
            if (r < 0) {
                err = BOOK_ERR_FORMAT;
                break;
            }
            if (tok.kind != BK_TOK_START && tok.kind != BK_TOK_END) {
                continue;
            }
            const char *local = NULL;
            size_t local_len = 0;
            bk_local_name(tok.name, tok.name_len, &local, &local_len);
            if (bk_name_is(local, local_len, "manifest")) {
                in_manifest = tok.kind == BK_TOK_START && !tok.self_closing;
                continue;
            }
            if (!in_manifest || tok.kind != BK_TOK_START ||
                !bk_name_is(local, local_len, "item")) {
                continue;
            }
            char id[BK_ID_MAX];
            int a = bk_xml_attr(tok.attrs, tok.attrs_len, "id", id, sizeof(id));
            if (a < 0) {
                err = BOOK_ERR_FORMAT;
                break;
            }
            if (a != 1 || !id[0]) {
                continue;
            }
            bool needed = false;
            for (int i = 0; i < count; i++) {
                if (strcmp(id, ids + (size_t)i * BK_ID_MAX) == 0) {
                    needed = true;
                    break;
                }
            }
            if (!needed) {
                continue;
            }
            char href[BOOK_PATH_MAX];
            char media[96];
            int h = bk_xml_attr(tok.attrs, tok.attrs_len, "href", href, sizeof(href));
            int m = bk_xml_attr(tok.attrs, tok.attrs_len, "media-type", media, sizeof(media));
            if (h != 1 || !href[0] || m < 0) {
                err = BOOK_ERR_FORMAT;
                break;
            }
            if ((m == 1 && media[0] && !bk_media_is_xhtml(media)) ||
                (m == 0 && !bk_has_text_suffix(href))) {
                err = BOOK_ERR_UNSUPPORTED;
                break;
            }
            char path[BOOK_PATH_MAX];
            err = bk_resolve_path(base, href, true, path, sizeof(path));
            if (err != BOOK_OK) {
                break;
            }
            if (!bk_zip_find(book, path)) {
                err = BOOK_ERR_FORMAT;
                break;
            }
            for (int i = 0; i < count; i++) {
                if (strcmp(id, ids + (size_t)i * BK_ID_MAX) != 0) {
                    continue;
                }
                char *slot = chapters[i];
                if (!slot[0]) {
                    memcpy(slot, path, strlen(path) + 1);
                    filled++;
                }
            }
        }
        if (err == BOOK_OK && filled != count) {
            err = BOOK_ERR_FORMAT;
        }
    }
    bk_free(ids);
    bk_free(data);
    if (err != BOOK_OK) {
        bk_free(chapters);
        return err;
    }
    book->chapters = chapters;
    book->chapter_count = count;
    return BOOK_OK;
}

/* ---------------- 打开与读取 ---------------- */

const char *book_strerror(book_err_t err)
{
    switch (err) {
    case BOOK_OK: return "成功";
    case BOOK_ERR_ARG: return "参数错误";
    case BOOK_ERR_IO: return "读取文件失败";
    case BOOK_ERR_NOT_FOUND: return "找不到这本书";
    case BOOK_ERR_FORMAT: return "图书文件损坏或格式不支持";
    case BOOK_ERR_UNSUPPORTED: return "不支持的压缩方式或章节格式";
    case BOOK_ERR_ENCRYPTED: return "该书含 DRM 或加密内容，暂不支持";
    case BOOK_ERR_TOO_LARGE: return "图书内容过大，暂不支持";
    case BOOK_ERR_TOO_MANY: return "图书条目或章节过多";
    case BOOK_ERR_NO_MEM: return "内存不足";
    case BOOK_ERR_UTF8: return "文本不是有效的 UTF-8";
    case BOOK_ERR_NO_CHAPTERS: return "没有可读章节";
    default: return "未知错误";
    }
}

static book_err_t bk_open_txt(const char *path, book_t **out)
{
    struct stat st;
    if (stat(path, &st) != 0) {
        return errno == ENOENT ? BOOK_ERR_NOT_FOUND : BOOK_ERR_IO;
    }
    if (S_ISDIR(st.st_mode)) {
        return BOOK_ERR_FORMAT;
    }
    if (st.st_size < 0 || (uint64_t)st.st_size > BOOK_MAX_TXT_BYTES) {
        return BOOK_ERR_TOO_LARGE;
    }
    if (!bk_txt_file_utf8(path)) {
        return BOOK_ERR_UTF8;
    }
    book_t *book = bk_alloc(sizeof(*book));
    if (!book) {
        return BOOK_ERR_NO_MEM;
    }
    memset(book, 0, sizeof(*book));
    book->is_txt = true;
    book->chapter_count = 1;
    snprintf(book->path, sizeof(book->path), "%s", path);
    *out = book;
    return BOOK_OK;
}

static book_err_t bk_open_epub(const char *path, book_t **out)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return errno == ENOENT ? BOOK_ERR_NOT_FOUND : BOOK_ERR_IO;
    }
    uint64_t fsize = 0;
    book_err_t err = bk_file_size(fp, &fsize);
    if (err != BOOK_OK) {
        fclose(fp);
        return err;
    }
    if (fsize > BOOK_MAX_ARCHIVE_BYTES) {
        fclose(fp);
        return BOOK_ERR_TOO_LARGE;
    }
    book_t *book = bk_alloc(sizeof(*book));
    if (!book) {
        fclose(fp);
        return BOOK_ERR_NO_MEM;
    }
    memset(book, 0, sizeof(*book));
    book->fp = fp;
    book->file_size = (uint32_t)fsize;
    snprintf(book->path, sizeof(book->path), "%s", path);
    err = bk_zip_load(book);
    if (err == BOOK_OK &&
        (bk_zip_find(book, "META-INF/encryption.xml") ||
         bk_zip_find(book, "META-INF/rights.xml"))) {
        err = BOOK_ERR_ENCRYPTED;
    }
    char opf[BOOK_PATH_MAX];
    if (err == BOOK_OK) {
        err = bk_parse_container(book, opf, sizeof(opf));
    }
    if (err == BOOK_OK) {
        err = bk_parse_opf(book, opf);
    }
    if (err != BOOK_OK) {
        book_close(book);
        return err;
    }
    *out = book;
    return BOOK_OK;
}

book_err_t book_open(const char *path, book_t **out)
{
    if (!out) {
        return BOOK_ERR_ARG;
    }
    *out = NULL;
    if (!path || !path[0]) {
        return BOOK_ERR_ARG;
    }
    size_t n = strlen(path);
    if (n >= BOOK_PATH_MAX) {
        return BOOK_ERR_TOO_LARGE;
    }
    if (bk_ends_with_ci(path, ".txt")) {
        return bk_open_txt(path, out);
    }
    if (bk_ends_with_ci(path, ".epub")) {
        return bk_open_epub(path, out);
    }
    return BOOK_ERR_UNSUPPORTED;
}

void book_close(book_t *book)
{
    if (!book) {
        return;
    }
    if (book->fp) {
        fclose(book->fp);
    }
    bk_free(book->entries);
    bk_free(book->chapters);
    bk_free(book);
}

int book_chapter_count(const book_t *book)
{
    return book ? book->chapter_count : 0;
}

void book_text_free(char *text)
{
    bk_free(text);
}

static book_err_t bk_read_txt(const book_t *book, char **out, size_t *out_len)
{
    FILE *fp = fopen(book->path, "rb");
    if (!fp) {
        return errno == ENOENT ? BOOK_ERR_NOT_FOUND : BOOK_ERR_IO;
    }
    uint64_t fsize = 0;
    book_err_t err = bk_file_size(fp, &fsize);
    if (err != BOOK_OK) {
        fclose(fp);
        return err;
    }
    if (fsize > BOOK_MAX_TXT_BYTES) {
        fclose(fp);
        return BOOK_ERR_TOO_LARGE;
    }
    size_t len = (size_t)fsize;
    char *buf = bk_alloc(len + 1);
    if (!buf) {
        fclose(fp);
        return BOOK_ERR_NO_MEM;
    }
    if (len && !bk_read_at(fp, 0, buf, len)) {
        fclose(fp);
        bk_free(buf);
        return BOOK_ERR_IO;
    }
    fclose(fp);
    if (memchr(buf, 0, len) || !bk_utf8_valid(buf, len, true)) {
        bk_free(buf);
        return BOOK_ERR_UTF8;
    }
    if (len >= 3 && (unsigned char)buf[0] == 0xEF &&
        (unsigned char)buf[1] == 0xBB && (unsigned char)buf[2] == 0xBF) {
        memmove(buf, buf + 3, len - 3);
        len -= 3;
    }
    size_t w = 0;
    for (size_t i = 0; i < len; i++) {
        if (buf[i] == '\r') {
            if (i + 1 < len && buf[i + 1] == '\n') {
                i++;
            }
            buf[w++] = '\n';
        } else {
            buf[w++] = buf[i];
        }
    }
    buf[w] = 0;
    *out = buf;
    *out_len = w;
    return BOOK_OK;
}

book_err_t book_read_chapter(book_t *book, int index, char **text, size_t *len)
{
    if (!book || !text || !len || index < 0 || index >= book->chapter_count) {
        return BOOK_ERR_ARG;
    }
    *text = NULL;
    *len = 0;
    if (book->is_txt) {
        return bk_read_txt(book, text, len);
    }
    const char *name = book->chapters[index];
    bk_zip_entry_t *e = bk_zip_find(book, name);
    if (!e) {
        return BOOK_ERR_FORMAT;
    }
    uint8_t *raw = NULL;
    size_t raw_len = 0;
    book_err_t err = bk_zip_read(book, e, BOOK_MAX_CHAPTER_BYTES, &raw, &raw_len);
    if (err != BOOK_OK) {
        return err;
    }
    if (memchr(raw, 0, raw_len) || !bk_utf8_valid((const char *)raw, raw_len, true)) {
        bk_free(raw);
        return BOOK_ERR_UTF8;
    }
    char *plain = NULL;
    size_t plain_len = 0;
    err = bk_xhtml_to_text((const char *)raw, raw_len, &plain, &plain_len);
    bk_free(raw);
    if (err != BOOK_OK) {
        return err;
    }
    *text = plain;
    *len = plain_len;
    return BOOK_OK;
}

/* ---------------- 书架扫描 ---------------- */

static int bk_shelf_cmp(const void *a, const void *b)
{
    const char *pa = (const char *)a;
    const char *pb = (const char *)b;
    int c = bk_ci_cmp(pa, pb);
    return c ? c : strcmp(pa, pb);
}

static void bk_scan_dir(const char *dir, int depth, bool root_level, book_shelf_t *out)
{
    DIR *d = opendir(dir);
    if (!d) {
        out->incomplete = true;
        return;
    }
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.') {
            continue;
        }
        char full[BOOK_PATH_MAX];
        int n = snprintf(full, sizeof(full), "%s/%s", dir, ent->d_name);
        if (n < 0 || (size_t)n >= sizeof(full)) {
            out->incomplete = true;
            continue;
        }
        struct stat st;
        if (stat(full, &st) != 0) {
            out->incomplete = true;
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            if (root_level) {
                if (bk_ci_equal(ent->d_name, "Books") && depth < BK_SCAN_MAX_DEPTH) {
                    bk_scan_dir(full, depth + 1, false, out);
                }
            } else if (depth < BK_SCAN_MAX_DEPTH) {
                bk_scan_dir(full, depth + 1, false, out);
            }
            continue;
        }
        bool epub = bk_ends_with_ci(ent->d_name, ".epub");
        bool txt = !epub && bk_ends_with_ci(ent->d_name, ".txt");
        if (!epub && !txt) {
            continue;
        }
        if (out->count >= BOOK_SHELF_MAX) {
            out->incomplete = true;
            break;
        }
        if (txt) {
            if (st.st_size < 0 || (uint64_t)st.st_size > BOOK_MAX_TXT_BYTES) {
                out->incomplete = true;
                continue;
            }
            if (!bk_txt_file_utf8(full)) {
                continue;
            }
        }
        if ((size_t)n >= BOOK_PATH_MAX) {
            out->incomplete = true;
            continue;
        }
        memcpy(out->paths[out->count], full, (size_t)n + 1);
        out->count++;
    }
    closedir(d);
}

book_err_t book_scan_shelf(const char *root, book_shelf_t *out)
{
    if (!root || !root[0] || !out) {
        return BOOK_ERR_ARG;
    }
    memset(out, 0, sizeof(*out));
    DIR *d = opendir(root);
    if (!d) {
        return BOOK_ERR_IO;
    }
    closedir(d);
    bk_scan_dir(root, 0, true, out);
    if (out->count > 1) {
        qsort(out->paths, (size_t)out->count, sizeof(out->paths[0]), bk_shelf_cmp);
    }
    return BOOK_OK;
}

/* ---------------- 阅读进度 ---------------- */

static bool bk_progress_path_ok(const char *path)
{
    if (!path || !path[0]) {
        return false;
    }
    size_t n = 0;
    while (path[n]) {
        if (n >= BOOK_PATH_MAX - 1) {
            return false;
        }
        if (path[n] == '\t' || path[n] == '\n' || path[n] == '\r') {
            return false;
        }
        n++;
    }
    return true;
}

void book_progress_clear(book_progress_set_t *set)
{
    if (set) {
        memset(set, 0, sizeof(*set));
    }
}

const book_progress_entry_t *book_progress_find(const book_progress_set_t *set, const char *path)
{
    if (!set || !path) {
        return NULL;
    }
    for (int i = 0; i < set->count; i++) {
        if (strcmp(set->entries[i].path, path) == 0) {
            return &set->entries[i];
        }
    }
    return NULL;
}

void book_progress_update(book_progress_set_t *set, const char *path, unsigned chapter, unsigned page)
{
    if (!set || !bk_progress_path_ok(path)) {
        return;
    }
    int idx = -1;
    for (int i = 0; i < set->count; i++) {
        if (strcmp(set->entries[i].path, path) == 0) {
            idx = i;
            break;
        }
    }
    book_progress_entry_t e;
    memset(&e, 0, sizeof(e));
    snprintf(e.path, sizeof(e.path), "%s", path);
    e.chapter = (uint16_t)(chapter < BOOK_MAX_CHAPTERS ? chapter : 0);
    e.page = (uint16_t)(page > 0xFFFFu ? 0xFFFFu : page);
    if (idx < 0) {
        if (set->count < BOOK_PROGRESS_MAX) {
            memmove(&set->entries[1], &set->entries[0],
                    (size_t)set->count * sizeof(set->entries[0]));
            set->count++;
        } else {
            memmove(&set->entries[1], &set->entries[0],
                    (size_t)(BOOK_PROGRESS_MAX - 1) * sizeof(set->entries[0]));
        }
    } else if (idx > 0) {
        memmove(&set->entries[1], &set->entries[0],
                (size_t)idx * sizeof(set->entries[0]));
    }
    set->entries[0] = e;
}

static bool bk_parse_uint_field(const char *s, size_t n, unsigned *out)
{
    if (!n || n > 6) {
        return false;
    }
    unsigned v = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
        v = v * 10u + (unsigned)(s[i] - '0');
    }
    *out = v;
    return true;
}

book_err_t book_progress_load(const char *file, book_progress_set_t *set)
{
    if (!file || !set) {
        return BOOK_ERR_ARG;
    }
    book_progress_clear(set);
    FILE *fp = fopen(file, "rb");
    if (!fp) {
        return errno == ENOENT ? BOOK_ERR_NOT_FOUND : BOOK_ERR_IO;
    }
    uint64_t size = 0;
    book_err_t err = bk_file_size(fp, &size);
    if (err != BOOK_OK) {
        fclose(fp);
        return err;
    }
    if (size > BK_PROGRESS_FILE_MAX) {
        fclose(fp);
        return BOOK_ERR_TOO_LARGE;
    }
    char line[BOOK_PATH_MAX + 48];
    if (!fgets(line, sizeof(line), fp)) {
        fclose(fp);
        return BOOK_ERR_FORMAT;
    }
    size_t l = strlen(line);
    while (l && (line[l - 1] == '\n' || line[l - 1] == '\r')) {
        line[--l] = 0;
    }
    if (strcmp(line, "#BOOK_PROGRESS 1") != 0) {
        fclose(fp);
        return BOOK_ERR_FORMAT;
    }
    while (fgets(line, sizeof(line), fp)) {
        l = strlen(line);
        while (l && (line[l - 1] == '\n' || line[l - 1] == '\r')) {
            line[--l] = 0;
        }
        if (!l) {
            continue;
        }
        char *tab1 = strchr(line, '\t');
        char *tab2 = tab1 ? strchr(tab1 + 1, '\t') : NULL;
        if (!tab1 || !tab2 || strchr(tab2 + 1, '\t')) {
            continue;
        }
        size_t path_len = (size_t)(tab1 - line);
        if (!path_len || path_len >= BOOK_PATH_MAX) {
            continue;
        }
        unsigned chapter = 0, page = 0;
        if (!bk_parse_uint_field(tab1 + 1, (size_t)(tab2 - tab1 - 1), &chapter) ||
            !bk_parse_uint_field(tab2 + 1, strlen(tab2 + 1), &page) ||
            chapter >= BOOK_MAX_CHAPTERS) {
            continue;
        }
        if (set->count >= BOOK_PROGRESS_MAX) {
            continue;
        }
        book_progress_entry_t *e = &set->entries[set->count];
        memset(e, 0, sizeof(*e));
        memcpy(e->path, line, path_len);
        e->path[path_len] = 0;
        e->chapter = (uint16_t)chapter;
        e->page = (uint16_t)(page > 0xFFFFu ? 0xFFFFu : page);
        set->count++;
    }
    fclose(fp);
    return BOOK_OK;
}

book_err_t book_progress_save(const char *file, const book_progress_set_t *set)
{
    if (!file || !set) {
        return BOOK_ERR_ARG;
    }
    char tmp[BOOK_PATH_MAX + 8];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp", file);
    if (n < 0 || (size_t)n >= sizeof(tmp)) {
        return BOOK_ERR_TOO_LARGE;
    }
    FILE *fp = fopen(tmp, "wb");
    if (!fp) {
        return BOOK_ERR_IO;
    }
    bool ok = fprintf(fp, "#BOOK_PROGRESS 1\n") >= 0;
    for (int i = 0; ok && i < set->count; i++) {
        const book_progress_entry_t *e = &set->entries[i];
        if (!bk_progress_path_ok(e->path)) {
            ok = false;
            break;
        }
        if (fprintf(fp, "%s\t%u\t%u\n", e->path, (unsigned)e->chapter,
                    (unsigned)e->page) < 0) {
            ok = false;
        }
    }
    if (fclose(fp) != 0) {
        ok = false;
    }
    if (!ok) {
        remove(tmp);
        return BOOK_ERR_IO;
    }
    remove(file);
    if (rename(tmp, file) != 0) {
        remove(tmp);
        return BOOK_ERR_IO;
    }
    return BOOK_OK;
}
