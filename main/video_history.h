#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>

// 24 MRU records: 64-bit identity, position and duration (seconds) in hex.
// Internal settings format uses no paths or line separators.
#define VIDEO_HISTORY_COUNT 24
#define VIDEO_HISTORY_LENGTH (VIDEO_HISTORY_COUNT * 30 + 1)
typedef struct { uint64_t id; uint32_t pos, dur; } video_record_t;
typedef struct { video_record_t records[VIDEO_HISTORY_COUNT]; } video_history_t;

static inline uint64_t video_identity(const char *path, uint32_t size, uint32_t stamp, unsigned parts)
{
    uint64_t h = UINT64_C(14695981039346656037);
    for (; *path; ++path) h = (h ^ (uint8_t)*path) * UINT64_C(1099511628211);
    h = (h ^ size) * UINT64_C(1099511628211);
    h = (h ^ stamp) * UINT64_C(1099511628211);
    h ^= parts;
    return h ? h : 1;
}

static inline void history_decode(video_history_t *h, const char *s)
{
    memset(h, 0, sizeof(*h));
    size_t len = strlen(s);
    if (len % 30 || len >= VIDEO_HISTORY_LENGTH) return;
    int count = 0;
    for (; *s; s += 30) {
        uint64_t fields[3] = {0};
        for (int j=0; j<30; ++j) {
            unsigned n = (unsigned)(s[j]-'0');
            if (n > 9) {
                if (s[j] < 'a' || s[j] > 'f') return;
                n = s[j]-'a'+10;
            }
            unsigned k = j<16 ? 0 : j<23 ? 1 : 2;
            fields[k] = fields[k]*16 + n;
        }
        if (fields[0] && fields[1] && fields[1] < fields[2] && fields[2] <= UINT32_MAX/1000)
            h->records[count++] = (video_record_t){fields[0], (uint32_t)fields[1], (uint32_t)fields[2]};
    }
}

static inline void history_encode(const video_history_t *h, char *s)
{
    *s = 0;
    for (int i=0; i<VIDEO_HISTORY_COUNT && h->records[i].id; ++i) {
        video_record_t r = h->records[i];
        snprintf(s, 31, "%08x%08x%07x%07x", (unsigned)(r.id>>32), (unsigned)r.id,
                 (unsigned)r.pos & 0xfffffff, (unsigned)r.dur & 0xfffffff);
        s += 30;
    }
}

static inline int history_find(const video_history_t *h, uint64_t id)
{
    for (int i=0; i<VIDEO_HISTORY_COUNT; ++i)
        if (h->records[i].id == id) return i;
    return -1;
}

static inline bool history_update(video_history_t *h, uint64_t id, uint32_t ms, uint32_t duration)
{
    if (!id) return false;
    int i = history_find(h, id);
    video_record_t *r = h->records;
    uint32_t pos = ms/1000, dur = duration/1000;
    if (!pos || pos >= dur) {
        if (i < 0) return false;
        memmove(r+i, r+i+1, (VIDEO_HISTORY_COUNT-i-1)*sizeof(*r));
        r[VIDEO_HISTORY_COUNT-1] = (video_record_t){0};
        return true;
    }
    if (i == 0 && r->pos == pos && r->dur == dur) return false;
    if (i < 0) i = VIDEO_HISTORY_COUNT-1;
    memmove(r+1, r, i*sizeof(*r));
    r[0] = (video_record_t){id, pos, dur};
    return true;
}
