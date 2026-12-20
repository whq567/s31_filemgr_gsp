#pragma once
#include "lvgl.h"
#include "dial_math.h"
typedef struct {
    dial_time_t time;
    bool valid;
    bool dim;
} dial_face_t;
void dial_face_draw(lv_event_t *event);
