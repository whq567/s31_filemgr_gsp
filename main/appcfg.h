/*
 * 共享设置持久化（保存到 /sdcard/config/settings.txt）
 *
 * 记录：亮度、音乐音量/循环模式、视频分辨率上限/画面模式、上次音乐播放记录等。
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/** 初始化：读取配置（含旧版 video.txt 迁移）并写入 settings.txt */
void appcfg_init(void);

int         appcfg_get_int(const char *key, int def);
const char *appcfg_get_str(const char *key, const char *def);

/** 设置并保存 */
void appcfg_set_int(const char *key, int value);
void appcfg_set_str(const char *key, const char *value);

/** 保存“上次音乐播放记录”（曲目路径 + 位置毫秒），一次写入 */
void appcfg_set_last_music(const char *path, int pos_ms);

/** 把当前所有配置打印到日志 */
void appcfg_log_all(void);

#ifdef __cplusplus
}
#endif
