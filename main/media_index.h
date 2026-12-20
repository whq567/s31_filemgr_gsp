#pragma once
#include <stdint.h>
#include <stddef.h>
#include "esp_heap_caps.h"

// Grow in PSRAM only. Leave headroom for video frames, covers, audio and voice.
static inline void *media_reserve(void *items, size_t *capacity, size_t count, size_t stride)
{
    if (count < *capacity) return items;
    const size_t reserve = 4u * 1024 * 1024;
    size_t available = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    size_t extra = *capacity ? (*capacity + 1) / 2 : 32;
    while (extra) {
        if (available > reserve && extra <= (available - reserve) / stride) {
            void *grown = heap_caps_realloc(items, (*capacity + extra) * stride, MALLOC_CAP_SPIRAM);
            if (grown) {
                *capacity += extra;
                return grown;
            }
        }
        extra /= 2;
    }
    return NULL;
}
