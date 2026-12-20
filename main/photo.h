#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
char *photo_decode(uint8_t *src,size_t len,unsigned width,unsigned height,bool fill);
