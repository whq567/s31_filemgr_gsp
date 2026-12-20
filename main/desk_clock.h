#pragma once
#include "lvgl.h"
#include "dial_math.h"

void desk_clock_init(lv_obj_t *home, lv_obj_t *bar, lv_obj_t *tiles, lv_obj_t *page);
void desk_clock_text(char text[6]);
bool desk_clock_asleep(void);
bool desk_clock_filter_touch(bool down);
void desk_clock_network_ready(void);
bool desk_clock_read(dial_time_t *now);
bool desk_clock_set(const dial_time_t *value);
