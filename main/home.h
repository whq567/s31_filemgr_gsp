#pragma once
#include <stdbool.h>
// Takes ownership of a 460 by 460 pixel RGB565 canvas, or NULL to reset.
void home_wallpaper(void *pixels);

#ifdef __cplusplus
extern "C" {
#endif

/** 创建桌面（主界面），需在 LVGL 上下文、持有 LVGL 锁时调用 */
void home_init(void);
void home_show_about(void);

/** 应用生命周期回调，切换前台请用 app_open(APP_HOME)。 */
void home_show(void);

/** 隐藏桌面（启动应用时调用） */
void home_hide(void);

#ifdef __cplusplus
}
#endif
