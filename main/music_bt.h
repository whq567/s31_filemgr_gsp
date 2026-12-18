/*
 * 蓝牙 A2DP Source（把平台 TF 卡解码出的 PCM 推给蓝牙耳机/音箱）
 */

#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 仅由设置的无线任务在 Bluedroid 已启用时调用。 */
bool music_bt_init(void);
void music_bt_shutdown(void);

/** 连接蓝牙音频设备（6 字节 BD_ADDR） */
bool music_bt_connect(const uint8_t *bda);

/** 断开当前蓝牙音频连接 */
void music_bt_disconnect(void);

/** 是否已连接（含正在播放） */
bool music_bt_connected(void);
unsigned music_bt_retries(void);
bool music_bt_is_current(const uint8_t *addr);

/** 状态文本：未连接 / 连接中 / 已连接 / 播放中 */
const char *music_bt_state_str(void);

#ifdef __cplusplus
}
#endif

bool music_bt_connecting(void);
bool music_bt_waiting(void);
