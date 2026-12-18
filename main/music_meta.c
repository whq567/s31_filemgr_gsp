/*
 * 音乐元数据：ID3v2 标签（含 APIC 封面）+ LRC 歌词解析
 */

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <ctype.h>
#include <dirent.h>

#include "esp_log.h"
#include "esp_heap_caps.h"

#include "music_meta.h"

static const char *TAG = "music_meta";

static void *ps_malloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
    if (!p) {
        p = malloc(n);
    }
    return p;
}

static uint8_t *read_whole_file(const char *path, size_t max_len, size_t *out_len)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return NULL;
    }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0 || (size_t)sz > max_len) {
        fclose(fp);
        return NULL;
    }
    uint8_t *buf = ps_malloc((size_t)sz + 1);
    if (!buf) {
        fclose(fp);
        return NULL;
    }
    size_t n = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    buf[n] = 0;
    if (out_len) {
        *out_len = n;
    }
    return buf;
}

/* ---------------- 路径工具 ---------------- */
static void split_path(const char *path, char *dir, size_t dirlen, char *base, size_t baselen)
{
    const char *slash = strrchr(path, '/');
    const char *name = slash ? slash + 1 : path;
    if (dir && dirlen) {
        if (slash) {
            size_t n = (size_t)(slash - path);
            if (n >= dirlen) {
                n = dirlen - 1;
            }
            memcpy(dir, path, n);
            dir[n] = 0;
        } else {
            dir[0] = 0;
        }
    }
    if (base && baselen) {
        const char *dot = strrchr(name, '.');
        size_t n = dot ? (size_t)(dot - name) : strlen(name);
        if (n >= baselen) {
            n = baselen - 1;
        }
        memcpy(base, name, n);
        base[n] = 0;
    }
}

static bool file_exists(const char *path)
{
    FILE *fp = fopen(path, "rb");
    if (fp) {
        fclose(fp);
        return true;
    }
    return false;
}

/* 在 dir 下找 与 base 同名、扩展名为 ext（忽略大小写）的文件 */
static bool find_sibling(const char *dir, const char *base, const char *ext, char *out, size_t outlen)
{
    DIR *d = opendir(dir[0] ? dir : "/sdcard");
    if (!d) {
        return false;
    }
    struct dirent *ent;
    bool found = false;
    while ((ent = readdir(d)) != NULL) {
        const char *dot = strrchr(ent->d_name, '.');
        if (!dot) {
            continue;
        }
        if (strcasecmp(dot + 1, ext) != 0) {
            continue;
        }
        size_t namelen = (size_t)(dot - ent->d_name);
        if (namelen == strlen(base) && strncasecmp(ent->d_name, base, namelen) == 0) {
            snprintf(out, outlen, "%s/%s", dir, ent->d_name);
            found = true;
            break;
        }
    }
    closedir(d);
    return found;
}

/* ---------------- UTF-16 → UTF-8 ---------------- */
static void utf16_to_utf8(const uint8_t *in, size_t len, bool big_endian, char *out, size_t outsz)
{
    size_t o = 0;
    for (size_t i = 0; i + 1 < len && o + 4 < outsz; i += 2) {
        uint32_t cp;
        if (big_endian) {
            cp = ((uint32_t)in[i] << 8) | in[i + 1];
        } else {
            cp = (uint32_t)in[i] | ((uint32_t)in[i + 1] << 8);
        }
        if (cp == 0) {
            break;
        }
        /* 代理对 */
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 3 < len) {
            uint32_t lo;
            if (big_endian) {
                lo = ((uint32_t)in[i + 2] << 8) | in[i + 3];
            } else {
                lo = (uint32_t)in[i + 2] | ((uint32_t)in[i + 3] << 8);
            }
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                i += 2;
            }
        }
        if (cp < 0x80) {
            out[o++] = (char)cp;
        } else if (cp < 0x800) {
            out[o++] = (char)(0xC0 | (cp >> 6));
            out[o++] = (char)(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out[o++] = (char)(0xE0 | (cp >> 12));
            out[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            out[o++] = (char)(0x80 | (cp & 0x3F));
        } else {
            out[o++] = (char)(0xF0 | (cp >> 18));
            out[o++] = (char)(0x80 | ((cp >> 12) & 0x3F));
            out[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            out[o++] = (char)(0x80 | (cp & 0x3F));
        }
    }
    out[o] = 0;
}

/* 解析 ID3 文本帧内容（含 1 字节编码） */
static void decode_id3_text(const uint8_t *data, size_t len, char *out, size_t outsz)
{
    out[0] = 0;
    if (len < 1) {
        return;
    }
    uint8_t enc = data[0];
    const uint8_t *body = data + 1;
    size_t blen = len - 1;

    if (enc == 1 || enc == 2) {
        bool big_endian = (enc == 2);
        if (blen >= 2) {
            if (body[0] == 0xFF && body[1] == 0xFE) {
                big_endian = false;
                body += 2;
                blen -= 2;
            } else if (body[0] == 0xFE && body[1] == 0xFF) {
                big_endian = true;
                body += 2;
                blen -= 2;
            }
        }
        utf16_to_utf8(body, blen, big_endian, out, outsz);
    } else {
        size_t n = 0;
        while (n < blen && body[n] != 0 && n + 1 < outsz) {
            out[n] = (char)body[n];
            n++;
        }
        out[n] = 0;
    }
    /* 去掉尾部空白 */
    size_t l = strlen(out);
    while (l > 0 && (out[l - 1] == '\r' || out[l - 1] == '\n' || out[l - 1] == ' ')) {
        out[--l] = 0;
    }
}

static uint32_t syncsafe32(const uint8_t *p)
{
    return ((uint32_t)(p[0] & 0x7F) << 21) | ((uint32_t)(p[1] & 0x7F) << 14) |
           ((uint32_t)(p[2] & 0x7F) << 7) | (uint32_t)(p[3] & 0x7F);
}

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* ---------------- ID3v2 解析 ---------------- */
static bool parse_id3v2(const uint8_t *tag, size_t len, music_meta_t *out)
{
    if (len < 10 || memcmp(tag, "ID3", 3) != 0) {
        return false;
    }
    uint8_t ver = tag[3];
    uint8_t flags = tag[5];
    uint32_t tag_size = syncsafe32(tag + 6);
    if (tag_size + 10 > len) {
        tag_size = (uint32_t)(len - 10);
    }
    size_t pos = 10;
    if (flags & 0x40) {   /* 扩展头 */
        if (pos + 4 > len) {
            return true;
        }
        uint32_t ext = (ver >= 4) ? syncsafe32(tag + pos) : be32(tag + pos);
        pos += (ver >= 4) ? ext : ext + 4;
    }

    bool got_cover = false;
    while (pos + 10 <= 10 + tag_size) {
        const uint8_t *fh = tag + pos;
        if (fh[0] == 0) {
            break;   /* padding */
        }
        char id[5];
        memcpy(id, fh, 4);
        id[4] = 0;
        uint32_t fsize = (ver >= 4) ? syncsafe32(fh + 4) : be32(fh + 4);
        pos += 10;
        if (fsize == 0 || pos + fsize > len) {
            break;
        }
        const uint8_t *data = tag + pos;

        if (strcmp(id, "TIT2") == 0) {
            decode_id3_text(data, fsize, out->title, sizeof(out->title));
        } else if (strcmp(id, "TPE1") == 0) {
            decode_id3_text(data, fsize, out->artist, sizeof(out->artist));
        } else if (strcmp(id, "TALB") == 0) {
            decode_id3_text(data, fsize, out->album, sizeof(out->album));
        } else if (strcmp(id, "TLEN") == 0) {
            char tmp[32] = {0};
            decode_id3_text(data, fsize, tmp, sizeof(tmp));
            out->duration_ms = (uint32_t)strtoul(tmp, NULL, 10);
        } else if (strcmp(id, "APIC") == 0 && !got_cover && fsize > 10) {
            /* [enc][mime\0][type][desc\0][data] */
            size_t p = 0;
            uint8_t enc = data[p++];
            size_t mime_start = p;
            while (p < fsize && data[p] != 0) {
                p++;
            }
            size_t mime_len = p - mime_start;
            if (p < fsize) {
                p++;   /* 跳过 mime 结束符 */
            }
            if (p < fsize) {
                p++;   /* 图片类型 */
            }
            /* 描述（UTF-16 用 2 字节结束符） */
            if (enc == 1 || enc == 2) {
                while (p + 1 < fsize && !(data[p] == 0 && data[p + 1] == 0)) {
                    p += 2;
                }
                p += 2;
            } else {
                while (p < fsize && data[p] != 0) {
                    p++;
                }
                p += 1;
            }
            if (p < fsize) {
                size_t img_len = fsize - p;
                out->cover = ps_malloc(img_len);
                if (out->cover) {
                    memcpy(out->cover, data + p, img_len);
                    out->cover_len = img_len;
                    const char *m = (const char *)(data + mime_start);
                    if (mime_len >= 3 && strncasecmp(m, "png", 3) == 0) {
                        out->cover_type = MUSIC_COVER_PNG;
                    } else {
                        out->cover_type = MUSIC_COVER_JPEG;
                    }
                    got_cover = true;
                }
            }
        }
        pos += fsize;
    }
    return true;
}

static void try_folder_cover(const char *audio_path, music_meta_t *out)
{
    char dir[300], base[160], path[480];
    split_path(audio_path, dir, sizeof(dir), base, sizeof(base));

    static const char *cands[] = {"cover.jpg", "cover.png", "folder.jpg", "folder.png",
                                  "album.jpg", "album.png"};
    for (size_t i = 0; i < sizeof(cands) / sizeof(cands[0]); i++) {
        snprintf(path, sizeof(path), "%s/%s", dir, cands[i]);
        if (file_exists(path)) {
            size_t len = 0;
            uint8_t *buf = read_whole_file(path, 4 * 1024 * 1024, &len);
            if (buf) {
                out->cover = buf;
                out->cover_len = len;
                out->cover_type = (strcasestr(cands[i], ".png")) ? MUSIC_COVER_PNG : MUSIC_COVER_JPEG;
                return;
            }
        }
    }
    /* 同名图片 */
    const char *exts[] = {"jpg", "png"};
    for (size_t i = 0; i < 2; i++) {
        if (find_sibling(dir, base, exts[i], path, sizeof(path))) {
            size_t len = 0;
            uint8_t *buf = read_whole_file(path, 4 * 1024 * 1024, &len);
            if (buf) {
                out->cover = buf;
                out->cover_len = len;
                out->cover_type = (i == 1) ? MUSIC_COVER_PNG : MUSIC_COVER_JPEG;
                return;
            }
        }
    }
}

void music_meta_load(const char *audio_path, music_meta_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!audio_path) {
        return;
    }

    /* 只读 ID3 标签块（不能整文件读，MP3 通常 3~5MB） */
    FILE *fp = fopen(audio_path, "rb");
    if (fp) {
        uint8_t hdr[10];
        if (fread(hdr, 1, 10, fp) == 10 && memcmp(hdr, "ID3", 3) == 0) {
            uint32_t tag_size = syncsafe32(hdr + 6);
            if (tag_size >= 10 && tag_size <= 4 * 1024 * 1024) {
                uint8_t *buf = ps_malloc(tag_size + 10);
                if (buf) {
                    memcpy(buf, hdr, 10);
                    size_t got = fread(buf + 10, 1, tag_size, fp);
                    parse_id3v2(buf, got + 10, out);
                    free(buf);
                }
            }
        }
        fclose(fp);
    }

    /* 标题为空时用文件名 */
    if (out->title[0] == 0) {
        char dir[300];
        split_path(audio_path, dir, sizeof(dir), out->title, sizeof(out->title));
    }
    if (out->title[0] == 0) {
        snprintf(out->title, sizeof(out->title), "(未知曲目)");
    }

    if (out->cover == NULL) {
        try_folder_cover(audio_path, out);
    }
}

void music_meta_free(music_meta_t *m)
{
    if (m && m->cover) {
        free(m->cover);
        m->cover = NULL;
        m->cover_len = 0;
        m->cover_type = MUSIC_COVER_NONE;
    }
}

/* ---------------- LRC 歌词 ---------------- */
static uint32_t parse_time_tag(const char *p, const char **end)
{
    /* [mm:ss] 或 [mm:ss.xx] / [mm:ss.xxx] */
    if (*p != '[') {
        return 0;
    }
    const char *q = p + 1;
    uint32_t mm = 0, ss = 0, frac = 0;
    int digits = 0;
    while (*q >= '0' && *q <= '9' && digits < 3) {
        mm = mm * 10 + (uint32_t)(*q - '0');
        q++;
        digits++;
    }
    if (digits == 0 || *q != ':') {
        return 0;
    }
    q++;
    digits = 0;
    while (*q >= '0' && *q <= '9' && digits < 2) {
        ss = ss * 10 + (uint32_t)(*q - '0');
        q++;
        digits++;
    }
    if (digits == 0) {
        return 0;
    }
    uint32_t ms = 0;
    if (*q == '.') {
        q++;
        int fd = 0;
        uint32_t f = 0;
        while (*q >= '0' && *q <= '9' && fd < 3) {
            f = f * 10 + (uint32_t)(*q - '0');
            q++;
            fd++;
        }
        while (fd < 3) {
            f *= 10;
            fd++;
        }
        ms = f;
    }
    if (*q != ']') {
        return 0;
    }
    q++;
    if (end) {
        *end = q;
    }
    return (mm * 60 + ss) * 1000 + ms;
}

static int cmp_lrc_line(const void *a, const void *b)
{
    const lrc_line_t *la = (const lrc_line_t *)a;
    const lrc_line_t *lb = (const lrc_line_t *)b;
    if (la->time_ms < lb->time_ms) {
        return -1;
    }
    if (la->time_ms > lb->time_ms) {
        return 1;
    }
    return 0;
}

bool music_lyrics_load(const char *audio_path, music_lyrics_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!audio_path) {
        return false;
    }
    char dir[300], base[160], path[480];
    split_path(audio_path, dir, sizeof(dir), base, sizeof(base));

    if (!find_sibling(dir, base, "lrc", path, sizeof(path))) {
        return false;
    }
    size_t len = 0;
    uint8_t *buf = read_whole_file(path, 512 * 1024, &len);
    if (!buf) {
        return false;
    }

    lrc_line_t *lines = ps_malloc(sizeof(lrc_line_t) * 512);
    if (!lines) {
        free(buf);
        return false;
    }
    int count = 0;
    bool timed = false;

    char *p = (char *)buf;
    while (*p) {
        char *eol = strchr(p, '\n');
        if (eol) {
            *eol = 0;
        }
        size_t ll = strlen(p);
        if (ll > 0 && p[ll - 1] == '\r') {
            p[ll - 1] = 0;
        }
        if (ll > 0) {
            if (p[0] == '[') {
                const char *q = p;
                bool any_tag = false;
                while (*q == '[') {
                    const char *after = NULL;
                    uint32_t t = parse_time_tag(q, &after);
                    if (after) {
                        any_tag = true;
                        timed = true;
                        if (count < 512) {
                            lines[count].time_ms = t;
                            lines[count].text = (char *)(after);
                            count++;
                        }
                        q = after;
                    } else {
                        break;
                    }
                }
                if (!any_tag) {
                    /* 元信息标签如 [ar:xxx] 忽略 */
                }
            } else if (p[0] != 0) {
                if (count < 512) {
                    lines[count].time_ms = 0;
                    lines[count].text = p;
                    count++;
                }
            }
        }
        if (!eol) {
            break;
        }
        p = eol + 1;
    }

    if (count == 0) {
        free(lines);
        free(buf);
        return false;
    }
    if (timed) {
        qsort(lines, count, sizeof(lrc_line_t), cmp_lrc_line);
    }
    out->lines = lines;
    out->count = count;
    out->timed = timed;
    out->buf = (char *)buf;
    return true;
}

void music_lyrics_free(music_lyrics_t *l)
{
    if (!l) {
        return;
    }
    if (l->lines) {
        free(l->lines);
    }
    if (l->buf) {
        free(l->buf);
    }
    memset(l, 0, sizeof(*l));
}

int music_lyrics_line_at(const music_lyrics_t *l, uint32_t ms)
{
    if (!l || !l->lines || l->count <= 0 || !l->timed) {
        return -1;
    }
    int best = -1;
    for (int i = 0; i < l->count; i++) {
        if (l->lines[i].time_ms <= ms) {
            best = i;
        } else {
            break;
        }
    }
    return best;
}
