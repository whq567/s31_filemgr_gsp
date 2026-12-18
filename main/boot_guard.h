#pragma once
#include <stdint.h>
#include <stdbool.h>

typedef struct { uint32_t tag, check; } boot_guard_t;
#define BOOT_TAG 0x53333100u

// Persist only a pending boot and its saturating count, never a configuration change.
static inline unsigned boot_enter(boot_guard_t *g, bool fault)
{
    unsigned count = 0;
    if (fault && g->check == ~g->tag && (g->tag & ~3u) == BOOT_TAG) {
        count = g->tag & 3u;
        if (count < 3) ++count;
    }
    g->tag = BOOT_TAG | count;
    g->check = ~g->tag;
    return count;
}
static inline void boot_stable(boot_guard_t *g) { g->tag = g->check = 0; }
