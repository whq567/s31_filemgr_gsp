#pragma once
#include <stdlib.h>
#define MALLOC_CAP_SPIRAM 1
static size_t free_bytes = 16000000;
static size_t heap_caps_get_free_size(int cap) { (void)cap; return free_bytes; }
static void *heap_caps_realloc(void *ptr, size_t size, int cap) { (void)cap; return realloc(ptr, size); }
