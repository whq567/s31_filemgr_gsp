/*
 * 音乐播放界面（封面 / 标题 / 歌词同步 / 进度 / 播放控制 / 播放列表）
 */

#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 创建音乐页（需在 LVGL 上下文、持有锁时调用） */
void music_ui_init(void);
int music_ui_rescan(void);

/** 显示音乐页 */
void music_ui_show(void);

/** 隐藏音乐页（播放继续） */
void music_ui_hide(void);

/** 停止音乐播放（视频播放器开始播放时调用，终止音乐所有任务） */
void music_ui_stop_playback(void);

/** 当前是否正在播放（供互斥判断） */
bool music_ui_is_active(void);

#ifdef __cplusplus
}
#endif
