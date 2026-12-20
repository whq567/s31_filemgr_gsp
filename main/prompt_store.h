#ifndef PROMPT_STORE_H
#define PROMPT_STORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Load one prerecorded pet prompt from root.
 *
 * root is a directory path without a trailing slash. index selects:
 *   0 -> feed.pcm, 1 -> rest.pcm, 2 -> pat.pcm
 *
 * alloc_fn must return memory compatible with free().
 *
 * Returns an alloc_fn-allocated buffer on success and stores its length in
 * *size. The caller owns the buffer and releases it with free(). On failure
 * returns NULL and stores 0 in *size (size must not be NULL).
 */
uint8_t *prompt_load(const char *root, unsigned index, size_t *size,
                     void *(*alloc_fn)(size_t));

#ifdef __cplusplus
}
#endif

#endif /* PROMPT_STORE_H */
