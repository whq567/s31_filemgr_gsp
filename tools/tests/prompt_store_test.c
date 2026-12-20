#include "prompt_store.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#if defined(_WIN32)
#include <direct.h>
#define TEMP_ROOT "build\\prompt_store_test_tmp"
#define TEMP_SEPARATOR "\\"
static int make_dir(const char *path)
{
    return _mkdir(path);
}
static int remove_dir(const char *path)
{
    return _rmdir(path);
}
#else
#include <sys/stat.h>
#include <unistd.h>
#define TEMP_ROOT "build/prompt_store_test_tmp"
#define TEMP_SEPARATOR "/"
static int make_dir(const char *path)
{
    return mkdir(path, 0700);
}
static int remove_dir(const char *path)
{
    return rmdir(path);
}
#endif

#define REAL_ROOT "main/pet_prompts"

typedef struct {
    size_t size;
    uint32_t crc32;
} expected_prompt_t;

static const expected_prompt_t k_expected[] = {
    {531608u, UINT32_C(0x173CC6D7)}, /* feed.pcm */
    {416952u, UINT32_C(0x5164C817)}, /* rest.pcm */
    {545720u, UINT32_C(0xA6EC31A2)}, /* pat.pcm */
};

#define EXPECTED_COUNT \
    (sizeof(k_expected) / sizeof(k_expected[0]))

#define CHECK(condition)                                                   \
    do {                                                                   \
        if (!(condition)) {                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,        \
                    #condition);                                           \
            return 0;                                                      \
        }                                                                  \
    } while (0)

static uint32_t test_crc32(const uint8_t *data, size_t size)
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

static size_t g_counting_alloc_calls;
static size_t g_failing_alloc_calls;

static void *counting_alloc(size_t size)
{
    ++g_counting_alloc_calls;
    return malloc(size);
}

static void *failing_alloc(size_t size)
{
    (void)size;
    ++g_failing_alloc_calls;
    return NULL;
}

static int make_temp_dir(void)
{
    if (make_dir(TEMP_ROOT) == 0 || errno == EEXIST) {
        return 1;
    }
    fprintf(stderr, "FAIL: cannot create %s\n", TEMP_ROOT);
    return 0;
}

static int temp_file_path(char *path, size_t path_size, const char *name)
{
    int written = snprintf(path, path_size, "%s" TEMP_SEPARATOR "%s",
                           TEMP_ROOT, name);
    return written > 0 && (size_t)written < path_size;
}

static int write_variant(const char *source_path, const char *dest_path,
                         size_t length, size_t corrupt_at)
{
    unsigned char buffer[8192];
    FILE *in;
    FILE *out;
    size_t copied = 0;
    int ok = 1;

    in = fopen(source_path, "rb");
    if (in == NULL) {
        fprintf(stderr, "FAIL: cannot open source %s\n", source_path);
        return 0;
    }
    out = fopen(dest_path, "wb");
    if (out == NULL) {
        fprintf(stderr, "FAIL: cannot create %s\n", dest_path);
        fclose(in);
        return 0;
    }

    while (copied < length) {
        size_t chunk = length - copied;
        if (chunk > sizeof(buffer)) {
            chunk = sizeof(buffer);
        }
        if (fread(buffer, 1u, chunk, in) != chunk) {
            ok = 0;
            break;
        }
        if (corrupt_at != SIZE_MAX) {
            for (size_t i = 0; i < chunk; ++i) {
                if (copied + i == corrupt_at) {
                    buffer[i] = (unsigned char)(buffer[i] ^ 0x5Au);
                }
            }
        }
        if (fwrite(buffer, 1u, chunk, out) != chunk) {
            ok = 0;
            break;
        }
        copied += chunk;
    }

    if (fclose(out) != 0) {
        ok = 0;
    }
    if (fclose(in) != 0) {
        ok = 0;
    }
    if (!ok) {
        (void)remove(dest_path);
    }
    return ok;
}

static void cleanup_temp_root(void)
{
    static const char *const names[] = {"feed.pcm", "rest.pcm", "pat.pcm"};
    char path[256];

    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        if (temp_file_path(path, sizeof(path), names[i])) {
            (void)remove(path);
        }
    }
    (void)remove_dir(TEMP_ROOT);
}

static int test_real_files(void)
{
    for (size_t i = 0; i < EXPECTED_COUNT; ++i) {
        size_t size = 0;
        uint8_t *data = prompt_load(REAL_ROOT, (unsigned)i, &size, malloc);
        int ok;

        if (data == NULL) {
            fprintf(stderr, "FAIL: real prompt %u returned NULL\n",
                    (unsigned)i);
            return 0;
        }
        ok = size == k_expected[i].size &&
             test_crc32(data, size) == k_expected[i].crc32;
        if (!ok) {
            fprintf(stderr,
                    "FAIL: real prompt %u size/CRC mismatch (size %lu)\n",
                    (unsigned)i, (unsigned long)size);
        }
        free(data);
        if (!ok) {
            return 0;
        }
    }
    return 1;
}

static int test_temp_copy(void)
{
    char path[256];
    const expected_prompt_t *expected = &k_expected[2];
    size_t size = 0;
    uint8_t *data;
    int ok;

    CHECK(temp_file_path(path, sizeof(path), "pat.pcm"));
    CHECK(write_variant("main/pet_prompts/pat.pcm", path, expected->size,
                        SIZE_MAX));

    data = prompt_load(TEMP_ROOT, 2u, &size, malloc);
    CHECK(data != NULL);
    ok = size == expected->size &&
         test_crc32(data, size) == expected->crc32;
    free(data);
    CHECK(ok);
    return 1;
}

static int test_truncated_file(void)
{
    char path[256];
    size_t size = 123u;
    uint8_t *data;

    CHECK(temp_file_path(path, sizeof(path), "feed.pcm"));
    CHECK(write_variant("main/pet_prompts/feed.pcm", path,
                        k_expected[0].size - 1u, SIZE_MAX));

    data = prompt_load(TEMP_ROOT, 0u, &size, malloc);
    if (data != NULL) {
        free(data);
        fprintf(stderr, "FAIL: truncated feed.pcm was accepted\n");
        return 0;
    }
    CHECK(size == 0u);
    return 1;
}

static int test_corrupted_file(void)
{
    char path[256];
    size_t size = 456u;
    uint8_t *data;

    CHECK(temp_file_path(path, sizeof(path), "rest.pcm"));
    CHECK(write_variant("main/pet_prompts/rest.pcm", path,
                        k_expected[1].size, k_expected[1].size - 1u));

    data = prompt_load(TEMP_ROOT, 1u, &size, malloc);
    if (data != NULL) {
        free(data);
        fprintf(stderr, "FAIL: corrupted rest.pcm was accepted\n");
        return 0;
    }
    CHECK(size == 0u);
    return 1;
}

static int test_out_of_range(void)
{
    size_t size = 789u;
    uint8_t *data;

    g_counting_alloc_calls = 0;
    data = prompt_load(REAL_ROOT, 3u, &size, counting_alloc);
    if (data != NULL) {
        free(data);
        fprintf(stderr, "FAIL: out-of-range index was accepted\n");
        return 0;
    }
    CHECK(size == 0u);
    CHECK(g_counting_alloc_calls == 0u);

    size = 321u;
    data = prompt_load(REAL_ROOT, 9999u, &size, counting_alloc);
    if (data != NULL) {
        free(data);
        fprintf(stderr, "FAIL: large out-of-range index was accepted\n");
        return 0;
    }
    CHECK(size == 0u);
    CHECK(g_counting_alloc_calls == 0u);
    return 1;
}

static int test_alloc_failure(void)
{
    size_t size = 654u;
    uint8_t *data;

    g_failing_alloc_calls = 0;
    data = prompt_load(REAL_ROOT, 0u, &size, failing_alloc);
    if (data != NULL) {
        free(data);
        fprintf(stderr, "FAIL: allocator failure was not propagated\n");
        return 0;
    }
    CHECK(size == 0u);
    CHECK(g_failing_alloc_calls == 1u);
    return 1;
}

static int test_invalid_arguments(void)
{
    size_t size = 987u;

    CHECK(prompt_load(NULL, 0u, &size, malloc) == NULL);
    CHECK(size == 0u);

    size = 987u;
    CHECK(prompt_load(REAL_ROOT, 0u, &size, NULL) == NULL);
    CHECK(size == 0u);

    size = 987u;
    CHECK(prompt_load("", 0u, &size, malloc) == NULL);
    CHECK(size == 0u);

    CHECK(prompt_load(REAL_ROOT, 0u, NULL, malloc) == NULL);
    return 1;
}

int main(void)
{
    int ok = 1;

    if (!make_temp_dir()) {
        return 1;
    }

    if (!test_real_files()) {
        ok = 0;
    }
    if (!test_temp_copy()) {
        ok = 0;
    }
    if (!test_truncated_file()) {
        ok = 0;
    }
    if (!test_corrupted_file()) {
        ok = 0;
    }
    if (!test_out_of_range()) {
        ok = 0;
    }
    if (!test_alloc_failure()) {
        ok = 0;
    }
    if (!test_invalid_arguments()) {
        ok = 0;
    }

    cleanup_temp_root();

    if (!ok) {
        fprintf(stderr, "prompt_store host tests: FAIL\n");
        return 1;
    }
    printf("prompt_store host tests: PASS\n");
    return 0;
}
