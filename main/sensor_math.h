#pragma once
#include <stdbool.h>
#include <stdint.h>

static inline bool battery_decode(const uint8_t *raw, unsigned *mv, unsigned *soc)
{
    unsigned value = ((unsigned)raw[0] << 8) | raw[1];
    unsigned voltage = (value * 305 + 500) / 1000;
    if (raw[2] > 100 || voltage < 2000 || voltage > 5000) return false;
    *mv = voltage;
    *soc = raw[2];
    return true;
}

static inline unsigned light_lux(uint8_t hi, uint8_t lo)
{
    return ((((unsigned)hi << 8) | lo) * 5 + 3) / 6;
}

static inline int light_target(unsigned lux)
{
    static const unsigned levels[] = {0, 10, 50, 200, 600, 2000};
    static const int brightness[] = {12, 20, 35, 55, 75, 100};
    for (int i = 1; i < 6; ++i) {
        if (lux <= levels[i]) {
            return brightness[i-1] + (int)((lux-levels[i-1]) *
                (brightness[i]-brightness[i-1]) / (levels[i]-levels[i-1]));
        }
    }
    return 100;
}

typedef struct { bool ready; int scaled; } light_filter_t;

// Filter in display space, so a short burst of sunlight cannot pin the
// display at maximum. Each step corresponds to one 500 ms UI tick.
static inline int light_step(light_filter_t *f, unsigned lux, int current)
{
    int target = light_target(lux) * 16;
    if (!f->ready) f->scaled = target;
    else f->scaled += (target - f->scaled) / 3;
    f->ready = true;
    int diff = (f->scaled + 8) / 16 - current;
    if (diff >= -2 && diff <= 2) return current;
    if (diff > 6) diff = 6;
    if (diff < -4) diff = -4;
    return current + diff;
}
