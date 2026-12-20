#pragma once
#include <stdint.h>

/* 主机测试替身：由 appcfg_test.c 提供可控的假时钟。 */
int64_t esp_timer_get_time(void);
