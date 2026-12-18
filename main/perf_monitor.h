#pragma once
#include <stdint.h>
#include "lvgl.h"

// Worker hooks never touch LVGL.
void perf_media_read(uint32_t bytes);
void perf_decode(uint32_t us);
void perf_drop(void);
void perf_ui_frame(void);
void perf_dma_frame(void);
void perf_show(lv_event_t *e);
