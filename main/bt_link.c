#include "bt_link.h"
#include <string.h>

#define SECOND 1000000LL
static bool same(const uint8_t *a, const uint8_t *b) { return !memcmp(a,b,6); }

static bt_link_action_t dial(bt_link_t *l, int64_t now, bool scanning)
{
    if (!l->want || l->valid || scanning || now < l->deadline) return BT_ACT_NONE;
    memcpy(l->active,l->target,6);
    l->valid = true;
    l->deadline = now + 18*SECOND;
    return BT_ACT_CONNECT;
}

static bt_link_action_t release(bt_link_t *l, int64_t now)
{
    bool switching = !same(l->active,l->target);
    l->valid = l->connected = l->closing = l->stalled = false;
    l->close_attempts = 0;
    if (!l->want) return BT_ACT_NONE;
    if (switching) {
        l->deadline = now + 300000;
    } else if (l->retries < 3) {
        l->deadline = now + (SECOND << l->retries++);
    } else {
        l->want = false;
        l->blocked = true;
        return BT_ACT_FAILED;
    }
    return BT_ACT_NONE;
}

static bt_link_action_t close_active(bt_link_t *l, int64_t now)
{
    l->connected = false;
    l->closing = true;
    if (l->close_attempts >= 3) {
        // A missing disconnect callback is not proof the old link is down.
        // Quarantine it until DOWN, a manual retry, or a radio restart.
        l->stalled = l->blocked = true;
        l->want = false;
        return BT_ACT_FAILED;
    }
    ++l->close_attempts;
    l->deadline = now + 5*SECOND;
    return BT_ACT_DISCONNECT;
}

bt_link_action_t bt_link_step(bt_link_t *l, bt_link_event_t event,
                              const uint8_t *addr, int64_t now, bool scanning)
{
    if (event == BT_LINK_SELECT) {
        if (!addr) return BT_ACT_NONE;
        l->recover = false;
        l->slow_attempts = 0;
        if (l->want && same(l->target,addr))
            return l->connected ? BT_ACT_READY : BT_ACT_NONE;
        memcpy(l->target,addr,6);
        l->want = true;
        l->blocked = false;
        l->retries = 0;
        if (l->stalled) {
            l->stalled = l->closing = false;
            l->close_attempts = 0;
        }
        if (l->valid) return l->closing ? BT_ACT_NONE : close_active(l,now);
        l->deadline = now;
        return dial(l,now,scanning);
    }
    if (event == BT_LINK_CANCEL) {
        l->recover = false;
        l->slow_attempts = 0;
        l->blocked = true;
        l->want = false;
        l->retries = 0;
        return l->valid && !l->closing ? close_active(l,now) : BT_ACT_NONE;
    }
    if (event == BT_LINK_TICK) {
        if (l->recover && !scanning && now >= l->deadline) {
            l->recover = l->blocked = false;
            l->want = true;
            ++l->slow_attempts;
        }
        if (!l->valid) return dial(l,now,scanning);
        if (!l->connected && !l->stalled && now >= l->deadline) return close_active(l,now);
        return BT_ACT_NONE;
    }
    if (event == BT_LINK_CONNECT_ERROR)
        return l->valid && !l->connected && !l->closing ? release(l,now) : BT_ACT_NONE;
    if (event == BT_LINK_DISCONNECT_ERROR) {
        if (l->closing) l->deadline = now + SECOND;
        return BT_ACT_NONE;
    }
    if (!addr) return BT_ACT_NONE;
    if (l->valid && !same(l->active,addr))
        return event == BT_LINK_UP ? BT_ACT_REJECT : BT_ACT_NONE;
    if (event == BT_LINK_DOWN) {
        if (!l->valid) return BT_ACT_NONE;
        bt_link_action_t action=release(l,now);
        // A page timeout can race the speaker paging us. Leave gaps for
        // inbound connections, and never retry an explicit cancellation.
        if (action==BT_ACT_FAILED && l->slow_attempts<3) {
            l->recover=true;
            l->deadline=now + ((15*SECOND) << l->slow_attempts);
            return BT_ACT_NONE;
        }
        return action;
    }
    if (event == BT_LINK_CLOSING) {
        if (l->valid && !l->closing) {
            l->connected = false;
            l->closing = true;
            l->deadline = now + 5*SECOND;
        }
        return BT_ACT_NONE;
    }
    if (event != BT_LINK_CONNECTING && event != BT_LINK_UP) return BT_ACT_NONE;
    if (!l->valid) {
        if (l->recover && same(l->target,addr)) {
            l->blocked=l->recover=false;
        }
        if (l->blocked || (l->want && !same(l->target,addr)))
            return event == BT_LINK_UP ? BT_ACT_REJECT : BT_ACT_NONE;
        memcpy(l->active,addr,6);
        memcpy(l->target,addr,6);
        l->valid = l->want = true;
        l->deadline = now + 18*SECOND;
    }
    if (event == BT_LINK_CONNECTING || l->connected || l->stalled) return BT_ACT_NONE;
    if (!l->want || l->closing || !same(l->target,addr))
        return close_active(l,now); // disconnect may be ignored during OPENING
    l->connected = true;
    l->slow_attempts = 0;
    l->retries = 0;
    return BT_ACT_READY;
}
