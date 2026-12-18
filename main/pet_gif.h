#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { PET_ART_WIDTH = 220, PET_ART_HEIGHT = 170, PET_ART_MAX_BYTES = 128 * 1024 };

bool pet_gif_check(const uint8_t *data, size_t size);
