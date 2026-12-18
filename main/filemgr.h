#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/** 挂载 SD 卡并创建文件管理器界面（需在 LVGL 初始化后调用，且调用方持有 LVGL 锁） */
void filemgr_init(void);
int filemgr_sd_drive(void);

/** 重新扫描当前目录（需在 LVGL 上下文中调用，调用方已持有锁） */
int filemgr_rescan(void);  /* 返回当前目录条目数，失败返回 -1 */

/** 显示 / 隐藏文件管理器（桌面启动器用） */
void filemgr_show(void);
void filemgr_hide(void);

#ifdef __cplusplus
}
#endif
