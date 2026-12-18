/*
 * 封面图片解码（硬件 JPEG → RGB565，按 LVGL 字节序），以及最近邻缩放
 */

#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 解码 JPEG 为 RGB565（LVGL 字节序）。成功返回 malloc 出来的缓冲，w 和 h 输出图像尺寸 */
uint8_t *music_cover_decode_jpeg(const uint8_t *data, size_t len, uint32_t *w, uint32_t *h);

/** 释放解码/缩放缓冲 */
void music_cover_free(uint8_t *buf);

/** 最近邻缩放到不超过 max_w×max_h，返回新缓冲（原缓冲由调用方释放） */
uint8_t *music_cover_scale(const uint8_t *src, uint32_t sw, uint32_t sh,
                           uint32_t max_w, uint32_t max_h,
                           uint32_t *ow, uint32_t *oh);

/* Bilinear scale, fit inside max box, optionally upscale. Returns NULL if no scaling needed. */
uint8_t *music_cover_scale_fit(const uint8_t *src, uint32_t sw, uint32_t sh,
                               uint32_t max_w, uint32_t max_h, bool allow_upscale,
                               uint32_t *ow, uint32_t *oh);

/* Bilinear cover-fill (crop) to exact dst_w x dst_h. Returns NULL on allocation failure. */
uint8_t *music_cover_scale_fill(const uint8_t *src, uint32_t sw, uint32_t sh,
                                uint32_t dst_w, uint32_t dst_h,
                                uint32_t *ow, uint32_t *oh);

/* Box blur in place on an LVGL RGB565 buffer. Returns false on allocation failure. */
bool music_cover_blur_inplace(uint8_t *buf, uint32_t w, uint32_t h, uint32_t radius);

#ifdef __cplusplus
}
#endif
