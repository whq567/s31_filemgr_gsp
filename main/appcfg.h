/*
 * 共享设置持久化（保存到 /sdcard/config/settings.txt）
 *
 * 记录手动亮度、自动亮度开关、音乐音量/循环模式、视频分辨率上限/画面模式/循环/历史、上次音乐播放记录等。
 *
 * 所有公开接口由 LVGL 线程调用。定时写卡由单个后台任务处理不可变快照，显式 flush 等待写入完成。
 * 写策略：设置接口做值去重并延迟合并写（约 1 秒防抖，连续修改最长约 5 秒落盘）；
 *         由 appcfg_poll() 周期推进，写失败时保留脏状态并按 2 秒起指数退避重试（上限 30 秒）。
 * 存储格式：带版本头和 CRC32 校验；同目录 .tmp 校验通过后原子替换，并保留 .bak 备份。
 *           兼容旧版无头 settings.txt、music_volume 别名和旧 video.txt。
 *           主文件缺失/损坏时优先恢复合法的 .tmp，其次 .bak；遇到更高版本文件只读保护、绝不覆盖。
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * 初始化：读取并校验 settings.txt（含旧版格式升级、video.txt 迁移与损坏恢复）。
 * 首次运行、迁移或恢复后需要改写时会立即尝试落盘；失败则保留脏状态供 appcfg_poll() 重试。
 * 若主文件或同目录临时/备份文件版本高于当前支持版本，则进入只读保护：
 * 不覆盖任何配置文件；未来版本主文件不加载（内存保持默认值），
 * 仅临时/备份为未来版本时仍可读取当前主文件但不能写盘。
 */
void appcfg_init(void);

int         appcfg_get_int(const char *key, int def);
const char *appcfg_get_str(const char *key, const char *def);

/**
 * 设置配置值：值相同则完全去重（不标脏、不排队、不写盘）。
 * 未知键忽略并告警；值超长或包含换行/回车会被拒绝并保留旧值（不截断）。
 * video_history 最长支持 768 个 ASCII 字符，读写均不截断。
 */
void appcfg_set_int(const char *key, int value);
void appcfg_set_str(const char *key, const char *value);

/** 保存“上次音乐播放记录”（曲目路径 + 位置毫秒），两项都未变化时不写盘 */
void appcfg_set_last_music(const char *path, int pos_ms);

/** 立即尝试写入待保存配置（无脏数据则无操作）；失败保留脏状态，后续由 poll 限速重试 */
void appcfg_flush(void);

/** 周期驱动延迟合并写和失败重试；建议在 LVGL 线程每秒调用一次 */
void appcfg_poll(void);

/**
 * 恢复所有配置项为默认值（当前内存立即生效，video_history 清空、播放记录清空）。
 * 有变化时标记待保存，由 appcfg_poll()/appcfg_flush() 落盘；只读保护期间不会写盘。
 */
void appcfg_reset_defaults(void);

/** 把当前所有配置打印到日志 */
void appcfg_log_all(void);

#ifdef __cplusplus
}
#endif
