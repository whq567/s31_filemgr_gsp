#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdbool.h>

// Streams belong to the caller. TF paths use /sdcard/... or tf:/...
FILE *resource_open(const char *path);
// Owned buffers have one trailing zero (excluded from size); release with free().
// Reject empty, oversized or incomplete files, and embedded NULs in text mode.
uint8_t *resource_read(const char *path, size_t limit, bool text, size_t *size);
// Borrowed read-only flash strings live for the lifetime of the firmware.
const char *resource_builtin(const char *name);
// Validated TF audio. Owned by caller, free() after playback.
uint8_t *resource_prompt(unsigned index, size_t *size);
