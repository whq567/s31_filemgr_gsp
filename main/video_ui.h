/*
 * 视频播放界面（MJPEG AVI）
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/** 创建视频页（需在 LVGL 上下文、持有锁时调用） */
void video_ui_init(void);
int video_ui_rescan(void);

/** 显示视频页 */
void video_ui_show(void);

/** 隐藏视频页（会停止当前视频） */
void video_ui_hide(void);

/** 停止视频播放（音乐开始播放时调用，终止视频所有任务） */
void video_ui_stop_playback(void);

#ifdef __cplusplus
}
#endif
