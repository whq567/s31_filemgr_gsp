#include "app_resource.h"
#include "prompt_store.h"
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif
#ifndef RESOURCE_ROOT
#define RESOURCE_ROOT "/sdcard"
#endif

extern const char _binary_theme_json_start[];

const char *resource_builtin(const char *name)
{
    return name && !strcmp(name, "theme.json") ? _binary_theme_json_start : NULL;
}

static void *allocate(size_t bytes)
{
#ifdef ESP_PLATFORM
    void *p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p || bytes > 4096) return p;
#endif
    return malloc(bytes);
}

static bool valid_relative(const char *path)
{
    for (;;) {
        size_t n = strcspn(path, "/");
        if (!n || (n == 1 && path[0] == '.') ||
            (n == 2 && path[0] == '.' && path[1] == '.') ||
            memchr(path, '\\', n) || memchr(path, ':', n)) return false;
        if (!path[n]) return true;
        path += n + 1;
    }
}

FILE *resource_open(const char *path)
{
    if (!path) { errno = EINVAL; return NULL; }
    if (!strncmp(path, RESOURCE_ROOT "/", sizeof(RESOURCE_ROOT))) {
        if (valid_relative(path + sizeof(RESOURCE_ROOT))) return fopen(path, "rb");
    } else if (!strncmp(path, "tf:/", 4) && valid_relative(path + 4)) {
        char full[512];
        int n = snprintf(full, sizeof(full), RESOURCE_ROOT "/%s", path + 4);
        if (n < 0 || (size_t)n >= sizeof(full)) { errno = ENAMETOOLONG; return NULL; }
        return fopen(full, "rb");
    }
    errno = EINVAL;
    return NULL;
}

uint8_t *resource_read(const char *path, size_t limit, bool text, size_t *size)
{
    if (size) *size = 0;
    if (!limit) return NULL;
    FILE *fp = resource_open(path);
    if (!fp) return NULL;
    long n = fseek(fp, 0, SEEK_END) == 0 ? ftell(fp) : -1;
    if (n <= 0 || (uintmax_t)n > limit || (uintmax_t)n >= SIZE_MAX ||
        fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return NULL;
    }
    size_t len = (size_t)n;
    uint8_t *data = allocate(len + 1);
    bool ok = data && fread(data, 1, len, fp) == len && fgetc(fp) == EOF && !ferror(fp);
    if (fclose(fp) || !ok || (text && memchr(data, 0, len))) {
        free(data);
        return NULL;
    }
    data[len] = 0;
    if (size) *size = len;
    return data;
}

uint8_t *resource_prompt(unsigned index, size_t *size)
{
    return prompt_load(RESOURCE_ROOT "/config/pet_prompts", index, size, allocate);
}
