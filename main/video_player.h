/*
 * 视频播放器（MJPEG AVI + PCM/MP3 音频 → 蓝牙 A2DP 输出）
 *
 * 视频：MJPEG（S31 硬件 JPEG 解码）→ 最近邻缩放到主题指定的视频显示区
 * 音频：AVI 内 PCM（16bit）或 MP3 → 推入 music_player 的 A2DP 共享环形缓冲
 * 限制：可设定最大源分辨率（240P/360P/480P/720P），超过则拒绝播放
 */

#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Read the existing chip sensor. Returns -100 when unavailable. */
float video_chip_temperature(void);
#define VIDEO_PATH_MAX    320

/* 默认显示区尺寸；主题可在播放前通过 video_player_set_view_size() 覆盖 */
#define VIDEO_AREA_W      460
#define VIDEO_AREA_H      340

typedef struct {
    char path[VIDEO_PATH_MAX];
    uint32_t size;
    uint32_t stamp;
    uint16_t parts;
} video_file_t;

typedef struct {
    uint32_t width;
    uint32_t height;
    uint32_t fps_x100;
    uint32_t duration_ms;
    uint32_t audio_rate;
    uint16_t audio_channels;
    uint16_t audio_bits;
    uint16_t audio_format;    /* 1=PCM 0x55=MP3 */
    bool has_audio;
} video_info_t;

/** 初始化并扫描 TF 卡视频文件 */
void video_player_init(void);

/** 重新扫描 .avi 文件 */
int video_player_scan(void);
bool video_player_scan_incomplete(void);
void video_file_title(const video_file_t *file, char title[VIDEO_PATH_MAX]);

/** 获取已扫描列表（PSRAM） */
const video_file_t *video_player_files(int *count);

/**
 * 开始播放
 * @param max_height 最大允许的源分辨率高度（240/360/480/720）
 * @param info      可选，输出视频信息
 */
esp_err_t video_player_play_from(const char *path, uint32_t max_height, video_info_t *info, uint32_t ms);
esp_err_t video_player_play(const char *path, uint32_t max_height, video_info_t *info);

void video_player_stop(void);
void video_player_set_pause(bool pause);

/** 设置视频画面区尺寸（主题布局，1..460）；应在首次播放前调用。
 *  帧缓冲会按新尺寸在下次播放时按需分配/扩容。 */
void video_player_set_view_size(uint32_t w, uint32_t h);

/** 离开视频页后释放三块帧缓冲；下次播放时自动重新分配 */
void video_player_release_frame_buffers(void);

/** 跳转到指定位置（毫秒）继续播放：MP4 走 extractor seek；AVI 仅支持 1GB 内且带 idx1 索引 */
esp_err_t video_player_seek(uint32_t ms);

/** 画面模式：false=等比适应（可能留黑边），true=拉伸铺满 */
void video_player_set_stretch(bool stretch);
bool video_player_is_paused(void);
bool video_player_decoding(void);
bool video_player_is_mjpeg(void);
bool video_player_mp4_behind(void);
bool video_player_finished(void);

const char *video_player_error(void);

uint32_t video_player_position_ms(void);
uint32_t video_player_duration_ms(void);

/**
 * 获取最新一帧（由 UI 定时器调用）
 * 返回 true 表示有新帧；data/w/h 为 RGB565（LVGL 字节序）缓冲
 */
bool video_player_poll_frame(const uint8_t **data, uint32_t *w, uint32_t *h, uint32_t *seq);

#ifdef __cplusplus
}
#endif
