/*
 * 音乐元数据：ID3v2（标题/歌手/专辑/封面）、LRC 歌词解析
 */

#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MUSIC_COVER_NONE  0
#define MUSIC_COVER_JPEG  1
#define MUSIC_COVER_PNG   2

typedef struct {
    char title[128];
    char artist[128];
    char album[128];
    uint32_t duration_ms;      /* 0 = 未知 */
    uint8_t *cover;            /* 图片数据（malloc 在 PSRAM/堆上） */
    size_t cover_len;
    uint8_t cover_type;        /* MUSIC_COVER_* */
} music_meta_t;

/** 加载歌曲元数据（ID3v2 标签，无封面时尝试同目录 cover/folder/同名图片） */
void music_meta_load(const char *audio_path, music_meta_t *out);

/** 释放元数据里的封面缓冲 */
void music_meta_free(music_meta_t *m);

typedef struct {
    uint32_t time_ms;
    char *text;
} lrc_line_t;

typedef struct {
    lrc_line_t *lines;
    int count;
    bool timed;                /* 是否有时间戳（LRC 可同步） */
    char *buf;                 /* 文本存储 */
} music_lyrics_t;

/** 加载同目录同名歌词文件（.lrc），返回是否成功 */
bool music_lyrics_load(const char *audio_path, music_lyrics_t *out);

/** 释放歌词 */
void music_lyrics_free(music_lyrics_t *l);

/** 查找当前时间对应的歌词行下标（最后一个 time_ms <= ms），无则 -1 */
int music_lyrics_line_at(const music_lyrics_t *l, uint32_t ms);

#ifdef __cplusplus
}
#endif
