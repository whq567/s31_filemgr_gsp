#pragma once
#include <stdint.h>
#include <stdbool.h>

typedef enum {
    BT_LINK_SELECT, BT_LINK_CANCEL, BT_LINK_TICK, BT_LINK_CONNECTING, BT_LINK_UP,
    BT_LINK_CLOSING, BT_LINK_DOWN, BT_LINK_CONNECT_ERROR, BT_LINK_DISCONNECT_ERROR
} bt_link_event_t;

typedef enum {
    BT_ACT_NONE, BT_ACT_CONNECT, BT_ACT_DISCONNECT, BT_ACT_REJECT, BT_ACT_READY, BT_ACT_FAILED
} bt_link_action_t;

typedef struct {
    uint8_t active[6], target[6];
    bool valid, want, closing, connected, blocked, stalled;
    unsigned retries, close_attempts, slow_attempts;
    bool recover;
    int64_t deadline;
} bt_link_t;

// Only the worker owns this zero-initialized object. Commands target active,
// except REJECT (event address) and FAILED (requested target).
bt_link_action_t bt_link_step(bt_link_t *l, bt_link_event_t event,
                              const uint8_t *addr, int64_t now_us, bool scanning);
