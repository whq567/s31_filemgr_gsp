/*
 * 图书解析核心：EPUB2/3 (ZIP stored/deflate)、XHTML 正文、UTF-8 TXT、
 * 书架扫描、阅读进度和大章节按需读取。
 *
 * 大目录/大章节处理：
 *   - ZIP 目录逐条流式读入紧凑元数据，条目名共享分块字符串池，不固定每项 320 字节；
 *   - OPF 使用 manifest id -> ZIP 索引哈希表，spine 只保存紧凑 ZIP 索引；
 *   - 章节正文按需解压，章标题优先来自 nav/NCX，其次按需提取当前章标题；
 *   - 所有大缓冲均从 PSRAM 分配，解析过程不落盘。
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

#define BK_ZIP_MAX_ENTRIES      32768u
#define BK_ZIP_MAX_CENTRAL      (32u * 1024u * 1024u)
#define BK_ZIP_EOCD_MAX         (22u + 65535u)
#define BK_MANIFEST_MAX         32768u
#define BK_ID_MAX               256u
#define BK_PATH_MAX             4096u
#define BK_LABEL_MAX            512u
#define BK_LABEL_PREFIX_MAX     (32u * 1024u)
#define BK_LABEL_COMP_PREFIX    (64u * 1024u)
#define BK_POOL_CHUNK           (64u * 1024u)
#define BK_POOL_MAX_CHUNKS      128u
#define BK_SCAN_MAX_DEPTH       4
#define BK_PROGRESS_FILE_MAX    (64u * 1024u)
#define BK_BAD_U32              0xFFFFFFFFu

#define BK_EOCD_SIG             0x06054b50u
#define BK_CENTRAL_SIG          0x02014b50u
#define BK_LOCAL_SIG            0x04034b50u

typedef struct {
    uint32_t local_off;
    uint32_t comp_size;
    uint32_t uncomp_size;
    uint32_t crc;
    uint32_t name_off;
    uint16_t name_len;
    uint8_t method;
    uint8_t reserved;
} bk_zip_entry_t;

typedef struct {
    uint32_t zip_index;
    uint32_t label_off;
    uint16_t label_len;
    uint16_t reserved;
} bk_chapter_t;

typedef struct {
    char **chunks;
    uint32_t nchunks;
    uint32_t used;
} bk_pool_t;

typedef struct {
    uint32_t id_off;
    int32_t zip_index;
    uint16_t id_len;
    uint8_t text_ok;
    uint8_t is_nav;
    uint8_t is_ncx;
    uint8_t pad;
} bk_manifest_rec_t;

typedef struct {
    bk_manifest_rec_t *recs;
    uint32_t count;
    uint32_t cap;
    int32_t *table;
    uint32_t table_size;
    bk_pool_t ids;
} bk_manifest_map_t;

typedef struct {
    bool valid;
    bool is_nav;
    uint32_t zip_index;
} bk_toc_info_t;

struct book {
    uint32_t cover_plus_one;
    FILE *fp;
    bool is_txt;
    uint32_t file_size;
    char path[BOOK_PATH_MAX];
    bk_zip_entry_t *entries;
    uint32_t entry_count;
    uint32_t *zip_hash;
    uint32_t zip_hash_size;
    bk_chapter_t *chapters;
    uint32_t chapter_count;
    bk_pool_t pool;
};

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    bool overflow;
} bk_text_t;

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

/* ---------------- 紧凑字符串池 ---------------- */

static void bk_pool_init(bk_pool_t *pool)
{
    memset(pool, 0, sizeof(*pool));
}

static void bk_pool_free(bk_pool_t *pool)
{
    if (!pool) {
        return;
    }
    if (pool->chunks) {
        for (uint32_t i = 0; i < pool->nchunks; i++) {
            bk_free(pool->chunks[i]);
        }
        bk_free(pool->chunks);
    }
    memset(pool, 0, sizeof(*pool));
}

static bool bk_pool_add(bk_pool_t *pool, const char *s, size_t len, uint32_t *off_out)
{
    if (!pool || !s || !len || len > 0x7FFFu) {
        return false;
    }
    if (!pool->chunks) {
        pool->chunks = bk_alloc((size_t)BK_POOL_MAX_CHUNKS * sizeof(char *));
        if (!pool->chunks) {
            return false;
        }
        memset(pool->chunks, 0, (size_t)BK_POOL_MAX_CHUNKS * sizeof(char *));
    }
    if (pool->nchunks == 0 || pool->used + len + 1 > BK_POOL_CHUNK) {
        if (pool->nchunks >= BK_POOL_MAX_CHUNKS) {
            return false;
        }
        char *chunk = bk_alloc(BK_POOL_CHUNK);
        if (!chunk) {
            return false;
        }
        pool->chunks[pool->nchunks++] = chunk;
        pool->used = 0;
    }
    uint32_t ci = pool->nchunks - 1;
    char *dst = pool->chunks[ci] + pool->used;
    memcpy(dst, s, len);
    dst[len] = 0;
    if (off_out) {
        *off_out = ci * BK_POOL_CHUNK + pool->used;
    }
    pool->used += (uint32_t)len + 1;
    return true;
}

static const char *bk_pool_ptr(const bk_pool_t *pool, uint32_t off)
{
    if (!pool || !pool->chunks) {
        return NULL;
    }
    uint32_t ci = off / BK_POOL_CHUNK;
    uint32_t co = off % BK_POOL_CHUNK;
    if (ci >= pool->nchunks) {
        return NULL;
    }
    return pool->chunks[ci] + co;
}

static uint32_t bk_next_pow2(uint32_t n)
{
    uint32_t p = 1;
    while (p < n && p < 0x80000000u) {
        p <<= 1;
    }
    return p;
}

static uint32_t bk_hash_bytes(const char *s, size_t len, bool lower)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (lower) {
            c = (unsigned char)bk_ascii_lower(c);
        }
        h ^= c;
        h *= 16777619u;
    }
    return h;
}

static const char *bk_zip_name(const book_t *book, uint32_t zi, size_t *len)
{
    if (!book || zi >= book->entry_count) {
        return NULL;
    }
    const bk_zip_entry_t *e = &book->entries[zi];
    const char *name = bk_pool_ptr(&book->pool, e->name_off);
    if (len) {
        *len = e->name_len;
    }
    return name;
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
 * 处理（去掉 #/? 并解析 %XX）。结果不含前导 '/'，不允许越出归档根。
 */
static book_err_t bk_resolve_path(const char *base, const char *rel, bool uri,
                                  char *out, size_t out_sz, char *scratch, size_t scratch_sz)
{
    if (!rel || !out || !out_sz) {
        return BOOK_ERR_ARG;
    }
    out[0] = 0;
    const char *src = rel;
    if (uri) {
        size_t raw_len = strcspn(rel, "#?");
        if (!scratch || raw_len >= scratch_sz) {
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
            scratch[di++] = (char)c;
        }
        scratch[di] = 0;
        src = scratch;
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

static bool bk_has_text_suffix(const char *href)
{
    return bk_ends_with_ci(href, ".xhtml") || bk_ends_with_ci(href, ".html") ||
           bk_ends_with_ci(href, ".htm");
}

static bool bk_media_type_is(const char *mt, const char *want)
{
    if (!mt || !want) {
        return false;
    }
    while (bk_is_space(*mt)) {
        mt++;
    }
    const char *e = mt;
    while (*e && *e != ';' && !bk_is_space(*e)) {
        e++;
    }
    size_t n = (size_t)(e - mt);
    return strlen(want) == n && bk_ci_equal_n(mt, want, n);
}

static bool bk_media_is_xhtml(const char *mt)
{
    return bk_media_type_is(mt, "application/xhtml+xml") ||
           bk_media_type_is(mt, "text/html");
}

static bool bk_media_is_ncx(const char *mt)
{
    return bk_media_type_is(mt, "application/x-dtbncx+xml");
}

static bool bk_media_is_opf(const char *mt)
{
    return bk_media_type_is(mt, "application/oebps-package+xml");
}

static bool bk_props_has_token(const char *props, const char *token)
{
    if (!props || !token) {
        return false;
    }
    const char *p = props;
    size_t tl = strlen(token);
    while (*p) {
        while (*p && bk_is_space(*p)) {
            p++;
        }
        const char *e = p;
        while (*e && !bk_is_space(*e)) {
            e++;
        }
        size_t n = (size_t)(e - p);
        if (n == tl && bk_ci_equal_n(p, token, tl)) {
            return true;
        }
        p = e;
    }
    return false;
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

static int bk_xml_attr2(const char *attrs, size_t len, const char *wanted1,
                        const char *wanted2, char *out, size_t out_sz)
{
    int r = bk_xml_attr(attrs, len, wanted1, out, out_sz);
    if (r == 0 && wanted2) {
        r = bk_xml_attr(attrs, len, wanted2, out, out_sz);
    }
    return r;
}

static void bk_text_init(bk_text_t *t, char *buf, size_t cap)
{
    t->buf = buf;
    t->len = 0;
    t->cap = cap;
    t->overflow = false;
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
    if (t->len >= t->cap) {
        t->overflow = true;
        return;
    }
    t->buf[t->len++] = ' ';
}

static void bk_tb_break(bk_text_t *t)
{
    while (t->len && (t->buf[t->len - 1] == ' ' || t->buf[t->len - 1] == '\t')) {
        t->len--;
    }
    if (t->len && t->buf[t->len - 1] != '\n') {
        if (t->len >= t->cap) {
            t->overflow = true;
            return;
        }
        t->buf[t->len++] = '\n';
    }
}

static void bk_append_plain(bk_text_t *t, const char *p, size_t n, bool decode)
{
    size_t i = 0;
    while (i < n && !t->overflow) {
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
                    char tmp[4];
                    size_t need = bk_utf8_encode(cp, tmp);
                    if (t->len + need > t->cap) {
                        t->overflow = true;
                        break;
                    }
                    memcpy(t->buf + t->len, tmp, need);
                    t->len += need;
                }
                i += used;
                continue;
            }
        }
        if (c < 0x80) {
            if (t->len >= t->cap) {
                t->overflow = true;
                break;
            }
            t->buf[t->len++] = (char)c;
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
            if (t->len + need > t->cap) {
                t->overflow = true;
                break;
            }
            memcpy(t->buf + t->len, p + i, need);
            t->len += need;
            i += need;
        }
    }
}

static bool bk_text_finish(bk_text_t *t)
{
    while (t->len && (t->buf[t->len - 1] == ' ' || t->buf[t->len - 1] == '\n' ||
                      t->buf[t->len - 1] == '\t')) {
        t->len--;
    }
    t->buf[t->len] = 0;
    return t->len > 0 && bk_utf8_valid(t->buf, t->len, true);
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

static bool bk_zip_lookup(const book_t *, const char *, uint32_t *);
typedef struct {
    char base[BK_PATH_MAX], href[BK_PATH_MAX], path[BK_PATH_MAX], scratch[BK_PATH_MAX];
} image_path_t;

static book_err_t bk_xhtml_to_text(book_t *book, const char *chapter, const char *input,
                                   size_t len, char **out, size_t *out_len)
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
    bk_text_t t;
    bk_text_init(&t, buf, len);
    image_path_t *img=NULL;
    int svg=0;
    int skip_depth = 0;
    bk_tok_t tok;
    int r;
    while ((r = bk_xml_next(&p, end, &tok)) != 0) {
        if (r < 0) {
            bk_free(img);
            bk_free(buf);
            return BOOK_ERR_FORMAT;
        }
        if (tok.kind == BK_TOK_START || tok.kind == BK_TOK_END) {
            const char *local = NULL;
            size_t local_len = 0;
            bk_local_name(tok.name, tok.name_len, &local, &local_len);
            bool start = tok.kind == BK_TOK_START;
            if (!skip_depth && bk_name_is(local,local_len,"svg")) {
                if(start && !tok.self_closing) ++svg;
                else if(!start && svg) --svg;
                continue;
            }
            if (!skip_depth && start && (bk_name_is(local,local_len,"img") ||
                                         bk_name_is(local,local_len,"image"))) {
                if(!img) {
                    img=bk_alloc(sizeof(*img));
                    if(!img) {bk_free(buf);return BOOK_ERR_NO_MEM;}
                    bk_dirname(chapter,img->base,sizeof(img->base));
                }
                uint32_t zi;
                if ((bk_xml_attr2(tok.attrs,tok.attrs_len,"src","href",img->href,BK_PATH_MAX)==1 ||
                     bk_xml_attr(tok.attrs,tok.attrs_len,"xlink:href",img->href,BK_PATH_MAX)==1) &&
                    bk_resolve_path(img->base,img->href,true,img->path,BK_PATH_MAX,img->scratch,BK_PATH_MAX)==BOOK_OK &&
                    bk_zip_lookup(book,img->path,&zi) && zi<32768) {
                    bk_tb_break(&t);
                    if(t.len+4<=t.cap) {
                        bk_utf8_encode(0xf0000u+zi,t.buf+t.len);
                        t.len+=4;
                        bk_tb_break(&t);
                    } else t.overflow=true;
                } else if(bk_xml_attr(tok.attrs,tok.attrs_len,"alt",img->href,BK_PATH_MAX)==1) {
                    bk_append_plain(&t,img->href,strlen(img->href),false);
                }
                continue;
            }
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
            if (bk_tag_in(local, local_len, bk_block_tags)) {
                bk_tb_break(&t);
            }
        } else if (skip_depth == 0 && !svg) {
            bk_append_plain(&t, tok.ptr, tok.len, tok.kind == BK_TOK_TEXT);
        }
    }
    bk_free(img);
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

/* ---------------- CRC / 压缩 ---------------- */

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

/* 仅解出正文前缀，用于按需标题提取，不校验整章 CRC。 */
static bool bk_inflate_raw_prefix(const uint8_t *src, size_t src_len, uint8_t *dst,
                                  size_t dst_cap, size_t *produced)
{
    *produced = 0;
    if (!dst_cap) {
        return false;
    }
#if defined(BOOK_HOST_TEST)
    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
        return false;
    }
    zs.next_in = (Bytef *)src;
    zs.avail_in = (uInt)src_len;
    zs.next_out = dst;
    zs.avail_out = (uInt)dst_cap;
    int rc;
    for (;;) {
        rc = inflate(&zs, Z_NO_FLUSH);
        if (rc == Z_STREAM_END) {
            break;
        }
        if (rc == Z_OK) {
            if (zs.avail_out == 0 || zs.avail_in == 0) {
                break;
            }
            continue;
        }
        if (rc == Z_BUF_ERROR) {
            break;
        }
        break;
    }
    *produced = dst_cap - zs.avail_out;
    bool ok = rc == Z_STREAM_END || rc == Z_OK || rc == Z_BUF_ERROR;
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
        size_t out_bytes = dst_cap - made;
        tinfl_status st = tinfl_decompress(d, in, &in_bytes, (mz_uint8 *)dst,
                                           (mz_uint8 *)dst + made, &out_bytes,
                                           TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF |
                                           TINFL_FLAG_HAS_MORE_INPUT);
        in += in_bytes;
        in_left -= in_bytes;
        made += out_bytes;
        if (st == TINFL_STATUS_DONE) {
            ok = true;
            break;
        }
        if (st == TINFL_STATUS_HAS_MORE_OUTPUT) {
            if (made == dst_cap) {
                ok = true;
                break;
            }
            continue;
        }
        if (st == TINFL_STATUS_NEEDS_MORE_INPUT) {
            if (!in_left) {
                ok = true;
                break;
            }
            continue;
        }
        break;
    }
    bk_free(d);
    *produced = made;
    return ok;
#endif
}

/* ---------------- ZIP 目录 ---------------- */

static bool bk_zip_hash_insert(book_t *book, uint32_t zi)
{
    if (!book->zip_hash || !book->zip_hash_size || zi >= book->entry_count) {
        return false;
    }
    const bk_zip_entry_t *e = &book->entries[zi];
    const char *name = bk_pool_ptr(&book->pool, e->name_off);
    if (!name) {
        return false;
    }
    uint32_t mask = book->zip_hash_size - 1;
    uint32_t pos = bk_hash_bytes(name, e->name_len, true) & mask;
    for (uint32_t probes = 0; probes < book->zip_hash_size; probes++) {
        if (book->zip_hash[pos] == BK_BAD_U32) {
            book->zip_hash[pos] = zi;
            return true;
        }
        pos = (pos + 1) & mask;
    }
    return false;
}

static bool bk_zip_lookup(const book_t *book, const char *name, uint32_t *zi_out)
{
    if (!book || !name || !book->zip_hash || !book->zip_hash_size) {
        return false;
    }
    size_t len = strlen(name);
    uint32_t mask = book->zip_hash_size - 1;
    uint32_t pos = bk_hash_bytes(name, len, true) & mask;
    uint32_t ci_match = BK_BAD_U32;
    for (uint32_t probes = 0; probes < book->zip_hash_size; probes++) {
        uint32_t zi = book->zip_hash[pos];
        if (zi == BK_BAD_U32) {
            break;
        }
        if (zi < book->entry_count) {
            const bk_zip_entry_t *e = &book->entries[zi];
            const char *ename = bk_pool_ptr(&book->pool, e->name_off);
            if (ename && e->name_len == len && bk_ci_equal_n(ename, name, len)) {
                if (memcmp(ename, name, len) == 0) {
                    if (zi_out) {
                        *zi_out = zi;
                    }
                    return true;
                }
                if (ci_match == BK_BAD_U32) {
                    ci_match = zi;
                }
            }
        }
        pos = (pos + 1) & mask;
    }
    if (ci_match != BK_BAD_U32) {
        if (zi_out) {
            *zi_out = ci_match;
        }
        return true;
    }
    return false;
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
        (uint64_t)cd_off + cd_size > book->file_size ||
        (uint64_t)total * 46u > cd_size) {
        return BOOK_ERR_FORMAT;
    }
    uint32_t table_size = bk_next_pow2((uint32_t)total * 2u);
    if (table_size < 2) {
        table_size = 2;
    }
    book->entries = bk_alloc((size_t)total * sizeof(*book->entries));
    if (!book->entries) {
        return BOOK_ERR_NO_MEM;
    }
    book->zip_hash = bk_alloc((size_t)table_size * sizeof(*book->zip_hash));
    if (!book->zip_hash) {
        return BOOK_ERR_NO_MEM;
    }
    book->zip_hash_size = table_size;
    for (uint32_t i = 0; i < table_size; i++) {
        book->zip_hash[i] = BK_BAD_U32;
    }
    char *raw = bk_alloc(BK_PATH_MAX);
    char *norm = bk_alloc(BK_PATH_MAX);
    if (!raw || !norm) {
        bk_free(raw);
        bk_free(norm);
        return BOOK_ERR_NO_MEM;
    }
    if (fseek(book->fp, (long)cd_off, SEEK_SET) != 0) {
        bk_free(raw);
        bk_free(norm);
        return BOOK_ERR_IO;
    }
    uint64_t pos = 0;
    book_err_t err = BOOK_OK;
    for (uint16_t i = 0; i < total; i++) {
        if (pos + 46u > cd_size) {
            err = BOOK_ERR_FORMAT;
            break;
        }
        uint8_t h[46];
        if (fread(h, 1, sizeof(h), book->fp) != sizeof(h)) {
            err = BOOK_ERR_IO;
            break;
        }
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
        uint64_t variable = (uint64_t)nlen + elen + clen;
        if (pos + 46u + variable > cd_size) {
            err = BOOK_ERR_FORMAT;
            break;
        }
        pos += 46u + variable;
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
        bool readable_name = nlen > 0 && nlen < BK_PATH_MAX;
        if (readable_name) {
            if (fread(raw, 1, nlen, book->fp) != nlen) {
                err = BOOK_ERR_IO;
                break;
            }
            raw[nlen] = 0;
        } else if (fseek(book->fp, (long)nlen, SEEK_CUR) != 0) {
            err = BOOK_ERR_IO;
            break;
        }
        if ((uint64_t)elen + clen &&
            fseek(book->fp, (long)((uint32_t)elen + clen), SEEK_CUR) != 0) {
            err = BOOK_ERR_IO;
            break;
        }
        if (!readable_name || memchr(raw, 0, nlen) ||
            raw[nlen - 1] == '/' ||
            bk_resolve_path("", raw, false, norm, BK_PATH_MAX, NULL, 0) != BOOK_OK) {
            continue;
        }
        if ((uint64_t)local_off + 30u > book->file_size ||
            (uint64_t)local_off + 30u + nlen > book->file_size) {
            continue;
        }
        size_t norm_len = strlen(norm);
        if (book->entry_count >= total) {
            err = BOOK_ERR_FORMAT;
            break;
        }
        bk_zip_entry_t *e = &book->entries[book->entry_count];
        memset(e, 0, sizeof(*e));
        e->local_off = local_off;
        e->comp_size = comp;
        e->uncomp_size = uncomp;
        e->crc = crc;
        e->method = (uint8_t)method;
        uint32_t name_off;
        if (!bk_pool_add(&book->pool, norm, norm_len, &name_off)) {
            err = BOOK_ERR_TOO_LARGE;
            break;
        }
        e->name_off = name_off;
        e->name_len = (uint16_t)norm_len;
        book->entry_count++;
        if (!bk_zip_hash_insert(book, book->entry_count - 1)) {
            err = BOOK_ERR_NO_MEM;
            break;
        }
    }
    bk_free(raw);
    bk_free(norm);
    return err;
}

static book_err_t bk_zip_entry_data(book_t *book, const bk_zip_entry_t *e, uint64_t *off_out)
{
    uint8_t local[30];
    if (!book || !book->fp || !e || !off_out ||
        !bk_read_at(book->fp, e->local_off, local, sizeof(local)) ||
        bk_get32(local) != BK_LOCAL_SIG) {
        return BOOK_ERR_FORMAT;
    }
    uint16_t nlen = bk_get16(local + 26);
    uint16_t elen = bk_get16(local + 28);
    uint64_t data_off = (uint64_t)e->local_off + 30u + nlen + elen;
    if (data_off + e->comp_size > book->file_size) {
        return BOOK_ERR_FORMAT;
    }
    *off_out = data_off;
    return BOOK_OK;
}

static book_err_t bk_zip_read_full(book_t *book, const bk_zip_entry_t *e, size_t cap,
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
    uint64_t data_off = 0;
    book_err_t err = bk_zip_entry_data(book, e, &data_off);
    if (err != BOOK_OK) {
        return err;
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

static book_err_t bk_zip_read_prefix(book_t *book, const bk_zip_entry_t *e, size_t cap,
                                     uint8_t **out, size_t *out_len)
{
    if (!book || !book->fp || !e || !out || !out_len || !cap) {
        return BOOK_ERR_ARG;
    }
    *out = NULL;
    *out_len = 0;
    uint64_t data_off = 0;
    book_err_t err = bk_zip_entry_data(book, e, &data_off);
    if (err != BOOK_OK) {
        return err;
    }
    uint8_t *dst = bk_alloc(cap + 1);
    if (!dst) {
        return BOOK_ERR_NO_MEM;
    }
    size_t made = 0;
    if (e->method == 0) {
        if (e->comp_size != e->uncomp_size) {
            bk_free(dst);
            return BOOK_ERR_FORMAT;
        }
        size_t n = e->uncomp_size < cap ? (size_t)e->uncomp_size : cap;
        if (n && !bk_read_at(book->fp, data_off, dst, n)) {
            bk_free(dst);
            return BOOK_ERR_IO;
        }
        made = n;
    } else if (e->method == 8) {
        if (!e->comp_size) {
            bk_free(dst);
            return BOOK_ERR_FORMAT;
        }
        size_t avail = e->comp_size < BK_LABEL_COMP_PREFIX
                           ? (size_t)e->comp_size
                           : (size_t)BK_LABEL_COMP_PREFIX;
        uint8_t *src = bk_alloc(avail);
        if (!src) {
            bk_free(dst);
            return BOOK_ERR_NO_MEM;
        }
        if (!bk_read_at(book->fp, data_off, src, avail)) {
            bk_free(src);
            bk_free(dst);
            return BOOK_ERR_IO;
        }
        bool ok = bk_inflate_raw_prefix(src, avail, dst, cap, &made);
        bk_free(src);
        if (!ok) {
            bk_free(dst);
            return BOOK_ERR_FORMAT;
        }
    } else {
        bk_free(dst);
        return BOOK_ERR_UNSUPPORTED;
    }
    dst[made] = 0;
    *out = dst;
    *out_len = made;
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

/* ---------------- 容器与 OPF ---------------- */

static book_err_t bk_parse_container(book_t *book, uint32_t *opf_index_out)
{
    uint32_t ci = 0;
    if (!bk_zip_lookup(book, "META-INF/container.xml", &ci)) {
        return BOOK_ERR_FORMAT;
    }
    uint8_t *data_u8 = NULL;
    size_t len = 0;
    book_err_t err = bk_zip_read_full(book, &book->entries[ci], BOOK_MAX_META_BYTES,
                                      &data_u8, &len);
    if (err != BOOK_OK) {
        return err;
    }
    char *data = (char *)data_u8;
    if (memchr(data, 0, len) || !bk_utf8_valid(data, len, true)) {
        bk_free(data);
        return BOOK_ERR_UTF8;
    }
    const char *p = bk_skip_bom(data, &len);
    const char *end = p + len;
    char *raw = bk_alloc(BK_PATH_MAX);
    char *resolved = bk_alloc(BK_PATH_MAX);
    char *scratch = bk_alloc(BK_PATH_MAX);
    if (!raw || !resolved || !scratch) {
        bk_free(raw);
        bk_free(resolved);
        bk_free(scratch);
        bk_free(data);
        return BOOK_ERR_NO_MEM;
    }
    uint32_t first = BK_BAD_U32;
    uint32_t preferred = BK_BAD_U32;
    bk_tok_t tok;
    int r;
    while ((r = bk_xml_next(&p, end, &tok)) != 0) {
        if (r < 0) {
            err = BOOK_ERR_FORMAT;
            break;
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
        char media[96];
        int fa = bk_xml_attr(tok.attrs, tok.attrs_len, "full-path", raw, BK_PATH_MAX);
        if (fa != 1) {
            continue;
        }
        int ma = bk_xml_attr(tok.attrs, tok.attrs_len, "media-type", media, sizeof(media));
        if (ma < 0) {
            continue;
        }
        if (bk_resolve_path("", raw, true, resolved, BK_PATH_MAX,
                            scratch, BK_PATH_MAX) != BOOK_OK) {
            continue;
        }
        uint32_t zi = 0;
        if (!bk_zip_lookup(book, resolved, &zi)) {
            continue;
        }
        if (ma == 1 && bk_media_is_opf(media)) {
            if (preferred == BK_BAD_U32) {
                preferred = zi;
            }
        } else if (first == BK_BAD_U32) {
            first = zi;
        }
    }
    bk_free(raw);
    bk_free(resolved);
    bk_free(scratch);
    bk_free(data);
    if (err != BOOK_OK) {
        return err;
    }
    uint32_t choice = preferred != BK_BAD_U32 ? preferred : first;
    if (choice == BK_BAD_U32) {
        return BOOK_ERR_FORMAT;
    }
    *opf_index_out = choice;
    return BOOK_OK;
}

static void bk_manifest_map_free(bk_manifest_map_t *map)
{
    if (!map) {
        return;
    }
    bk_free(map->recs);
    bk_free(map->table);
    bk_pool_free(&map->ids);
    memset(map, 0, sizeof(*map));
}

static bool bk_manifest_find(const bk_manifest_map_t *map, const char *id,
                             uint32_t *rec_index)
{
    if (!map || !map->table || !map->table_size || !id) {
        return false;
    }
    size_t id_len = strlen(id);
    uint32_t mask = map->table_size - 1;
    uint32_t pos = bk_hash_bytes(id, id_len, false) & mask;
    for (uint32_t probes = 0; probes < map->table_size; probes++) {
        int32_t ri = map->table[pos];
        if (ri < 0) {
            return false;
        }
        if ((uint32_t)ri < map->count) {
            const bk_manifest_rec_t *rec = &map->recs[ri];
            const char *rid = bk_pool_ptr(&map->ids, rec->id_off);
            if (rid && rec->id_len == id_len && memcmp(rid, id, id_len) == 0) {
                if (rec_index) {
                    *rec_index = (uint32_t)ri;
                }
                return true;
            }
        }
        pos = (pos + 1) & mask;
    }
    return false;
}

static bool bk_manifest_add(bk_manifest_map_t *map, const char *id, uint32_t zip_index,
                            bool text_ok, bool is_nav, bool is_ncx)
{
    if (!map || !map->table || !id || !id[0] || map->count >= map->cap) {
        return false;
    }
    if (bk_manifest_find(map, id, NULL)) {
        return false;
    }
    size_t id_len = strlen(id);
    uint32_t off = 0;
    if (!bk_pool_add(&map->ids, id, id_len, &off)) {
        return false;
    }
    uint32_t ri = map->count++;
    bk_manifest_rec_t *rec = &map->recs[ri];
    memset(rec, 0, sizeof(*rec));
    rec->id_off = off;
    rec->zip_index = (int32_t)zip_index;
    rec->id_len = (uint16_t)id_len;
    rec->text_ok = text_ok ? 1u : 0u;
    rec->is_nav = is_nav ? 1u : 0u;
    rec->is_ncx = is_ncx ? 1u : 0u;
    uint32_t mask = map->table_size - 1;
    uint32_t pos = bk_hash_bytes(id, id_len, false) & mask;
    for (uint32_t probes = 0; probes < map->table_size; probes++) {
        if (map->table[pos] < 0) {
            map->table[pos] = (int32_t)ri;
            return true;
        }
        pos = (pos + 1) & mask;
    }
    return false;
}

typedef struct {
    char id[BK_ID_MAX];
    char idref[BK_ID_MAX];
    char linear[8];
    char href[BK_PATH_MAX];
    char resolved[BK_PATH_MAX];
    char base[BK_PATH_MAX];
    char scratch[BK_PATH_MAX];
    char media[96];
    char props[256];
    char toc_id[BK_ID_MAX];
    char cover_id[BK_ID_MAX];
} bk_opf_work_t;

static book_err_t bk_opf_count(const char *doc, const char *end, bk_opf_work_t *w,
                               uint32_t *item_count, uint32_t *spine_count)
{
    bool in_manifest = false;
    bool in_spine = false;
    uint32_t items = 0;
    uint32_t spines = 0;
    const char *p = doc;
    bk_tok_t tok;
    int r;
    while ((r = bk_xml_next(&p, end, &tok)) != 0) {
        if (r < 0) {
            return BOOK_ERR_FORMAT;
        }
        if (tok.kind != BK_TOK_START && tok.kind != BK_TOK_END) {
            continue;
        }
        const char *local = NULL;
        size_t local_len = 0;
        bk_local_name(tok.name, tok.name_len, &local, &local_len);
        bool start = tok.kind == BK_TOK_START;
        if (bk_name_is(local, local_len, "manifest")) {
            in_manifest = start && !tok.self_closing;
            continue;
        }
        if (bk_name_is(local, local_len, "spine")) {
            if (start && !tok.self_closing) {
                in_spine = true;
                if (!w->toc_id[0]) {
                    (void)bk_xml_attr(tok.attrs, tok.attrs_len, "toc", w->toc_id,
                                      sizeof(w->toc_id));
                }
            } else {
                in_spine = false;
            }
            continue;
        }
        if (in_manifest && start && bk_name_is(local, local_len, "item")) {
            if (++items > BK_MANIFEST_MAX) {
                return BOOK_ERR_TOO_MANY;
            }
            continue;
        }
        if (in_spine && start && bk_name_is(local, local_len, "itemref")) {
            int l = bk_xml_attr(tok.attrs, tok.attrs_len, "linear", w->linear,
                                sizeof(w->linear));
            if (l < 0) {
                return BOOK_ERR_FORMAT;
            }
            if (l == 1 && bk_ci_equal(w->linear, "no")) {
                continue;
            }
            if (++spines > BOOK_MAX_CHAPTERS) {
                return BOOK_ERR_TOO_MANY;
            }
        }
    }
    *item_count = items;
    *spine_count = spines;
    return BOOK_OK;
}

static book_err_t bk_parse_opf(book_t *book, uint32_t opf_index, bk_toc_info_t *toc_out)
{
    if (toc_out) {
        memset(toc_out, 0, sizeof(*toc_out));
    }
    uint8_t *data_u8 = NULL;
    size_t len = 0;
    book_err_t err = bk_zip_read_full(book, &book->entries[opf_index],
                                      BOOK_MAX_META_BYTES, &data_u8, &len);
    if (err != BOOK_OK) {
        return err;
    }
    char *data = (char *)data_u8;
    if (memchr(data, 0, len) || !bk_utf8_valid(data, len, true)) {
        bk_free(data);
        return BOOK_ERR_UTF8;
    }
    const char *doc = bk_skip_bom(data, &len);
    const char *end = doc + len;
    bk_opf_work_t *w = bk_alloc(sizeof(*w));
    if (!w) {
        bk_free(data);
        return BOOK_ERR_NO_MEM;
    }
    memset(w, 0, sizeof(*w));
    uint32_t item_count = 0;
    uint32_t spine_count = 0;
    err = bk_opf_count(doc, end, w, &item_count, &spine_count);
    if (err != BOOK_OK) {
        goto done;
    }
    if (!spine_count) {
        err = BOOK_ERR_NO_CHAPTERS;
        goto done;
    }
    bk_manifest_map_t map;
    memset(&map, 0, sizeof(map));
    map.cap = item_count;
    if (item_count) {
        map.recs = bk_alloc((size_t)item_count * sizeof(*map.recs));
        if (!map.recs) {
            err = BOOK_ERR_NO_MEM;
            goto done;
        }
        map.table_size = bk_next_pow2(item_count * 2u);
        if (map.table_size < 2) {
            map.table_size = 2;
        }
        map.table = bk_alloc((size_t)map.table_size * sizeof(*map.table));
        if (!map.table) {
            err = BOOK_ERR_NO_MEM;
            bk_manifest_map_free(&map);
            goto done;
        }
        for (uint32_t i = 0; i < map.table_size; i++) {
            map.table[i] = -1;
        }
    }
    bk_chapter_t *chapters = bk_alloc((size_t)spine_count * sizeof(*chapters));
    if (!chapters) {
        err = BOOK_ERR_NO_MEM;
        bk_manifest_map_free(&map);
        goto done;
    }
    const char *opf_name = bk_zip_name(book, opf_index, NULL);
    if (opf_name) {
        bk_dirname(opf_name, w->base, sizeof(w->base));
    }
    uint32_t toc_nav_zip = BK_BAD_U32;
    uint32_t toc_ncx_zip = BK_BAD_U32;
    uint32_t manifest_items = 0;

    /* 找到所有 manifest item，建立 id -> ZIP 索引哈希表。 */
    {
        bool in_manifest = false;
        const char *p = doc;
        bk_tok_t tok;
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
            bool start = tok.kind == BK_TOK_START;
            if (bk_name_is(local, local_len, "manifest")) {
                in_manifest = start && !tok.self_closing;
                continue;
            }
            if (start && bk_name_is(local, local_len, "meta") &&
                bk_xml_attr(tok.attrs, tok.attrs_len, "name", w->media, sizeof(w->media)) == 1 &&
                !strcmp(w->media,"cover")) {
                if (bk_xml_attr(tok.attrs,tok.attrs_len,"content",w->cover_id,sizeof(w->cover_id)) != 1)
                    w->cover_id[0]=0;
            }
            if (!in_manifest || !start || !bk_name_is(local, local_len, "item")) {
                continue;
            }
            if (++manifest_items > BK_MANIFEST_MAX) {
                err = BOOK_ERR_TOO_MANY;
                break;
            }
            w->id[0] = 0;
            w->href[0] = 0;
            w->media[0] = 0;
            w->props[0] = 0;
            int ia = bk_xml_attr(tok.attrs, tok.attrs_len, "id", w->id, sizeof(w->id));
            int ha = bk_xml_attr(tok.attrs, tok.attrs_len, "href", w->href, sizeof(w->href));
            int ma = bk_xml_attr(tok.attrs, tok.attrs_len, "media-type", w->media,
                                 sizeof(w->media));
            int pa = bk_xml_attr(tok.attrs, tok.attrs_len, "properties", w->props,
                                 sizeof(w->props));
            int32_t zi = -1;
            if (ha == 1 && w->href[0] &&
                bk_resolve_path(w->base, w->href, true, w->resolved, BK_PATH_MAX,
                                w->scratch, BK_PATH_MAX) == BOOK_OK) {
                uint32_t found = 0;
                if (bk_zip_lookup(book, w->resolved, &found)) {
                    zi = (int32_t)found;
                }
            }
            bool text_ok = false;
            if (ma == 1 && w->media[0]) {
                text_ok = bk_media_is_xhtml(w->media);
            } else if (ha == 1) {
                text_ok = bk_has_text_suffix(w->href);
            }
            bool is_nav = pa == 1 && bk_props_has_token(w->props, "nav");
            if (zi >= 0 && ((pa == 1 && bk_props_has_token(w->props,"cover-image")) ||
                (!book->cover_plus_one && (!strcmp(w->id,"cover") || !strcmp(w->id,"cover-image"))
                 && !strncmp(w->media,"image/",6))))
                book->cover_plus_one = (uint32_t)zi + 1;
            bool is_ncx = ma == 1 && bk_media_is_ncx(w->media);
            if (is_nav && zi >= 0 && toc_nav_zip == BK_BAD_U32) {
                toc_nav_zip = (uint32_t)zi;
            }
            if (is_ncx && zi >= 0 && toc_ncx_zip == BK_BAD_U32) {
                toc_ncx_zip = (uint32_t)zi;
            }
            if (ia == 1 && w->id[0]) {
                /* 即使 ZIP 中不存在也登记，spine 引用时再报格式错误。 */
                (void)bk_manifest_add(&map, w->id,
                                      zi >= 0 ? (uint32_t)zi : BK_BAD_U32,
                                      text_ok, is_nav, is_ncx);
            }
        }
    }
    if (err == BOOK_OK && w->cover_id[0]) {
        uint32_t ri;
        if (bk_manifest_find(&map,w->cover_id,&ri) && ri < map.count && map.recs[ri].zip_index >= 0)
            book->cover_plus_one = (uint32_t)map.recs[ri].zip_index + 1;
    }
    if (err == BOOK_OK && w->toc_id[0]) {
        uint32_t ri = 0;
        if (bk_manifest_find(&map, w->toc_id, &ri) && ri < map.count) {
            const bk_manifest_rec_t *rec = &map.recs[ri];
            if (rec->is_ncx && rec->zip_index >= 0) {
                toc_ncx_zip = (uint32_t)rec->zip_index;
            }
        }
    }

    uint32_t chapter_count = 0;
    if (err == BOOK_OK) {
        bool in_spine = false;
        const char *p = doc;
        bk_tok_t tok;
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
            bool start = tok.kind == BK_TOK_START;
            if (bk_name_is(local, local_len, "spine")) {
                in_spine = start && !tok.self_closing;
                continue;
            }
            if (!in_spine || !start || !bk_name_is(local, local_len, "itemref")) {
                continue;
            }
            int l = bk_xml_attr(tok.attrs, tok.attrs_len, "linear", w->linear,
                                sizeof(w->linear));
            if (l < 0) {
                err = BOOK_ERR_FORMAT;
                break;
            }
            if (l == 1 && bk_ci_equal(w->linear, "no")) {
                continue;
            }
            int a = bk_xml_attr(tok.attrs, tok.attrs_len, "idref", w->idref,
                                sizeof(w->idref));
            if (a != 1 || !w->idref[0]) {
                err = BOOK_ERR_FORMAT;
                break;
            }
            uint32_t ri = 0;
            if (!bk_manifest_find(&map, w->idref, &ri) || ri >= map.count) {
                err = BOOK_ERR_FORMAT;
                break;
            }
            const bk_manifest_rec_t *rec = &map.recs[ri];
            if (rec->zip_index < 0) {
                err = BOOK_ERR_FORMAT;
                break;
            }
            if (!rec->text_ok) {
                err = BOOK_ERR_UNSUPPORTED;
                break;
            }
            if (chapter_count >= spine_count || chapter_count >= BOOK_MAX_CHAPTERS) {
                err = BOOK_ERR_TOO_MANY;
                break;
            }
            bk_chapter_t *ch = &chapters[chapter_count++];
            ch->zip_index = (uint32_t)rec->zip_index;
            ch->label_off = BK_BAD_U32;
            ch->label_len = 0;
            ch->reserved = 0;
        }
    }
    if (err == BOOK_OK && !chapter_count) {
        err = BOOK_ERR_NO_CHAPTERS;
    }
    bk_manifest_map_free(&map);
    if (err == BOOK_OK) {
        book->chapters = chapters;
        book->chapter_count = chapter_count;
        chapters = NULL;
        toc_out->valid = true;
        if (toc_nav_zip != BK_BAD_U32) {
            toc_out->is_nav = true;
            toc_out->zip_index = toc_nav_zip;
        } else if (toc_ncx_zip != BK_BAD_U32) {
            toc_out->is_nav = false;
            toc_out->zip_index = toc_ncx_zip;
        } else {
            toc_out->valid = false;
        }
    }
    bk_free(chapters);

done:
    bk_free(w);
    bk_free(data);
    return err;
}

/* ---------------- 目录（nav / NCX） ---------------- */

typedef struct {
    char base[BK_PATH_MAX];
    char href[BK_PATH_MAX];
    char resolved[BK_PATH_MAX];
    char scratch[BK_PATH_MAX];
    char label[BK_LABEL_MAX + 1];
    char nav_type[256];
} bk_toc_work_t;

static void bk_toc_apply(book_t *book, const int32_t *zip_to_chapter, bk_toc_work_t *w,
                         size_t label_len)
{
    if (!label_len || label_len > BK_LABEL_MAX ||
        !bk_utf8_valid(w->label, label_len, true)) {
        return;
    }
    if (bk_resolve_path(w->base, w->href, true, w->resolved, BK_PATH_MAX,
                        w->scratch, BK_PATH_MAX) != BOOK_OK) {
        return;
    }
    uint32_t zi = 0;
    if (!bk_zip_lookup(book, w->resolved, &zi) || zi >= book->entry_count) {
        return;
    }
    int32_t ci = zip_to_chapter[zi];
    if (ci < 0 || (uint32_t)ci >= book->chapter_count) {
        return;
    }
    bk_chapter_t *ch = &book->chapters[ci];
    if (ch->label_len) {
        return;
    }
    uint32_t off = 0;
    if (!bk_pool_add(&book->pool, w->label, label_len, &off)) {
        return;
    }
    ch->label_off = off;
    ch->label_len = (uint16_t)label_len;
}

static bool bk_nav_is_toc(const bk_tok_t *tok, bk_toc_work_t *w)
{
    int a = bk_xml_attr2(tok->attrs, tok->attrs_len, "epub:type", "type",
                         w->nav_type, sizeof(w->nav_type));
    return a == 1 && bk_props_has_token(w->nav_type, "toc");
}

static void bk_parse_nav(book_t *book, const char *doc, const char *end,
                         bk_toc_work_t *w, const int32_t *zip_to_chapter)
{
    bool toc_found = false;
    {
        const char *p = doc;
        bk_tok_t tok;
        int r;
        while ((r = bk_xml_next(&p, end, &tok)) != 0) {
            if (r < 0) {
                return;
            }
            if (tok.kind != BK_TOK_START) {
                continue;
            }
            const char *local = NULL;
            size_t local_len = 0;
            bk_local_name(tok.name, tok.name_len, &local, &local_len);
            if (bk_name_is(local, local_len, "nav") && bk_nav_is_toc(&tok, w)) {
                toc_found = true;
                break;
            }
        }
    }
    int nav_depth = 0;
    int target_depth = 0;
    bool target_chosen = false;
    bool in_target = false;
    bool in_anchor = false;
    bk_text_t text;
    bk_text_init(&text, w->label, BK_LABEL_MAX);
    const char *p = doc;
    bk_tok_t tok;
    int r;
    while ((r = bk_xml_next(&p, end, &tok)) != 0) {
        if (r < 0) {
            break;
        }
        const char *local = NULL;
        size_t local_len = 0;
        if (tok.kind == BK_TOK_START || tok.kind == BK_TOK_END) {
            bk_local_name(tok.name, tok.name_len, &local, &local_len);
            bool start = tok.kind == BK_TOK_START;
            if (bk_name_is(local, local_len, "nav")) {
                if (start && !tok.self_closing) {
                    nav_depth++;
                    if (!target_chosen) {
                        bool pick = !toc_found || bk_nav_is_toc(&tok, w);
                        if (pick) {
                            target_chosen = true;
                            in_target = true;
                            target_depth = nav_depth;
                        }
                    }
                } else if (!start) {
                    if (in_target && nav_depth == target_depth) {
                        in_target = false;
                    }
                    if (nav_depth > 0) {
                        nav_depth--;
                    }
                }
                continue;
            }
            if (!in_target) {
                continue;
            }
            if (bk_name_is(local, local_len, "a")) {
                if (start) {
                    if (in_anchor) {
                        bool ok = bk_text_finish(&text);
                        if (ok) {
                            bk_toc_apply(book, zip_to_chapter, w, text.len);
                        }
                        in_anchor = false;
                    }
                    if (!tok.self_closing) {
                        int h = bk_xml_attr(tok.attrs, tok.attrs_len, "href", w->href,
                                            sizeof(w->href));
                        if (h == 1 && w->href[0]) {
                            bk_text_init(&text, w->label, BK_LABEL_MAX);
                            in_anchor = true;
                        }
                    }
                } else if (in_anchor) {
                    bool ok = bk_text_finish(&text);
                    if (ok) {
                        bk_toc_apply(book, zip_to_chapter, w, text.len);
                    }
                    in_anchor = false;
                }
            }
        } else if (in_target && in_anchor) {
            bk_append_plain(&text, tok.ptr, tok.len, tok.kind == BK_TOK_TEXT);
        }
    }
    if (in_anchor) {
        bool ok = bk_text_finish(&text);
        if (ok) {
            bk_toc_apply(book, zip_to_chapter, w, text.len);
        }
    }
}

static void bk_parse_ncx(book_t *book, const char *doc, const char *end,
                         bk_toc_work_t *w, const int32_t *zip_to_chapter)
{
    bool in_text = false;
    bool label_ready = false;
    int navpoint_depth = 0;
    bk_text_t text;
    bk_text_init(&text, w->label, BK_LABEL_MAX);
    const char *p = doc;
    bk_tok_t tok;
    int r;
    while ((r = bk_xml_next(&p, end, &tok)) != 0) {
        if (r < 0) {
            break;
        }
        if (tok.kind == BK_TOK_START || tok.kind == BK_TOK_END) {
            const char *local = NULL;
            size_t local_len = 0;
            bk_local_name(tok.name, tok.name_len, &local, &local_len);
            bool start = tok.kind == BK_TOK_START;
            if (bk_name_is(local, local_len, "navpoint")) {
                if (start) {
                    if (!tok.self_closing) {
                        navpoint_depth++;
                    }
                    in_text = false;
                    label_ready = false;
                } else {
                    if (navpoint_depth > 0) {
                        navpoint_depth--;
                    }
                    label_ready = false;
                    in_text = false;
                }
            } else if (navpoint_depth > 0 && bk_name_is(local, local_len, "text")) {
                if (start) {
                    bk_text_init(&text, w->label, BK_LABEL_MAX);
                    in_text = true;
                    label_ready = false;
                } else if (in_text) {
                    in_text = false;
                    label_ready = bk_text_finish(&text);
                }
            } else if (navpoint_depth > 0 && bk_name_is(local, local_len, "content") &&
                       start) {
                if (label_ready) {
                    int s = bk_xml_attr(tok.attrs, tok.attrs_len, "src", w->href,
                                        sizeof(w->href));
                    if (s == 1 && w->href[0]) {
                        bk_toc_apply(book, zip_to_chapter, w, text.len);
                    }
                    label_ready = false;
                }
            }
        } else if (in_text && navpoint_depth > 0) {
            bk_append_plain(&text, tok.ptr, tok.len, tok.kind == BK_TOK_TEXT);
        }
    }
}

static bool bk_parse_toc(book_t *book, const bk_toc_info_t *toc,
                         const int32_t *zip_to_chapter)
{
    if (!book || !toc || !toc->valid || toc->zip_index >= book->entry_count) {
        return false;
    }
    uint8_t *data_u8 = NULL;
    size_t len = 0;
    if (bk_zip_read_full(book, &book->entries[toc->zip_index], BOOK_MAX_META_BYTES,
                         &data_u8, &len) != BOOK_OK) {
        return false;
    }
    char *data = (char *)data_u8;
    if (memchr(data, 0, len) || !bk_utf8_valid(data, len, true)) {
        bk_free(data);
        return false;
    }
    const char *doc = bk_skip_bom(data, &len);
    const char *end = doc + len;
    bk_toc_work_t *w = bk_alloc(sizeof(*w));
    if (!w) {
        bk_free(data);
        return false;
    }
    memset(w, 0, sizeof(*w));
    const char *toc_name = bk_zip_name(book, toc->zip_index, NULL);
    if (toc_name) {
        bk_dirname(toc_name, w->base, sizeof(w->base));
    }
    if (toc->is_nav) {
        bk_parse_nav(book, doc, end, w, zip_to_chapter);
    } else {
        bk_parse_ncx(book, doc, end, w, zip_to_chapter);
    }
    bk_free(w);
    bk_free(data);
    return true;
}

/* ---------------- 标题 ---------------- */

static bool bk_copy_utf8_label(char *out, size_t cap, const char *s, size_t len)
{
    if (!out || !cap || !s || !len) {
        return false;
    }
    if (len >= cap) {
        len = cap - 1;
        while (len > 0 && ((unsigned char)s[len] & 0xC0u) == 0x80u) {
            len--;
        }
    }
    if (!len) {
        out[0] = 0;
        return false;
    }
    memcpy(out, s, len);
    out[len] = 0;
    return true;
}

static bool bk_file_label_copy(const char *name, size_t name_len, char *out, size_t cap)
{
    if (!name || !out || !cap) {
        return false;
    }
    out[0] = 0;
    size_t start = 0;
    for (size_t i = 0; i < name_len; i++) {
        if (name[i] == '/') {
            start = i + 1;
        }
    }
    size_t end = name_len;
    size_t dot = 0;
    for (size_t i = name_len; i > start; i--) {
        if (name[i - 1] == '.') {
            dot = i - 1;
            break;
        }
    }
    if (dot > start) {
        end = dot;
    }
    if (end <= start || !bk_utf8_valid(name + start, end - start, true)) {
        return false;
    }
    return bk_copy_utf8_label(out, cap, name + start, end - start);
}

static bool bk_extract_xhtml_title(const char *doc, const char *end, char *out, size_t cap)
{
    char *label = bk_alloc(BK_LABEL_MAX + 1);
    if (!label) {
        return false;
    }
    static const char *const meta_skip[] = {"script", "style", "svg", "noscript", NULL};
    bk_text_t text;
    bk_text_init(&text, label, BK_LABEL_MAX);
    bool in_head = false;
    bool in_title = false;
    bool in_heading = false;
    bool found = false;
    int skip_depth = 0;
    const char *p = doc;
    bk_tok_t tok;
    int r;
    while ((r = bk_xml_next(&p, end, &tok)) != 0) {
        if (r < 0) {
            break;
        }
        if (tok.kind == BK_TOK_START || tok.kind == BK_TOK_END) {
            const char *local = NULL;
            size_t local_len = 0;
            bk_local_name(tok.name, tok.name_len, &local, &local_len);
            bool start = tok.kind == BK_TOK_START;
            if (bk_tag_in(local, local_len, meta_skip)) {
                if (start && !tok.self_closing) {
                    skip_depth++;
                } else if (!start && skip_depth > 0) {
                    skip_depth--;
                }
                continue;
            }
            if (skip_depth > 0) {
                continue;
            }
            if (bk_name_is(local, local_len, "head")) {
                in_head = start && !tok.self_closing;
                continue;
            }
            if (bk_name_is(local, local_len, "title")) {
                if (start) {
                    if (!tok.self_closing && !in_title) {
                        bk_text_init(&text, label, BK_LABEL_MAX);
                        in_title = true;
                    }
                } else if (in_title) {
                    in_title = false;
                    if (bk_text_finish(&text)) {
                        found = bk_copy_utf8_label(out, cap, label, text.len);
                        break;
                    }
                }
                continue;
            }
            if (bk_name_is(local, local_len, "h1") ||
                bk_name_is(local, local_len, "h2") ||
                bk_name_is(local, local_len, "h3")) {
                if (start) {
                    if (!tok.self_closing && !in_heading && !in_title && !in_head) {
                        bk_text_init(&text, label, BK_LABEL_MAX);
                        in_heading = true;
                    }
                } else if (in_heading) {
                    in_heading = false;
                    if (bk_text_finish(&text)) {
                        found = bk_copy_utf8_label(out, cap, label, text.len);
                        break;
                    }
                }
                continue;
            }
        } else if (skip_depth == 0 && (in_title || in_heading)) {
            bk_append_plain(&text, tok.ptr, tok.len, tok.kind == BK_TOK_TEXT);
        }
    }
    bk_free(label);
    return found;
}

static bool bk_chapter_title_extract(book_t *book, uint32_t zi, char *out, size_t cap)
{
    if (!book || zi >= book->entry_count) {
        return false;
    }
    uint8_t *prefix = NULL;
    size_t plen = 0;
    if (bk_zip_read_prefix(book, &book->entries[zi], BK_LABEL_PREFIX_MAX,
                           &prefix, &plen) != BOOK_OK) {
        return false;
    }
    const char *doc = (const char *)prefix;
    size_t use = plen;
    doc = bk_skip_bom(doc, &use);
    bool ok = bk_extract_xhtml_title(doc, doc + use, out, cap);
    bk_free(prefix);
    return ok;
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

static book_err_t bk_open_epub(const char *path, book_t **out, bool titles)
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
    bk_pool_init(&book->pool);
    book->fp = fp;
    book->file_size = (uint32_t)fsize;
    snprintf(book->path, sizeof(book->path), "%s", path);
    err = bk_zip_load(book);
    if (err == BOOK_OK &&
        (bk_zip_lookup(book, "META-INF/encryption.xml", NULL) ||
         bk_zip_lookup(book, "META-INF/rights.xml", NULL))) {
        err = BOOK_ERR_ENCRYPTED;
    }
    uint32_t opf_index = 0;
    if (err == BOOK_OK) {
        err = bk_parse_container(book, &opf_index);
    }
    bk_toc_info_t toc;
    memset(&toc, 0, sizeof(toc));
    if (err == BOOK_OK) {
        err = bk_parse_opf(book, opf_index, &toc);
    }
    if (titles && err == BOOK_OK && toc.valid) {
        int32_t *zip_to_chapter = bk_alloc((size_t)book->entry_count * sizeof(int32_t));
        if (zip_to_chapter) {
            for (uint32_t i = 0; i < book->entry_count; i++) {
                zip_to_chapter[i] = -1;
            }
            for (uint32_t i = 0; i < book->chapter_count; i++) {
                uint32_t zi = book->chapters[i].zip_index;
                if (zi < book->entry_count && zip_to_chapter[zi] < 0) {
                    zip_to_chapter[zi] = (int32_t)i;
                }
            }
            (void)bk_parse_toc(book, &toc, zip_to_chapter);
            bk_free(zip_to_chapter);
        }
    }
    if (!titles && book->zip_hash) {
        bk_free(book->zip_hash);
        book->zip_hash = NULL;
        book->zip_hash_size = 0;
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
        return bk_open_epub(path, out, true);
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
    bk_free(book->zip_hash);
    bk_free(book->chapters);
    bk_pool_free(&book->pool);
    bk_free(book);
}

int book_chapter_count(const book_t *book)
{
    return book ? (int)book->chapter_count : 0;
}

void book_text_free(char *text)
{
    bk_free(text);
}

book_err_t book_extract_cover(const char *path, uint8_t **data, size_t *length)
{
    if (!path || !data || !length) return BOOK_ERR_ARG;
    *data=NULL;
    *length=0;
    book_t *book=NULL;
    book_err_t err=bk_open_epub(path,&book,false);
    if (err==BOOK_OK) err=book_cover(book,data,length);
    if (book) book_close(book);
    return err;
}

book_err_t book_cover(book_t *book, uint8_t **data, size_t *length)
{
    if (!book || !data || !length) return BOOK_ERR_ARG;
    *data = NULL;
    *length = 0;
    if (!book->cover_plus_one) return BOOK_ERR_NOT_FOUND;
    return bk_zip_read_full(book,&book->entries[book->cover_plus_one-1], 2u*1024*1024,data,length);
}

bool book_chapter_label(const book_t *book, int index, char *out, size_t cap)
{
    if (!out || !cap) {
        return false;
    }
    out[0] = 0;
    if (!book || index < 0) {
        return false;
    }
    if (book->is_txt) {
        if (index != 0) {
            return false;
        }
        return bk_file_label_copy(book->path, strlen(book->path), out, cap);
    }
    if ((uint32_t)index >= book->chapter_count) {
        return false;
    }
    bk_chapter_t *ch = &book->chapters[index];
    if (ch->label_len) {
        const char *label = bk_pool_ptr(&book->pool, ch->label_off);
        return label && bk_copy_utf8_label(out, cap, label, ch->label_len);
    }
    book_t *mutable_book = (book_t *)book;
    if (bk_chapter_title_extract(mutable_book, ch->zip_index, out, cap)) {
        return true;
    }
    out[0] = 0;
    const char *name = bk_zip_name(book, ch->zip_index, NULL);
    if (!name) {
        return false;
    }
    return bk_file_label_copy(name, book->entries[ch->zip_index].name_len, out, cap);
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

book_err_t book_read_image(book_t *book,int index,uint8_t **data,size_t *length)
{
    if(!data || !length) return BOOK_ERR_ARG;
    *data=NULL;
    *length=0;
    if(!book || book->is_txt || index<0 || (uint32_t)index>=book->entry_count) return BOOK_ERR_ARG;
    return bk_zip_read_full(book,&book->entries[index],2u*1024*1024,data,length);
}

book_err_t book_read_chapter(book_t *book, int index, char **text, size_t *len)
{
    if (!book || !text || !len || index < 0) {
        return BOOK_ERR_ARG;
    }
    *text = NULL;
    *len = 0;
    if (book->is_txt) {
        if (index != 0) {
            return BOOK_ERR_ARG;
        }
        return bk_read_txt(book, text, len);
    }
    if ((uint32_t)index >= book->chapter_count) {
        return BOOK_ERR_ARG;
    }
    uint32_t zi = book->chapters[index].zip_index;
    if (zi >= book->entry_count) {
        return BOOK_ERR_FORMAT;
    }
    uint8_t *raw = NULL;
    size_t raw_len = 0;
    book_err_t err = bk_zip_read_full(book, &book->entries[zi], BOOK_MAX_CHAPTER_BYTES,
                                      &raw, &raw_len);
    if (err != BOOK_OK) {
        return err;
    }
    if (memchr(raw, 0, raw_len) || !bk_utf8_valid((const char *)raw, raw_len, true)) {
        bk_free(raw);
        return BOOK_ERR_UTF8;
    }
    char *plain = NULL;
    size_t plain_len = 0;
    err = bk_xhtml_to_text(book,bk_zip_name(book,zi,NULL),(const char *)raw,raw_len,&plain,&plain_len);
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

static void bk_progress_update(book_progress_set_t *set, const char *path,
                               unsigned chapter, unsigned page, uint32_t anchor)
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
    e.anchor = anchor;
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

void book_progress_update(book_progress_set_t *set, const char *path, unsigned chapter, unsigned page)
{
    bk_progress_update(set, path, chapter, page, BOOK_PROGRESS_NO_ANCHOR);
}

void book_progress_update_anchor(book_progress_set_t *set, const char *path, unsigned chapter,
                                 unsigned page, uint32_t anchor)
{
    bk_progress_update(set, path, chapter, page, anchor);
}

static bool bk_parse_uint_field(const char *s, size_t n, unsigned *out)
{
    if (!n || n > 10) {
        return false;
    }
    unsigned v = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
        unsigned digit = (unsigned)(s[i] - '0');
        if (v > (UINT_MAX - digit) / 10u) {
            return false;
        }
        v = v * 10u + digit;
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
    int version = 0;
    if (strcmp(line, "#BOOK_PROGRESS 1") == 0) {
        version = 1;
    } else if (strcmp(line, "#BOOK_PROGRESS 2") == 0) {
        version = 2;
    } else {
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
        if (!tab1 || !tab2) {
            continue;
        }
        char *tab3 = strchr(tab2 + 1, '\t');
        if (version == 1) {
            if (tab3) {
                continue;
            }
        } else if (!tab3 || strchr(tab3 + 1, '\t')) {
            continue;
        }
        size_t path_len = (size_t)(tab1 - line);
        if (!path_len || path_len >= BOOK_PATH_MAX) {
            continue;
        }
        unsigned chapter = 0, page = 0, anchor_u = 0;
        size_t page_len = tab3 ? (size_t)(tab3 - (tab2 + 1)) : strlen(tab2 + 1);
        if (!bk_parse_uint_field(tab1 + 1, (size_t)(tab2 - tab1 - 1), &chapter) ||
            !bk_parse_uint_field(tab2 + 1, page_len, &page) ||
            chapter >= BOOK_MAX_CHAPTERS) {
            continue;
        }
        uint32_t anchor = BOOK_PROGRESS_NO_ANCHOR;
        if (version == 2) {
            if (!bk_parse_uint_field(tab3 + 1, strlen(tab3 + 1), &anchor_u)) {
                continue;
            }
            anchor = (uint32_t)anchor_u;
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
        e->anchor = anchor;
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
    bool ok = fprintf(fp, "#BOOK_PROGRESS 2\n") >= 0;
    for (int i = 0; ok && i < set->count; i++) {
        const book_progress_entry_t *e = &set->entries[i];
        if (!bk_progress_path_ok(e->path)) {
            ok = false;
            break;
        }
        if (fprintf(fp, "%s\t%u\t%u\t%u\n", e->path, (unsigned)e->chapter,
                    (unsigned)e->page, (unsigned)e->anchor) < 0) {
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
