#pragma once
#include <stdint.h>

// Unsigned deltas also cover one 32-bit counter wrap between samples.
static inline unsigned perf_rate(uint32_t delta, uint32_t elapsed_us, uint32_t scale)
{
    if (!elapsed_us) return 0;
    return (unsigned)(((uint64_t)delta * scale * 1000000 + elapsed_us/2) / elapsed_us);
}

static inline unsigned perf_busy(uint32_t idle_us, uint32_t elapsed_us)
{
    if (!elapsed_us || idle_us >= elapsed_us) return 0;
    return 100 - (unsigned)(((uint64_t)idle_us * 100 + elapsed_us/2) / elapsed_us);
}
