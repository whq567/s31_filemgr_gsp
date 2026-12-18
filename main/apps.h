#pragma once
#include "app_router.h"

// All transitions run on the LVGL thread or with the display lock held.
bool apps_start(void);
