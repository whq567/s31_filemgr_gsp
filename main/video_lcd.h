#pragma once
#include "lvgl.h"
// Called only from the LVGL thread. Success means DMA has released pixels.
bool video_lcd_present(const lv_area_t *a, const uint8_t *pixels);
