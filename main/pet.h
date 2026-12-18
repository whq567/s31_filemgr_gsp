#pragma once
#include <stdint.h>
#include <stdbool.h>

bool pet_prepare(void);
void pet_open(void);
void pet_hide(void);
/* Called on the Bluetooth audio thread. Zero means no active pet speech. */
int32_t pet_audio_read(uint8_t *buffer, int32_t length);
