#pragma once
#include <stdint.h>

void pet_init(void);
void pet_open(void);
/* Called on the Bluetooth audio thread. Zero means no active pet speech. */
int32_t pet_audio_read(uint8_t *buffer, int32_t length);
