#include "book_core.h"
#include "book_find.h"
static bool cancel_test(unsigned gen) { return gen==0; }

#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <zlib.h>

#ifdef _WIN32
#include <direct.h>
#define TEST_MKDIR(p) _mkdir(p)
#else
#define TEST_MKDIR(p) mkdir((p), 0777)
#endif

#define TEST_ROOT     "build/book_core_test_data"
#define TEST_BOOKS    TEST_ROOT "/Books"
#define TEST_SERIES   TEST_ROOT "/Books/Series"
#define TEST_SHELF    TEST_ROOT "/shelf"
#define TEST_SBOOKS   TEST_SHELF "/Books"
#define TEST_SSERIES  TEST_SHELF "/Books/Series"

typedef struct {
    char *name;
    uint16_t flags;
    uint16_t method;
    uint32_t crc;
    uint32_t csize;
    uint32_t usize;
    uint32_t offset;
} zw_entry_t;

typedef struct {
    FILE *fp;
    zw_entry_t *entries;
    int count;
    int cap;
} zw_t;

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} sb_t;

typedef struct {
    const char *version;
    bool stored;
    bool encryption_xml;
    bool corrupt_href;
    bool missing_ch2;
    bool invalid_utf8;
    bool huge_ch2;
    bool encrypted_flag;
    bool unsupported_method;
    bool no_spine;
    bool no_container;
    bool no_opf;
    bool linear_no;
} fixture_t;

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void make_dirs(void)
{
    (void)TEST_MKDIR("build");
    int r = TEST_MKDIR(TEST_ROOT);
    assert(r == 0 || errno == EEXIST);
    r = TEST_MKDIR(TEST_BOOKS);
    assert(r == 0 || errno == EEXIST);
    r = TEST_MKDIR(TEST_SERIES);
    assert(r == 0 || errno == EEXIST);
    r = TEST_MKDIR(TEST_SHELF);
    assert(r == 0 || errno == EEXIST);
    r = TEST_MKDIR(TEST_SBOOKS);
    assert(r == 0 || errno == EEXIST);
    r = TEST_MKDIR(TEST_SSERIES);
    assert(r == 0 || errno == EEXIST);
}

static void write_data(const char *path, const void *data, size_t len)
{
    FILE *fp = fopen(path, "wb");
    assert(fp);
    if (len) {
        assert(fwrite(data, 1, len, fp) == len);
    }
    assert(fclose(fp) == 0);
}

static void write_text(const char *path, const char *text)
{
    write_data(path, text, strlen(text));
}

static void copy_file(const char *src, const char *dst)
{
    FILE *in = fopen(src, "rb");
    assert(in);
    FILE *out = fopen(dst, "wb");
    assert(out);
    char buf[1024];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        assert(fwrite(buf, 1, n, out) == n);
    }
    assert(fclose(in) == 0);
    assert(fclose(out) == 0);
}

static void copy_prefix(const char *src, const char *dst, size_t bytes)
{
    FILE *in = fopen(src, "rb");
    assert(in);
    FILE *out = fopen(dst, "wb");
    assert(out);
    uint8_t buf[64];
    size_t left = bytes;
    while (left) {
        size_t want = left < sizeof(buf) ? left : sizeof(buf);
        size_t n = fread(buf, 1, want, in);
        assert(n == want);
        assert(fwrite(buf, 1, n, out) == n);
        left -= n;
    }
    assert(fclose(in) == 0);
    assert(fclose(out) == 0);
}

static void sb_init(sb_t *sb)
{
    memset(sb, 0, sizeof(*sb));
}

static void sb_free(sb_t *sb)
{
    free(sb->data);
    memset(sb, 0, sizeof(*sb));
}

static void sb_reserve(sb_t *sb, size_t extra)
{
    if (sb->len + extra + 1 <= sb->cap) {
        return;
    }
    size_t cap = sb->cap ? sb->cap : 256;
    while (cap < sb->len + extra + 1) {
        cap *= 2;
    }
    char *p = realloc(sb->data, cap);
    assert(p);
    sb->data = p;
    sb->cap = cap;
}

static void sb_appendn(sb_t *sb, const char *data, size_t n)
{
    sb_reserve(sb, n);
    memcpy(sb->data + sb->len, data, n);
    sb->len += n;
    sb->data[sb->len] = 0;
}

static void sb_append(sb_t *sb, const char *text)
{
    sb_appendn(sb, text, strlen(text));
}

static void sb_appendf(sb_t *sb, const char *fmt, ...)
{
    va_list ap;
    va_list ap_copy;
    va_start(ap, fmt);
    va_copy(ap_copy, ap);
    int need = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    assert(need >= 0);
    sb_reserve(sb, (size_t)need);
    vsnprintf(sb->data + sb->len, (size_t)need + 1, fmt, ap_copy);
    va_end(ap_copy);
    sb->len += (size_t)need;
}

static bool zw_open(zw_t *zw, const char *path)
{
    memset(zw, 0, sizeof(*zw));
    zw->fp = fopen(path, "wb");
    return zw->fp != NULL;
}

static uint8_t *raw_deflate(const uint8_t *src, size_t len, size_t *out_len)
{
    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8,
                     Z_DEFAULT_STRATEGY) != Z_OK) {
        return NULL;
    }
    uLong bound = deflateBound(&zs, (uLong)len);
    if (bound < 32) {
        bound = 32;
    }
    uint8_t *out = malloc((size_t)bound + 16);
    if (!out) {
        deflateEnd(&zs);
        return NULL;
    }
    zs.next_in = (Bytef *)src;
    zs.avail_in = (uInt)len;
    zs.next_out = (Bytef *)out;
    zs.avail_out = (uInt)((size_t)bound + 16);
    int rc = deflate(&zs, Z_FINISH);
    *out_len = (size_t)zs.total_out;
    deflateEnd(&zs);
    if (rc != Z_STREAM_END) {
        free(out);
        return NULL;
    }
    return out;
}

static bool zw_add(zw_t *zw, const char *name, const void *data, size_t len,
                   uint16_t method, uint16_t flags)
{
    if (!zw || !zw->fp || !name) {
        return false;
    }
    size_t nlen = strlen(name);
    if (!nlen || nlen > 0xFFFFu) {
        return false;
    }
    if (zw->count == zw->cap) {
        int newcap = zw->cap ? zw->cap * 2 : 16;
        zw_entry_t *grown = realloc(zw->entries, (size_t)newcap * sizeof(*grown));
        if (!grown) {
            return false;
        }
        zw->entries = grown;
        zw->cap = newcap;
    }
    uint32_t crc = (uint32_t)crc32(0L, (const Bytef *)data, (uInt)len);
    uint8_t *comp = NULL;
    size_t csize = len;
    if (method == 8) {
        comp = raw_deflate((const uint8_t *)data, len, &csize);
        if (!comp) {
            return false;
        }
        data = comp;
    }
    long off = ftell(zw->fp);
    if (off < 0) {
        free(comp);
        return false;
    }
    uint8_t h[30];
    memset(h, 0, sizeof(h));
    put32(h, 0x04034b50u);
    put16(h + 4, 20);
    put16(h + 6, flags);
    put16(h + 8, method);
    put16(h + 10, 0);
    put16(h + 12, 0);
    put32(h + 14, crc);
    put32(h + 18, (uint32_t)csize);
    put32(h + 22, (uint32_t)len);
    put16(h + 26, (uint16_t)nlen);
    put16(h + 28, 0);
    if (fwrite(h, 1, sizeof(h), zw->fp) != sizeof(h) ||
        fwrite(name, 1, nlen, zw->fp) != nlen ||
        fwrite(data, 1, csize, zw->fp) != csize) {
        free(comp);
        return false;
    }
    free(comp);
    char *name_copy = malloc(nlen + 1);
    if (!name_copy) {
        return false;
    }
    memcpy(name_copy, name, nlen + 1);
    zw_entry_t *e = &zw->entries[zw->count++];
    memset(e, 0, sizeof(*e));
    e->name = name_copy;
    e->flags = flags;
    e->method = method;
    e->crc = crc;
    e->csize = (uint32_t)csize;
    e->usize = (uint32_t)len;
    e->offset = (uint32_t)off;
    return true;
}

static void zw_abort(zw_t *zw)
{
    if (!zw) {
        return;
    }
    if (zw->fp) {
        fclose(zw->fp);
        zw->fp = NULL;
    }
    for (int i = 0; i < zw->count; i++) {
        free(zw->entries[i].name);
    }
    free(zw->entries);
    zw->entries = NULL;
    zw->count = 0;
    zw->cap = 0;
}

static void zw_release(zw_t *zw)
{
    if (!zw) {
        return;
    }
    for (int i = 0; i < zw->count; i++) {
        free(zw->entries[i].name);
    }
    free(zw->entries);
    zw->entries = NULL;
    zw->count = 0;
    zw->cap = 0;
}

static bool zw_finish(zw_t *zw)
{
    if (!zw || !zw->fp || zw->count > 0xFFFF) {
        zw_abort(zw);
        return false;
    }
    long cd_off = ftell(zw->fp);
    if (cd_off < 0) {
        zw_abort(zw);
        return false;
    }
    for (int i = 0; i < zw->count; i++) {
        const zw_entry_t *e = &zw->entries[i];
        size_t nlen = strlen(e->name);
        uint8_t h[46];
        memset(h, 0, sizeof(h));
        put32(h, 0x02014b50u);
        put16(h + 4, 20);
        put16(h + 6, 20);
        put16(h + 8, e->flags);
        put16(h + 10, e->method);
        put16(h + 12, 0);
        put16(h + 14, 0);
        put32(h + 16, e->crc);
        put32(h + 20, e->csize);
        put32(h + 24, e->usize);
        put16(h + 28, (uint16_t)nlen);
        put16(h + 30, 0);
        put16(h + 32, 0);
        put16(h + 34, 0);
        put16(h + 36, 0);
        put32(h + 38, 0);
        put32(h + 42, e->offset);
        if (fwrite(h, 1, sizeof(h), zw->fp) != sizeof(h) ||
            fwrite(e->name, 1, nlen, zw->fp) != nlen) {
            zw_abort(zw);
            return false;
        }
    }
    long cd_end = ftell(zw->fp);
    if (cd_end < cd_off) {
        zw_abort(zw);
        return false;
    }
    uint32_t cd_size = (uint32_t)(cd_end - cd_off);
    uint8_t eocd[22];
    memset(eocd, 0, sizeof(eocd));
    put32(eocd, 0x06054b50u);
    put16(eocd + 4, 0);
    put16(eocd + 6, 0);
    put16(eocd + 8, (uint16_t)zw->count);
    put16(eocd + 10, (uint16_t)zw->count);
    put32(eocd + 12, cd_size);
    put32(eocd + 16, (uint32_t)cd_off);
    put16(eocd + 20, 0);
    if (fwrite(eocd, 1, sizeof(eocd), zw->fp) != sizeof(eocd)) {
        zw_abort(zw);
        return false;
    }
    bool ok = fclose(zw->fp) == 0;
    zw->fp = NULL;
    zw_release(zw);
    return ok;
}

static bool build_epub(const char *path, const fixture_t *f)
{
    static const char ch1[] =
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<!DOCTYPE html>\n"
        "<html xmlns=\"http://www.w3.org/1999/xhtml\">"
        "<head><title>隐藏标题</title><style>.hide{color:red}</style></head>"
        "<body><h1>第一章</h1>"
        "<img src=\"../front.jpg\"/><svg><image xlink:href=\"../front.jpg\"/></svg>"
        "<img src=\"https://example.invalid/missing.jpg\" alt=\"网络图片\"/>"
        "<p>中文&amp;实体&nbsp;测试&lt;一&gt;&quot;引号&quot;</p>"
        "<p>第二段：&#x4E2D;&#25991;，&#20070;。</p>"
        "</body></html>";
    static const char ch2[] =
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<html xmlns=\"http://www.w3.org/1999/xhtml\">"
        "<head><title>第二章标题</title></head>"
        "<body><p>第二章：山高水长。</p><p>尾句。</p></body></html>";
    static const char skip[] =
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<html xmlns=\"http://www.w3.org/1999/xhtml\"><body><p>不该出现。</p></body></html>";
    static const char container[] =
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">"
        "<rootfiles><rootfile full-path=\"OEBPS/content.opf\" "
        "media-type=\"application/oebps-package+xml\"/></rootfiles></container>";
    static const char encrypt_xml[] =
        "<?xml version=\"1.0\"?><encryption "
        "xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\"/>";
    char opf[4096];
    const char *c1_href = f->corrupt_href ? "../../outside.xhtml" : "text/../text/ch1.xhtml";
    const char *c2_href = "text/more/./ch2.xhtml";
    int n = snprintf(opf, sizeof(opf),
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"%s\" unique-identifier=\"uid\">"
        "<metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\">"
        "<dc:identifier id=\"uid\">urn:uuid:book-core-test</dc:identifier>"
        "<dc:title>电脑测试图书</dc:title>%s</metadata>"
        "<manifest>"
        "<item id=\"front\" href=\"front.jpg\" media-type=\"image/jpeg\" %s/>"
        "<item id=\"c2\" href=\"%s\" media-type=\"application/xhtml+xml\"/>"
        "<item id=\"c1\" href=\"%s\" media-type=\"application/xhtml+xml\"/>"
        "<item id=\"nav\" href=\"nav.xhtml\" media-type=\"application/xhtml+xml\" properties=\"nav\"/>"
        "<item id=\"css\" href=\"style.css\" media-type=\"text/css\"/>"
        "%s"
        "</manifest>"
        "<spine>%s</spine></package>",
        f->version ? f->version : "3.0",
        strcmp(f->version ? f->version : "3.0", "2.0") == 0 ? "<meta name=\"cover\" content=\"front\"/>" :
            "<meta property=\"dcterms:modified\">2026-01-01T00:00:00Z</meta>",
        f->version && !strcmp(f->version,"2.0") ? "" : "properties=\"cover-image\"",
        c2_href, c1_href,
        f->linear_no ? "<item id=\"skip\" href=\"text/skip1.xhtml\" media-type=\"application/xhtml+xml\"/>" : "",
        f->no_spine ? "" :
            (f->linear_no
                 ? "<itemref idref=\"c1\"/><itemref idref=\"c2\"/><itemref idref=\"skip\" linear=\"no\"/>"
                 : "<itemref idref=\"c1\"/><itemref idref=\"c2\"/>"));
    assert(n > 0 && (size_t)n < sizeof(opf));
    static const char nav[] =
        "<?xml version=\"1.0\" encoding=\"utf-8\"?><html xmlns=\"http://www.w3.org/1999/xhtml\">"
        "<body><nav><ol><li>目录</li></ol></nav></body></html>";
    static const char css[] = ".hide{color:red}";

    zw_t zw;
    if (!zw_open(&zw, path)) {
        return false;
    }
    uint16_t def = f->stored ? 0 : 8;
    uint16_t flags = 0x0800;
    bool ok = zw_add(&zw, "mimetype", "application/epub+zip", 20, 0, flags);
    if (ok && !f->no_container) {
        ok = zw_add(&zw, "META-INF/container.xml", container, strlen(container), def, flags);
    }
    if (ok && f->encryption_xml) {
        ok = zw_add(&zw, "META-INF/encryption.xml", encrypt_xml, strlen(encrypt_xml), def, flags);
    }
    if (ok && !f->no_opf) {
        ok = zw_add(&zw, "OEBPS/content.opf", opf, strlen(opf), def, flags);
    }
    if(ok) ok=zw_add(&zw,"OEBPS/front.jpg","TESTJPEG",8,def,flags);
    if (ok) {
        ok = zw_add(&zw, "OEBPS/nav.xhtml", nav, strlen(nav), def, flags);
    }
    if (ok) {
        ok = zw_add(&zw, "OEBPS/style.css", css, strlen(css), def, flags);
    }
    if (ok && f->linear_no) {
        ok = zw_add(&zw, "OEBPS/text/skip1.xhtml", skip, strlen(skip), def, flags);
    }
    if (ok) {
        uint8_t bad[] = {0xFF, 0xFE, '<', 'x', '>', '\n'};
        uint16_t c1_flags = (uint16_t)(flags | (f->encrypted_flag ? 1u : 0u));
        ok = zw_add(&zw, "OEBPS/text/ch1.xhtml", ch1, strlen(ch1), def, c1_flags);
        if (ok && !f->missing_ch2) {
            if (f->invalid_utf8) {
                ok = zw_add(&zw, "OEBPS/text/more/ch2.xhtml", bad, sizeof(bad), def, flags);
            } else if (f->huge_ch2) {
                size_t huge_len = BOOK_MAX_CHAPTER_BYTES + 1u;
                char *huge = malloc(huge_len);
                if (!huge) {
                    ok = false;
                } else {
                    memset(huge, 'A', huge_len);
                    ok = zw_add(&zw, "OEBPS/text/more/ch2.xhtml", huge, huge_len, def, flags);
                    free(huge);
                }
            } else {
                ok = zw_add(&zw, "OEBPS/text/more/ch2.xhtml", ch2, strlen(ch2), def, flags);
            }
        }
    }
    if (ok && f->unsupported_method) {
        static const uint8_t blob[] = {1, 2, 3, 4};
        ok = zw_add(&zw, "OEBPS/blob.bin", blob, sizeof(blob), 12, flags);
    }
    if (zw.fp) {
        if (ok) {
            ok = zw_finish(&zw);
        } else {
            zw_abort(&zw);
        }
    }
    return ok;
}

#define BIG_CHAPTERS 6000
#define BIG_NO_TOC_TITLE 3000
#define BIG_NO_TITLE 4000

static bool build_big_epub(const char *path, bool use_ncx)
{
    static const char container[] =
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">"
        "<rootfiles><rootfile full-path=\"OEBPS/content.opf\" "
        "media-type=\"application/oebps-package+xml\"/></rootfiles></container>";
    static const char css[] = ".x{color:red}";
    sb_t opf;
    sb_t toc;
    sb_init(&opf);
    sb_init(&toc);
    sb_append(&opf,
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"");
    sb_append(&opf, use_ncx ? "2.0" : "3.0");
    sb_append(&opf,
        "\" unique-identifier=\"uid\">"
        "<metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\">"
        "<dc:identifier id=\"uid\">urn:uuid:big-book-test</dc:identifier>"
        "<dc:title>六千章测试图书</dc:title>");
    if (!use_ncx) {
        sb_append(&opf,
            "<meta property=\"dcterms:modified\">2026-01-01T00:00:00Z</meta>");
    }
    sb_append(&opf, "</metadata><manifest>");
    if (use_ncx) {
        sb_append(&opf,
            "<item id=\"ncx\" href=\"toc.ncx\" media-type=\"application/x-dtbncx+xml\"/>");
    } else {
        sb_append(&opf,
            "<item id=\"nav\" href=\"nav.xhtml\" media-type=\"application/xhtml+xml\" properties=\"nav\"/>");
    }
    sb_append(&opf, "<item id=\"css\" href=\"style.css\" media-type=\"text/css\"/>");
    for (int i = 0; i < BIG_CHAPTERS; i++) {
        sb_appendf(&opf,
            "<item id=\"c%05d\" href=\"text/ch_%05d.xhtml\" media-type=\"application/xhtml+xml\"/>\n",
            i, i);
    }
    sb_append(&opf, "</manifest><spine");
    if (use_ncx) {
        sb_append(&opf, " toc=\"ncx\"");
    }
    sb_append(&opf, ">");
    for (int i = 0; i < BIG_CHAPTERS; i++) {
        sb_appendf(&opf, "<itemref idref=\"c%05d\"/>\n", i);
    }
    sb_append(&opf, "</spine></package>");
    assert(opf.len > 512u * 1024u);

    if (use_ncx) {
        sb_append(&toc,
            "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
            "<ncx xmlns=\"http://www.daisy.org/z3986/2005/ncx/\" version=\"2005-1\">"
            "<head></head><docTitle><text>六千章测试图书</text></docTitle><navMap>\n");
        int order = 0;
        for (int i = 0; i < BIG_CHAPTERS; i++) {
            if (i == BIG_NO_TOC_TITLE || i == BIG_NO_TITLE) {
                continue;
            }
            order++;
            sb_appendf(&toc,
                "<navPoint id=\"n%05d\" playOrder=\"%d\"><navLabel><text>目录标题%05d</text></navLabel>"
                "<content src=\"text/ch_%05d.xhtml\"/></navPoint>\n",
                i, order, i, i);
        }
        sb_append(&toc, "</navMap></ncx>");
    } else {
        sb_append(&toc,
            "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
            "<html xmlns=\"http://www.w3.org/1999/xhtml\" "
            "xmlns:epub=\"http://www.idpf.org/2007/ops\">"
            "<head><title>目录</title></head><body>"
            "<nav epub:type=\"toc\"><ol>\n");
        for (int i = 0; i < BIG_CHAPTERS; i++) {
            if (i == BIG_NO_TOC_TITLE || i == BIG_NO_TITLE) {
                continue;
            }
            sb_appendf(&toc,
                "<li><a href=\"text/ch_%05d.xhtml\">目录标题%05d</a></li>\n", i, i);
        }
        sb_append(&toc, "</ol></nav></body></html>");
    }

    zw_t zw;
    if (!zw_open(&zw, path)) {
        sb_free(&opf);
        sb_free(&toc);
        return false;
    }
    uint16_t flags = 0x0800;
    bool ok = zw_add(&zw, "mimetype", "application/epub+zip", 20, 0, flags);
    if (ok) {
        ok = zw_add(&zw, "META-INF/container.xml", container, strlen(container), 8, flags);
    }
    if (ok) {
        ok = zw_add(&zw, "OEBPS/content.opf", opf.data, opf.len, 8, flags);
    }
    if (ok) {
        ok = zw_add(&zw, use_ncx ? "OEBPS/toc.ncx" : "OEBPS/nav.xhtml",
                    toc.data, toc.len, 8, flags);
    }
    if (ok) {
        ok = zw_add(&zw, "OEBPS/style.css", css, strlen(css), 8, flags);
    }
    for (int i = 0; ok && i < BIG_CHAPTERS; i++) {
        char name[64];
        char content[512];
        snprintf(name, sizeof(name), "OEBPS/text/ch_%05d.xhtml", i);
        int n;
        if (i == BIG_NO_TITLE) {
            n = snprintf(content, sizeof(content),
                "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                "<html xmlns=\"http://www.w3.org/1999/xhtml\"><head></head>"
                "<body><p>BODY_%05d</p></body></html>", i);
        } else {
            n = snprintf(content, sizeof(content),
                "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                "<html xmlns=\"http://www.w3.org/1999/xhtml\">"
                "<head><title>章题%05d</title></head>"
                "<body><h1>第%05d章</h1><p>BODY_%05d</p></body></html>", i, i, i);
        }
        assert(n > 0 && (size_t)n < sizeof(content));
        ok = zw_add(&zw, name, content, (size_t)n, 8, flags);
    }
    if (ok) {
        ok = zw_finish(&zw);
    } else {
        zw_abort(&zw);
    }
    sb_free(&opf);
    sb_free(&toc);
    return ok;
}

static bool build_long_path_epub(const char *path)
{
    static const char container[] =
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">"
        "<rootfiles><rootfile full-path=\"OEBPS/content.opf\" "
        "media-type=\"application/oebps-package+xml\"/></rootfiles></container>";
    sb_t rel;
    sb_t full;
    sb_t opf;
    sb_t chapter;
    sb_init(&rel);
    sb_init(&full);
    sb_init(&opf);
    sb_init(&chapter);
    sb_append(&chapter,
        "<?xml version=\"1.0\" encoding=\"utf-8\"?><html "
        "xmlns=\"http://www.w3.org/1999/xhtml\"><head><title>长路径标题</title></head>"
        "<body><p>");
    char chunk[1024];
    uint32_t seed = 0x12345678u;
    for (int block = 0; block < 256; block++) {
        for (size_t i = 0; i < sizeof(chunk); i++) {
            seed = seed * 1664525u + 1013904223u;
            chunk[i] = (char)('a' + ((seed >> 24) % 26u));
        }
        sb_appendn(&chapter, chunk, sizeof(chunk));
    }
    sb_append(&chapter, "</p><p>LONG_PATH_OK</p></body></html>");
    for (int i = 0; i < 20; i++) {
        sb_append(&rel, "very_long_directory_name/");
    }
    sb_append(&rel, "chapter.xhtml");
    sb_append(&full, "OEBPS/");
    sb_append(&full, rel.data);
    assert(full.len > BOOK_PATH_MAX);
    sb_append(&opf,
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"3.0\" "
        "unique-identifier=\"uid\"><metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\">"
        "<dc:identifier id=\"uid\">urn:uuid:long-path-test</dc:identifier>"
        "<dc:title>长路径测试</dc:title></metadata><manifest>");
    sb_appendf(&opf,
        "<item id=\"c1\" href=\"%s\" media-type=\"application/xhtml+xml\"/>",
        rel.data);
    sb_append(&opf, "</manifest><spine><itemref idref=\"c1\"/></spine></package>");
    zw_t zw;
    bool ok = zw_open(&zw, path);
    if (ok) {
        ok = zw_add(&zw, "mimetype", "application/epub+zip", 20, 0, 0x0800);
    }
    if (ok) {
        ok = zw_add(&zw, "META-INF/container.xml", container, strlen(container),
                    8, 0x0800);
    }
    if (ok) {
        ok = zw_add(&zw, "OEBPS/content.opf", opf.data, opf.len, 8, 0x0800);
    }
    if (ok) {
        ok = zw_add(&zw, full.data, chapter.data, chapter.len, 8, 0x0800);
    }
    if (ok) {
        ok = zw_finish(&zw);
    } else {
        zw_abort(&zw);
    }
    sb_free(&rel);
    sb_free(&full);
    sb_free(&opf);
    sb_free(&chapter);
    return ok;
}

static void expect_substring(const char *text, const char *needle)
{
    if (!strstr(text, needle)) {
        fprintf(stderr, "missing text: %s\n---\n%s\n---\n", needle, text);
        assert(0);
    }
}

static void check_valid_epub(const char *version, bool stored, const char *path)
{
    fixture_t f = {.version = version, .stored = stored, .linear_no = true};
    assert(build_epub(path, &f));
    book_t *book = NULL;
    assert(book_open(path, &book) == BOOK_OK);
    assert(book && book_chapter_count(book) == 2);
    uint8_t *cover=NULL;
    size_t bytes=0;
    assert(book_cover(book,&cover,&bytes)==BOOK_OK && bytes==8 && !memcmp(cover,"TESTJPEG",8));
    book_text_free((char*)cover);
    assert(book_extract_cover(path,&cover,&bytes)==BOOK_OK && bytes==8 && !memcmp(cover,"TESTJPEG",8));
    book_text_free((char*)cover);
    book_batch_t batch={0};
    book_find_batch(book,&batch,"中文",false,cancel_test,0,NULL);
    assert(!batch.count && !batch.chapter);
    book_find_batch(book,&batch,"中文",false,cancel_test,1,NULL);
    assert(batch.count>=2 && batch.hits[0].chapter==0);
    assert(batch.hits[1].offset>batch.hits[0].offset);
    char *text = NULL;
    size_t len = 0;
    assert(book_read_chapter(book, 0, &text, &len) == BOOK_OK);
    assert(text && len == strlen(text));
    expect_substring(text, "第一章");
    const char *marker=strchr(text,'\n');
    assert(marker);
    int zi=book_image_index(marker+1);
    assert(zi>=0 && marker[5]=='\n' && book_image_index(marker+6)==zi);
    expect_substring(text,"网络图片");
    assert(book_read_image(book,zi,&cover,&bytes)==BOOK_OK && bytes==8 && !memcmp(cover,"TESTJPEG",8));
    book_text_free((char*)cover);
    assert(book_read_image(book,-1,&cover,&bytes)==BOOK_ERR_ARG);
    assert(book_image_index("普通正文")==-1 && book_image_index("\xf3\xb0")==-1);
    expect_substring(text, "中文&实体");
    expect_substring(text, "\xC2\xA0");
    expect_substring(text, "测试<一>\"引号\"");
    expect_substring(text, "第二段：中文，书。");
    assert(strstr(text, "隐藏标题") == NULL);
    assert(strstr(text, "<p>") == NULL);
    assert(strstr(text, "&amp;") == NULL);
    assert(strstr(text, "不该出现") == NULL);
    const char *p1 = strstr(text, "第一章");
    const char *p2 = strstr(text, "第二段：");
    assert(p1 && p2 && p1 < p2);
    book_text_free(text);
    assert(book_read_chapter(book, 1, &text, &len) == BOOK_OK);
    expect_substring(text, "第二章：山高水长。");
    expect_substring(text, "尾句。");
    assert(strstr(text, "第二章标题") == NULL);
    assert(strstr(text, "不该出现") == NULL);
    book_text_free(text);
    char label[64];
    assert(book_chapter_label(book, 0, label, sizeof(label)));
    assert(strcmp(label, "隐藏标题") == 0);
    assert(book_chapter_label(book, 1, label, sizeof(label)));
    assert(strcmp(label, "第二章标题") == 0);
    assert(!book_chapter_label(book, 2, label, sizeof(label)));
    assert(book_read_chapter(book, 2, &text, &len) == BOOK_ERR_ARG);
    assert(book_read_chapter(book, -1, &text, &len) == BOOK_ERR_ARG);
    book_close(book);
}

static void test_valid_epubs(void)
{
    const char *versions[] = {"2.0", "3.0"};
    const char *names[] = {"epub2_deflate.epub", "epub2_stored.epub",
                           "epub3_deflate.epub", "epub3_stored.epub"};
    int k = 0;
    for (int v = 0; v < 2; v++) {
        for (int s = 0; s < 2; s++) {
            char path[256];
            snprintf(path, sizeof(path), TEST_ROOT "/%s", names[k++]);
            check_valid_epub(versions[v], s != 0, path);
        }
    }
}

static void test_txt(void)
{
    const char *many="甲a甲b甲c甲d甲e甲f";
    write_data(TEST_ROOT "/find.txt",many,strlen(many));
    book_t *txt=NULL;
    assert(book_open(TEST_ROOT "/find.txt",&txt)==BOOK_OK);
    book_batch_t r={0};
    book_find_batch(txt,&r,"甲",false,cancel_test,1,NULL);
    assert(r.count==5 && !r.chapter);
    r.count=0;
    book_find_batch(txt,&r,"甲",false,cancel_test,1,NULL);
    assert(r.count==1 && r.hits[0].offset==20 && r.chapter==1);
    book_close(txt);
    static const char bom_text[] = "\xEF\xBB\xBF" "第一行\r\n第二行\n";
    char path[256];
    snprintf(path, sizeof(path), TEST_ROOT "/bom_crlf.txt");
    write_data(path, bom_text, sizeof(bom_text) - 1);
    book_t *book = NULL;
    assert(book_open(path, &book) == BOOK_OK);
    assert(book && book_chapter_count(book) == 1);
    char *text = NULL;
    size_t len = 0;
    assert(book_read_chapter(book, 0, &text, &len) == BOOK_OK);
    const char *expected = "第一行\n第二行\n";
    assert(len == strlen(expected) && memcmp(text, expected, len) == 0);
    book_text_free(text);
    char label[64];
    assert(book_chapter_label(book, 0, label, sizeof(label)));
    assert(strcmp(label, "bom_crlf") == 0);
    assert(!book_chapter_label(book, 1, label, sizeof(label)));
    book_close(book);

    static const uint8_t bad[] = {'a', 0xFF, 'b'};
    snprintf(path, sizeof(path), TEST_ROOT "/bad.txt");
    write_data(path, bad, sizeof(bad));
    assert(book_open(path, &book) == BOOK_ERR_UTF8);
    assert(book == NULL);
}

static void expect_open_error(const char *path, book_err_t want)
{
    book_t *book = (book_t *)0x1;
    book_err_t got = book_open(path, &book);
    if (got != want) {
        fprintf(stderr, "open %s: got %d want %d (%s)\n", path, (int)got, (int)want,
                book_strerror(got));
    }
    assert(got == want);
    assert(book == NULL);
}

static void test_errors(void)
{
    char path[256];
    fixture_t f;

    memset(&f, 0, sizeof(f));
    f.version = "3.0";
    f.no_container = true;
    snprintf(path, sizeof(path), TEST_ROOT "/no_container.epub");
    assert(build_epub(path, &f));
    expect_open_error(path, BOOK_ERR_FORMAT);

    memset(&f, 0, sizeof(f));
    f.version = "3.0";
    f.no_opf = true;
    snprintf(path, sizeof(path), TEST_ROOT "/no_opf.epub");
    assert(build_epub(path, &f));
    expect_open_error(path, BOOK_ERR_FORMAT);

    memset(&f, 0, sizeof(f));
    f.version = "3.0";
    f.missing_ch2 = true;
    snprintf(path, sizeof(path), TEST_ROOT "/missing_chapter.epub");
    assert(build_epub(path, &f));
    expect_open_error(path, BOOK_ERR_FORMAT);

    memset(&f, 0, sizeof(f));
    f.version = "3.0";
    f.corrupt_href = true;
    snprintf(path, sizeof(path), TEST_ROOT "/bad_href.epub");
    assert(build_epub(path, &f));
    expect_open_error(path, BOOK_ERR_FORMAT);

    memset(&f, 0, sizeof(f));
    f.version = "3.0";
    f.encryption_xml = true;
    snprintf(path, sizeof(path), TEST_ROOT "/encrypted_xml.epub");
    assert(build_epub(path, &f));
    expect_open_error(path, BOOK_ERR_ENCRYPTED);

    memset(&f, 0, sizeof(f));
    f.version = "3.0";
    f.encrypted_flag = true;
    snprintf(path, sizeof(path), TEST_ROOT "/encrypted_flag.epub");
    assert(build_epub(path, &f));
    expect_open_error(path, BOOK_ERR_ENCRYPTED);

    memset(&f, 0, sizeof(f));
    f.version = "3.0";
    f.unsupported_method = true;
    snprintf(path, sizeof(path), TEST_ROOT "/bad_method.epub");
    assert(build_epub(path, &f));
    expect_open_error(path, BOOK_ERR_UNSUPPORTED);

    memset(&f, 0, sizeof(f));
    f.version = "3.0";
    f.no_spine = true;
    snprintf(path, sizeof(path), TEST_ROOT "/no_spine.epub");
    assert(build_epub(path, &f));
    expect_open_error(path, BOOK_ERR_NO_CHAPTERS);

    book_t *book = NULL;
    memset(&f, 0, sizeof(f));
    f.version = "3.0";
    f.invalid_utf8 = true;
    snprintf(path, sizeof(path), TEST_ROOT "/bad_chapter_utf8.epub");
    assert(build_epub(path, &f));
    assert(book_open(path, &book) == BOOK_OK);
    char *text = NULL;
    size_t len = 0;
    assert(book_read_chapter(book, 0, &text, &len) == BOOK_OK);
    book_text_free(text);
    assert(book_read_chapter(book, 1, &text, &len) == BOOK_ERR_UTF8);
    book_close(book);

    book = NULL;
    memset(&f, 0, sizeof(f));
    f.version = "3.0";
    f.huge_ch2 = true;
    snprintf(path, sizeof(path), TEST_ROOT "/huge_chapter.epub");
    assert(build_epub(path, &f));
    assert(book_open(path, &book) == BOOK_OK);
    text = NULL;
    assert(book_read_chapter(book, 1, &text, &len) == BOOK_ERR_TOO_LARGE);
    book_close(book);

    snprintf(path, sizeof(path), TEST_ROOT "/valid_for_truncate.epub");
    check_valid_epub("3.0", false, path);
    char trunc[256];
    snprintf(trunc, sizeof(trunc), TEST_ROOT "/truncated.epub");
    copy_prefix(path, trunc, 96);
    expect_open_error(trunc, BOOK_ERR_FORMAT);

    snprintf(path, sizeof(path), TEST_ROOT "/not_a_zip.epub");
    write_text(path, "this is not a zip");
    expect_open_error(path, BOOK_ERR_FORMAT);

    snprintf(path, sizeof(path), TEST_ROOT "/book.md");
    write_text(path, "# not a book");
    expect_open_error(path, BOOK_ERR_UNSUPPORTED);

    snprintf(path, sizeof(path), TEST_ROOT "/missing.epub");
    expect_open_error(path, BOOK_ERR_NOT_FOUND);
}

static bool shelf_has(const book_shelf_t *shelf, const char *suffix)
{
    for (int i = 0; i < shelf->count; i++) {
        size_t pl = strlen(shelf->paths[i]);
        size_t sl = strlen(suffix);
        if (pl >= sl && strcmp(shelf->paths[i] + pl - sl, suffix) == 0) {
            return true;
        }
    }
    return false;
}

static void test_shelf(void)
{
    char valid[256];
    snprintf(valid, sizeof(valid), TEST_ROOT "/valid_for_truncate.epub");
    copy_file(valid, TEST_SHELF "/root.epub");
    copy_file(valid, TEST_SBOOKS "/a.epub");

    write_text(TEST_SHELF "/root.txt", "根目录 UTF-8 文本\n");
    write_text(TEST_SHELF "/ignore.md", "not a book");
    write_text(TEST_SBOOKS "/b.TXT", "Books 目录 UTF-8 文本\n");
    static const uint8_t bad[] = {'a', 0xFF, 'b'};
    write_data(TEST_SBOOKS "/bad.txt", bad, sizeof(bad));
    write_text(TEST_SSERIES "/deep.epub", "extension-only shelf fixture");
    write_text(TEST_SSERIES "/ignore.json", "{}");
    write_text(TEST_SBOOKS "/.hidden.epub", "hidden");

    book_shelf_t *shelf = malloc(sizeof(*shelf));
    assert(shelf);
    assert(book_scan_shelf(TEST_SHELF, shelf) == BOOK_OK);
    assert(!shelf->incomplete);
    assert(shelf->count == 5);
    assert(shelf_has(shelf, "/root.epub"));
    assert(shelf_has(shelf, "/root.txt"));
    assert(shelf_has(shelf, "/Books/a.epub"));
    assert(shelf_has(shelf, "/Books/b.TXT"));
    assert(shelf_has(shelf, "/Books/Series/deep.epub"));
    assert(!shelf_has(shelf, "/ignore.md"));
    assert(!shelf_has(shelf, "/Books/bad.txt"));
    assert(!shelf_has(shelf, "/.hidden.epub"));
    assert(!shelf_has(shelf, "/Books/Series/ignore.json"));
    free(shelf);

    snprintf(valid, sizeof(valid), TEST_ROOT "/no_such_root");
    shelf = malloc(sizeof(*shelf));
    assert(shelf);
    assert(book_scan_shelf(valid, shelf) == BOOK_ERR_IO);
    assert(book_scan_shelf(NULL, shelf) == BOOK_ERR_ARG);
    free(shelf);
}

static void test_progress(void)
{
    book_progress_set_t *a = malloc(sizeof(*a));
    book_progress_set_t *b = malloc(sizeof(*b));
    assert(a && b);
    book_progress_clear(a);
    book_progress_clear(b);
    book_progress_update(a, "/sdcard/one.epub", 1, 20);
    book_progress_update(a, "/sdcard/two.txt", 0, 4);
    assert(a->count == 2);
    assert(book_progress_find(a, "/sdcard/one.epub") != NULL);
    assert(book_progress_find(a, "/sdcard/one.epub")->chapter == 1);
    char path[256];
    snprintf(path, sizeof(path), TEST_ROOT "/progress.txt");
    assert(book_progress_save(path, a) == BOOK_OK);
    assert(book_progress_load(path, b) == BOOK_OK);
    assert(b->count == 2);
    const book_progress_entry_t *e = book_progress_find(b, "/sdcard/two.txt");
    assert(e && e->chapter == 0 && e->page == 4);
    assert(e->anchor == BOOK_PROGRESS_NO_ANCHOR);
    book_progress_update(a, "/sdcard/one.epub", 2, 33);
    assert(a->count == 2);
    assert(strcmp(a->entries[0].path, "/sdcard/one.epub") == 0);
    assert(book_progress_save(path, a) == BOOK_OK);
    book_progress_clear(b);
    assert(book_progress_load(path, b) == BOOK_OK);
    e = book_progress_find(b, "/sdcard/one.epub");
    assert(e && e->chapter == 2 && e->page == 33);
    assert(e->anchor == BOOK_PROGRESS_NO_ANCHOR);

    book_progress_update_anchor(a, "/sdcard/one.epub", 3, 44, 12345u);
    assert(a->count == 2);
    assert(a->entries[0].anchor == 12345u);
    assert(book_progress_save(path, a) == BOOK_OK);
    book_progress_clear(b);
    assert(book_progress_load(path, b) == BOOK_OK);
    e = book_progress_find(b, "/sdcard/one.epub");
    assert(e && e->chapter == 3 && e->page == 44 && e->anchor == 12345u);
    book_progress_update_anchor(a, "/sdcard/two.txt", 0, 4, 0u);
    assert(a->entries[0].anchor == 0u);
    assert(book_progress_save(path, a) == BOOK_OK);
    book_progress_clear(b);
    assert(book_progress_load(path, b) == BOOK_OK);
    e = book_progress_find(b, "/sdcard/two.txt");
    assert(e && e->anchor == 0u);

    char legacy[256];
    snprintf(legacy, sizeof(legacy), TEST_ROOT "/progress_v1.txt");
    FILE *legacy_fp = fopen(legacy, "wb");
    assert(legacy_fp);
    assert(fputs("#BOOK_PROGRESS 1\n", legacy_fp) >= 0);
    assert(fputs("/sdcard/legacy.epub\t1\t20\n", legacy_fp) >= 0);
    assert(fclose(legacy_fp) == 0);
    book_progress_clear(b);
    assert(book_progress_load(legacy, b) == BOOK_OK);
    e = book_progress_find(b, "/sdcard/legacy.epub");
    assert(e && e->chapter == 1 && e->page == 20);
    assert(e->anchor == BOOK_PROGRESS_NO_ANCHOR);
    free(a);
    free(b);
}

static void expect_label(const book_t *book, int index, const char *want)
{
    char label[64];
    bool ok = book_chapter_label(book, index, label, sizeof(label));
    if (!ok || strcmp(label, want) != 0) {
        fprintf(stderr, "label %d: ok=%d got='%s' want='%s'\n",
                index, (int)ok, label, want);
        assert(0);
    }
}

static void check_big_chapter(book_t *book, int index)
{
    char *text = NULL;
    size_t len = 0;
    assert(book_read_chapter(book, index, &text, &len) == BOOK_OK);
    char needle[48];
    snprintf(needle, sizeof(needle), "BODY_%05d", index);
    expect_substring(text, needle);
    if (index == BIG_NO_TITLE) {
        snprintf(needle, sizeof(needle), "第%05d章", index);
        assert(strstr(text, needle) == NULL);
    } else {
        snprintf(needle, sizeof(needle), "第%05d章", index);
        expect_substring(text, needle);
    }
    book_text_free(text);
}

static void test_big_epub(const char *path, bool use_ncx)
{
    assert(build_big_epub(path, use_ncx));
    book_t *book = NULL;
    assert(book_open(path, &book) == BOOK_OK);
    assert(book && book_chapter_count(book) == BIG_CHAPTERS);

    expect_label(book, 0, "目录标题00000");
    expect_label(book, 1234, "目录标题01234");
    expect_label(book, BIG_NO_TOC_TITLE, "章题03000");
    expect_label(book, BIG_NO_TITLE, "ch_04000");
    expect_label(book, BIG_CHAPTERS - 1, "目录标题05999");
    atomic_int progress=0;
    book_batch_t found={0};
    book_find_batch(book,&found,"标题05999",true,cancel_test,1,&progress);
    assert(found.count==1 && found.hits[0].chapter==5999 && progress==6000);
    found=(book_batch_t){0};
    book_find_batch(book,&found,"body_05999",false,cancel_test,1,&progress);
    assert(found.count==1 && found.hits[0].chapter==5999 && progress==6000);

    char tiny[4];
    assert(book_chapter_label(book, 0, tiny, sizeof(tiny)));
    assert(strcmp(tiny, "目") == 0);
    char tmp[8];
    assert(!book_chapter_label(book, -1, tmp, sizeof(tmp)));
    assert(!book_chapter_label(book, BIG_CHAPTERS, tmp, sizeof(tmp)));
    assert(!book_chapter_label(book, 0, NULL, sizeof(tmp)));
    assert(!book_chapter_label(book, 0, tmp, 0));

    const int order[] = {0, BIG_CHAPTERS - 1, BIG_NO_TOC_TITLE, 1234,
                         BIG_NO_TITLE, BIG_CHAPTERS - 2, 0};
    for (size_t i = 0; i < sizeof(order) / sizeof(order[0]); i++) {
        check_big_chapter(book, order[i]);
    }

    book_progress_set_t *a = malloc(sizeof(*a));
    book_progress_set_t *b = malloc(sizeof(*b));
    assert(a && b);
    book_progress_clear(a);
    book_progress_clear(b);
    book_progress_update(a, path, BIG_CHAPTERS - 1, 4321);
    book_progress_update(a, "/sdcard/later.epub", 10000, 12);
    const book_progress_entry_t *e = book_progress_find(a, path);
    assert(e && e->chapter == BIG_CHAPTERS - 1 && e->page == 4321);
    e = book_progress_find(a, "/sdcard/later.epub");
    assert(e && e->chapter == 10000 && e->page == 12);
    char progress_path[256];
    snprintf(progress_path, sizeof(progress_path), TEST_ROOT "/progress_big.txt");
    assert(book_progress_save(progress_path, a) == BOOK_OK);
    assert(book_progress_load(progress_path, b) == BOOK_OK);
    assert(b->count == 2);
    e = book_progress_find(b, path);
    assert(e && e->chapter == BIG_CHAPTERS - 1 && e->page == 4321);
    assert(e->anchor == BOOK_PROGRESS_NO_ANCHOR);
    e = book_progress_find(b, "/sdcard/later.epub");
    assert(e && e->chapter == 10000 && e->page == 12);
    free(a);
    free(b);
    book_close(book);
}

static void test_long_path(void)
{
    char path[256];
    snprintf(path, sizeof(path), TEST_ROOT "/long_path.epub");
    assert(build_long_path_epub(path));
    book_t *book = NULL;
    assert(book_open(path, &book) == BOOK_OK);
    assert(book && book_chapter_count(book) == 1);
    char *text = NULL;
    size_t len = 0;
    assert(book_read_chapter(book, 0, &text, &len) == BOOK_OK);
    expect_substring(text, "LONG_PATH_OK");
    assert(len > 250000);
    book_text_free(text);
    char label[64];
    assert(book_chapter_label(book, 0, label, sizeof(label)));
    assert(strcmp(label, "长路径标题") == 0);
    book_close(book);
}

int main(void)
{
    make_dirs();
    test_valid_epubs();
    test_txt();
    test_errors();
    test_shelf();
    test_progress();
    test_big_epub(TEST_ROOT "/big_nav.epub", false);
    test_big_epub(TEST_ROOT "/big_ncx.epub", true);
    test_long_path();
    puts("book core EPUB/TXT/shelf/progress/big tests OK");
    return 0;
}
