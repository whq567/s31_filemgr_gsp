#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool battery_ok, light_ok, mag_ok;
    unsigned percent, millivolts, lux;
    int16_t x, y, z;
    uint32_t shake_count, shake_ms;
} sensor_sample_t;

// Nonblocking snapshot. Compare shake_count with the previous snapshot to
// consume events independently, seeding the cursor on entry to each app.
sensor_sample_t sensors_read(void);
void sensors_start(void);
