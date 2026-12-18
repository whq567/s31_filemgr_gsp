#include "prompt_store.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *name;
    size_t size;
    uint32_t crc32;
} prompt_spec_t;

/* Generated from main/pet_prompts/{feed,rest,pat}.pcm using IEEE CRC-32. */
static const prompt_spec_t k_prompt_specs[] = {
    {"feed.pcm", 531608u, UINT32_C(0x173CC6D7)},
    {"rest.pcm", 416952u, UINT32_C(0x5164C817)},
    {"pat.pcm", 545720u, UINT32_C(0xA6EC31A2)},
};

#define PROMPT_SPEC_COUNT \
    (sizeof(k_prompt_specs) / sizeof(k_prompt_specs[0]))

static uint32_t prompt_crc32(const uint8_t *data, size_t size)
{
    uint32_t crc = UINT32_C(0xFFFFFFFF);

    for (size_t i = 0; i < size; ++i) {
        crc ^= (uint32_t)data[i];
        for (unsigned bit = 0; bit < 8u; ++bit) {
            if ((crc & UINT32_C(1)) != 0u) {
                crc = (crc >> 1) ^ UINT32_C(0xEDB88320);
            } else {
                crc >>= 1;
            }
        }
    }
    return crc ^ UINT32_C(0xFFFFFFFF);
}

uint8_t *prompt_load(const char *root, unsigned index, size_t *size,
                     void *(*alloc_fn)(size_t))
{
    const prompt_spec_t *spec;
    size_t root_len;
    size_t name_len;
    size_t path_len;
    char *path;
    FILE *file;
    uint8_t *buffer;
    long file_len;
    size_t got;
    int ok;

    if (size == NULL) {
        return NULL;
    }
    *size = 0;

    if (root == NULL || root[0] == '\0' || alloc_fn == NULL ||
        index >= PROMPT_SPEC_COUNT) {
        return NULL;
    }

    spec = &k_prompt_specs[index];
    root_len = strlen(root);
    name_len = strlen(spec->name);
    if (root_len > SIZE_MAX - name_len - 2u) {
        return NULL;
    }
    path_len = root_len + name_len + 2u; /* slash and terminating NUL */
    path = (char *)malloc(path_len);
    if (path == NULL) {
        return NULL;
    }
    memcpy(path, root, root_len);
    path[root_len] = '/';
    memcpy(path + root_len + 1u, spec->name, name_len + 1u);

    file = fopen(path, "rb");
    free(path);
    if (file == NULL) {
        return NULL;
    }

    if (fseek(file, 0L, SEEK_END) != 0) {
        fclose(file);
        return NULL;
    }
    file_len = ftell(file);
    if (file_len < 0 || (uintmax_t)file_len != (uintmax_t)spec->size) {
        fclose(file);
        return NULL;
    }
    if (fseek(file, 0L, SEEK_SET) != 0) {
        fclose(file);
        return NULL;
    }

    buffer = (uint8_t *)alloc_fn(spec->size);
    if (buffer == NULL) {
        fclose(file);
        return NULL;
    }

    got = fread(buffer, 1u, spec->size, file);
    ok = got == spec->size && fgetc(file) == EOF && ferror(file) == 0;
    if (fclose(file) != 0) {
        ok = 0;
    }
    if (!ok || prompt_crc32(buffer, spec->size) != spec->crc32) {
        free(buffer);
        return NULL;
    }

    *size = spec->size;
    return buffer;
}
