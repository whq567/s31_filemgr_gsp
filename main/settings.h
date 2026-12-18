#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 初始化下拉设置面板（需在 LVGL 上下文、持有 LVGL 锁时调用） */
void settings_init(void);

/* 供桌面启动器调用的页面入口 */
void settings_open_system(void);  /* 系统设置二级菜单 */
void settings_open_panel(void);   /* 快捷设置面板 */
void settings_open_wifi(void);    /* 无线网络页 */
void settings_open_bt(void);      /* 蓝牙页 */
bool settings_wifi_ready(void);   /* Wi-Fi 是否已开启 */
bool settings_bt_ready(void);     /* 蓝牙是否已开启 */
bool settings_bt_scanning(void);
void settings_bt_result(const uint8_t *address, bool success);
void settings_open_bt_audio(void); /* 打开蓝牙页用于选择音乐输出设备 */

/** 底部上拉手势回调（播放器页注册，用于呼出各自的上拉菜单） */
typedef void (*settings_pullup_cb_t)(void);
void settings_set_pullup_cb(settings_pullup_cb_t cb);
bool settings_overlay_active(void);

#ifdef __cplusplus
}
#endif
