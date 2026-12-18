/*
 * TF 卡音乐播放模块（流式解码，PCM 环形缓冲 → 蓝牙 A2DP）
 *
 * 与旧 s31_bt_music 工程的区别：
 *   - 不使用 NAND 预解码缓存（省掉 8MB 写放大，切歌更快）
 *   - 不自己挂载 TF 卡（文件管理器已挂载 /sdcard）
 *   - 增加播放进度 / 结束标志，供歌词同步和自动下一首使用
 */

#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MUSIC_PATH_MAX    320

#define MUSIC_FMT_MP3     0
#define MUSIC_FMT_WAV     1
#define MUSIC_FMT_FLAC    2

typedef struct {
    char path[MUSIC_PATH_MAX];
    uint32_t size;
    uint8_t fmt;
} music_file_t;

/** 初始化：分配环形缓冲、启动解码任务，并扫描 TF 卡 */
esp_err_t music_player_init(void);

/** 重新扫描 /sdcard（递归）中的音频文件，返回数量 */
int music_player_scan(void);
bool music_player_scan_incomplete(void);

/** 列出已扫描到的音频文件 */
int music_player_list(music_file_t *out, int max);

/** 直接访问内部文件列表（PSRAM，勿修改），返回数量 */
const music_file_t *music_player_files(int *count);

/** 播放指定路径 */
esp_err_t music_player_play(const char *path);

/** 从指定位置开始播放（毫秒，解码时跳过前面的 PCM） */
esp_err_t music_player_play_from(const char *path, uint32_t start_ms);

/** 当前曲目跳转到指定位置（毫秒）；MP3/WAV 按文件偏移定位，FLAC 退化为解码跳过 */
esp_err_t music_player_seek(uint32_t ms);

/** 音量 0-100（软件增益，A2DP 输出时应用） */
void music_player_set_volume(int percent);
int music_player_get_volume(void);

void music_player_set_pause(bool pause);
bool music_player_is_paused(void);

const char *music_player_current(void);

/** 当前播放位置（毫秒） */
uint32_t music_player_position_ms(void);

/** 总时长（毫秒），0 表示未知 */
uint32_t music_player_duration_ms(void);

/** 由外部写入更精确的总时长（如 ID3 TLEN） */
void music_player_set_duration_ms(uint32_t ms);

/** 当前曲目是否已经播放完毕 */
bool music_player_finished(void);

/** 取 PCM 数据（供 A2DP 数据回调调用） */
int32_t music_player_read(uint8_t *buf, int32_t len);

/** 当前解码输出参数（固定 44100Hz 立体声） */
void music_player_get_format(uint32_t *sample_rate, uint8_t *channels);

/* ---- 供视频播放器等外部源共用 A2DP 输出缓冲 ---- */

/** 停止播放/推流并清空 A2DP 输出缓冲 */
void music_player_stop(void);

/** 开始外部 PCM 推流（停止当前歌曲播放、清空缓冲） */
void music_player_begin_stream(void);

/** 结束外部 PCM 推流 */
void music_player_end_stream(void);

/** 推入 PCM（16bit，任意采样率/声道，内部转 44.1k 立体声）。返回 false 表示流已结束 */
bool music_player_push_pcm(const int16_t *pcm, size_t frames, uint32_t rate, uint8_t channels);

/** 当前 A2DP 输出缓冲中未播放的字节数（44.1k 立体声 16bit） */
uint32_t music_player_buffer_bytes(void);

#ifdef __cplusplus
}
#endif
