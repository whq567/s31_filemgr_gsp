#pragma once
#include <stdbool.h>

// Background playback takes priority over the clock overlay.
static inline int power_ceiling_mhz(bool decoding, bool pet, bool music, bool dim)
{
    if (decoding) return 320;
    if (pet) return 240;
    if (dim && !music) return 80;
    return 160;
}
