#pragma once
#include "lvgl.h"

void battery_icon_create(lv_obj_t *bar);
void battery_icon_update(void);
void sensor_ui_start(void);
void sensor_settings_attach(lv_obj_t *root);
void sensor_quick_bind(lv_obj_t *root);
void sensor_manual_light(void);
