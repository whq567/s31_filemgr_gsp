#include "book_core.h"

#include <assert.h>
#include <errno.h>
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

#define ZW_MAX 32
#define ZW_NAME_MAX 160

typedef struct {
    char name[ZW_NAME_MAX];
    uint16_t flags;
    uint16_t method;
    uint32_t crc;
    uint32_t csize;
    uint32_t usize;
    uint32_t offset;
} zw_entry_t;

typedef struct {
    FILE *fp;
    zw_entry_t entries[ZW_MAX];
    int count;
} zw_t;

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
    if (zw->count >= ZW_MAX) {
        return false;
    }
    size_t nlen = strlen(name);
    if (!nlen || nlen >= ZW_NAME_MAX) {
        return false;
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
    zw_entry_t *e = &zw->entries[zw->count++];
    memset(e, 0, sizeof(*e));
    memcpy(e->name, name, nlen + 1);
    e->flags = flags;
    e->method = method;
    e->crc = crc;
    e->csize = (uint32_t)csize;
    e->usize = (uint32_t)len;
    e->offset = (uint32_t)off;
    return true;
}

static bool zw_finish(zw_t *zw)
{
    long cd_off = ftell(zw->fp);
    if (cd_off < 0) {
        fclose(zw->fp);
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
            fclose(zw->fp);
            return false;
        }
    }
    long cd_end = ftell(zw->fp);
    if (cd_end < cd_off) {
        fclose(zw->fp);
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
        fclose(zw->fp);
        return false;
    }
    return fclose(zw->fp) == 0;
}

static bool build_epub(const char *path, const fixture_t *f)
{
    static const char ch1[] =
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<!DOCTYPE html>\n"
        "<html xmlns=\"http://www.w3.org/1999/xhtml\">"
        "<head><title>隐藏标题</title><style>.hide{color:red}</style></head>"
        "<body><h1>第一章</h1>"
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
        "<item id=\"c2\" href=\"%s\" media-type=\"application/xhtml+xml\"/>"
        "<item id=\"c1\" href=\"%s\" media-type=\"application/xhtml+xml\"/>"
        "<item id=\"nav\" href=\"nav.xhtml\" media-type=\"application/xhtml+xml\" properties=\"nav\"/>"
        "<item id=\"css\" href=\"style.css\" media-type=\"text/css\"/>"
        "%s"
        "</manifest>"
        "<spine>%s</spine></package>",
        f->version ? f->version : "3.0",
        strcmp(f->version ? f->version : "3.0", "2.0") == 0 ? "" :
            "<meta property=\"dcterms:modified\">2026-01-01T00:00:00Z</meta>",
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
        if (!zw_finish(&zw)) {
            ok = false;
        }
    }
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
    char *text = NULL;
    size_t len = 0;
    assert(book_read_chapter(book, 0, &text, &len) == BOOK_OK);
    assert(text && len == strlen(text));
    expect_substring(text, "第一章");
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
    book_progress_update(a, "/sdcard/one.epub", 2, 33);
    assert(a->count == 2);
    assert(strcmp(a->entries[0].path, "/sdcard/one.epub") == 0);
    assert(book_progress_save(path, a) == BOOK_OK);
    book_progress_clear(b);
    assert(book_progress_load(path, b) == BOOK_OK);
    e = book_progress_find(b, "/sdcard/one.epub");
    assert(e && e->chapter == 2 && e->page == 33);
    free(a);
    free(b);
}

int main(void)
{
    make_dirs();
    test_valid_epubs();
    test_txt();
    test_errors();
    test_shelf();
    test_progress();
    puts("book core EPUB/TXT/shelf/progress tests OK");
    return 0;
}
