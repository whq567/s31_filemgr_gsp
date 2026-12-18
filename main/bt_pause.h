#pragma once
#include <stdbool.h>
#include <stdint.h>

// Owned by the UI thread. Reset on track change, play/pause or seeking.
typedef struct { bool up, held; uint32_t since; } bt_pause_t;
enum { BT_KEEP, BT_PAUSE, BT_RESUME };
static inline int bt_pause_step(bt_pause_t *p, bool up, bool retrying,
                                bool playing, bool paused, uint32_t now)
{
    bool lost = p->up && !up;
    p->up = up;
    if (!playing) { p->held = false; return BT_KEEP; }
    if (lost && !paused) {
        p->held = retrying;
        p->since = now;
        return BT_PAUSE;
    }
    if (!paused || now - p->since >= 60000 || (!retrying && !up))
        p->held = false;
    if (up && p->held) {
        p->held = false;
        return BT_RESUME;
    }
    return BT_KEEP;
}
