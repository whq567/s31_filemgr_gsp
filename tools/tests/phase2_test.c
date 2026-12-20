/*
 * Phase 2 host test: real main/bt_link.c + main/perf_rates.h.
 *
 * Build/run from the project root:
 *   E:/mingw64/bin/gcc.exe -std=c11 -Wall -Wextra -Werror -Imain \
 *       main/bt_link.c tools/tests/phase2_test.c -o build/phase2_test.exe
 *   build/phase2_test.exe
 *
 * Covers: initial select, switching while connecting/connected, retarget while
 * closing, stale callbacks, cancel (idle/connecting/connected/closing/switch),
 * scan gate (initial/switch/retry), exact retry backoff boundaries and reset,
 * 18 s connect timeout, 5 s close timeout/quarantine/manual retry,
 * DISCONNECT_ERROR retry delay, inbound CONNECTING/UP/CLOSING/DOWN and
 * rejections, NULL addresses, perf_rate rounding/64-bit math/32-bit wrap,
 * and perf_busy guards at zero/equal/over-elapsed samples.
 */
#include "bt_link.h"
#include "perf_rates.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define SECOND 1000000LL

static int failures;

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        ++failures; \
        return; \
    } \
} while (0)

#define RUN(fn) do { \
    int before_ = failures; \
    fn(); \
    if (failures == before_) { \
        printf("PASS %s\n", #fn); \
    } \
} while (0)

static const uint8_t A[6] = {0x10, 0x20, 0x30, 0x40, 0x50, 0x60};
static const uint8_t A_LAST[6] = {0x10, 0x20, 0x30, 0x40, 0x50, 0x61};
static const uint8_t B[6] = {0x20, 0x21, 0x22, 0x23, 0x24, 0x25};
static const uint8_t C[6] = {0x30, 0x31, 0x32, 0x33, 0x34, 0x35};

static bool same_addr(const uint8_t *a, const uint8_t *b)
{
    return memcmp(a, b, 6) == 0;
}

/* SELECT A, then let the 18 s timeout and all three close attempts expire. */
static bool drive_to_stall(bt_link_t *l, int64_t start)
{
    if (bt_link_step(l, BT_LINK_SELECT, A, start, false) != BT_ACT_CONNECT) {
        return false;
    }
    if (bt_link_step(l, BT_LINK_TICK, NULL, start + 18 * SECOND, false) != BT_ACT_DISCONNECT) {
        return false;
    }
    if (bt_link_step(l, BT_LINK_TICK, NULL, start + 23 * SECOND, false) != BT_ACT_DISCONNECT) {
        return false;
    }
    if (bt_link_step(l, BT_LINK_TICK, NULL, start + 28 * SECOND, false) != BT_ACT_DISCONNECT) {
        return false;
    }
    if (bt_link_step(l, BT_LINK_TICK, NULL, start + 33 * SECOND, false) != BT_ACT_FAILED) {
        return false;
    }
    return l->valid && l->closing && !l->connected && l->stalled && l->blocked &&
           !l->want && l->close_attempts == 3;
}

static void test_switch_stale_and_handover(void)
{
    bt_link_t l = {0};
    int64_t t = 1000000;

    CHECK(bt_link_step(&l, BT_LINK_SELECT, A, t, false) == BT_ACT_CONNECT);
    CHECK(same_addr(l.active, A) && same_addr(l.target, A));
    CHECK(l.valid && l.want && !l.closing && !l.connected && !l.blocked && !l.stalled);
    CHECK(l.retries == 0 && l.close_attempts == 0);
    CHECK(l.deadline == t + 18 * SECOND);

    /* Address comparison must use all six bytes. */
    CHECK(bt_link_step(&l, BT_LINK_UP, A_LAST, t + 1, false) == BT_ACT_REJECT);
    CHECK(bt_link_step(&l, BT_LINK_DOWN, A_LAST, t + 1, false) == BT_ACT_NONE);
    CHECK(l.valid && !l.connected && l.close_attempts == 0 && l.retries == 0);
    CHECK(l.deadline == t + 18 * SECOND);

    /* Duplicate select while connecting must not restart the attempt. */
    CHECK(bt_link_step(&l, BT_LINK_SELECT, A, t + SECOND, false) == BT_ACT_NONE);
    CHECK(l.deadline == t + 18 * SECOND && l.close_attempts == 0 && !l.closing);

    /* Switch while the first target is still connecting. */
    int64_t sw = 3 * SECOND;
    CHECK(bt_link_step(&l, BT_LINK_SELECT, B, sw, false) == BT_ACT_DISCONNECT);
    CHECK(same_addr(l.active, A) && same_addr(l.target, B));
    CHECK(l.valid && l.want && l.closing && !l.connected);
    CHECK(l.close_attempts == 1 && l.retries == 0 && l.deadline == sw + 5 * SECOND);

    /* Stale callbacks from the old link cannot establish B. */
    CHECK(bt_link_step(&l, BT_LINK_CONNECTING, A, sw + 1, false) == BT_ACT_NONE);
    CHECK(l.close_attempts == 1 && l.deadline == sw + 5 * SECOND && l.closing);
    CHECK(bt_link_step(&l, BT_LINK_CLOSING, A, sw + 1, false) == BT_ACT_NONE);
    CHECK(l.close_attempts == 1 && l.deadline == sw + 5 * SECOND && l.closing);

    /* An UP for old A while closing causes another disconnect, never READY. */
    int64_t stale_up = sw + SECOND;
    CHECK(bt_link_step(&l, BT_LINK_UP, A, stale_up, false) == BT_ACT_DISCONNECT);
    CHECK(l.close_attempts == 2 && l.deadline == stale_up + 5 * SECOND);
    CHECK(l.closing && !l.connected && same_addr(l.target, B));
    CHECK(bt_link_step(&l, BT_LINK_UP, C, stale_up + 1, false) == BT_ACT_REJECT);
    CHECK(bt_link_step(&l, BT_LINK_DOWN, C, stale_up + 1, false) == BT_ACT_NONE);
    CHECK(l.close_attempts == 2 && l.closing && l.deadline == stale_up + 5 * SECOND);

    /* Old DOWN ends the switch; the new target waits 300 ms. */
    int64_t down = 5 * SECOND;
    CHECK(bt_link_step(&l, BT_LINK_DOWN, A, down, false) == BT_ACT_NONE);
    CHECK(!l.valid && !l.closing && !l.connected && l.want && !l.blocked);
    CHECK(same_addr(l.target, B) && l.retries == 0 && l.close_attempts == 0);
    CHECK(l.deadline == down + 300000);

    CHECK(bt_link_step(&l, BT_LINK_CONNECTING, A, down + 1, false) == BT_ACT_NONE);
    CHECK(!l.valid && l.deadline == down + 300000);
    CHECK(bt_link_step(&l, BT_LINK_UP, A, down + 1, false) == BT_ACT_REJECT);
    CHECK(bt_link_step(&l, BT_LINK_DOWN, A, down + 1, false) == BT_ACT_NONE);
    CHECK(!l.valid && l.deadline == down + 300000);

    int64_t dial = l.deadline;
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, dial - 1, false) == BT_ACT_NONE);
    CHECK(!l.valid);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, dial, false) == BT_ACT_CONNECT);
    CHECK(l.valid && !l.closing && same_addr(l.active, B) && same_addr(l.target, B));
    CHECK(l.deadline == dial + 18 * SECOND);
    CHECK(bt_link_step(&l, BT_LINK_UP, B, dial + 1, false) == BT_ACT_READY);
    CHECK(l.connected && l.valid && l.want && !l.closing && l.retries == 0);

    /* Late callbacks for old A must not tear down the established B link. */
    CHECK(bt_link_step(&l, BT_LINK_UP, A, 7 * SECOND, false) == BT_ACT_REJECT);
    CHECK(bt_link_step(&l, BT_LINK_DOWN, A, 7 * SECOND, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&l, BT_LINK_CLOSING, A, 7 * SECOND, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&l, BT_LINK_CONNECTING, A, 7 * SECOND, false) == BT_ACT_NONE);
    CHECK(l.connected && l.valid && same_addr(l.active, B));

    CHECK(bt_link_step(&l, BT_LINK_SELECT, B, 8 * SECOND, false) == BT_ACT_READY);
    CHECK(l.connected && l.close_attempts == 0);

    /* Connected handover B -> C. */
    int64_t hand = 10 * SECOND;
    CHECK(bt_link_step(&l, BT_LINK_SELECT, C, hand, false) == BT_ACT_DISCONNECT);
    CHECK(l.closing && !l.connected && same_addr(l.active, B) && same_addr(l.target, C));
    CHECK(l.close_attempts == 1 && l.deadline == hand + 5 * SECOND);
    CHECK(bt_link_step(&l, BT_LINK_DOWN, B, hand + 1, false) == BT_ACT_NONE);
    CHECK(!l.valid && l.want && l.deadline == hand + 1 + 300000);
    int64_t hand_dial = l.deadline;
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, hand_dial - 1, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, hand_dial, false) == BT_ACT_CONNECT);
    CHECK(l.valid && same_addr(l.active, C));
    CHECK(bt_link_step(&l, BT_LINK_UP, C, hand_dial + 1, false) == BT_ACT_READY);
    CHECK(l.connected && l.retries == 0);

    /* A failure after the switch uses the normal 1 s backoff for C. */
    int64_t drop = hand_dial + 2 * SECOND;
    CHECK(bt_link_step(&l, BT_LINK_DOWN, C, drop, false) == BT_ACT_NONE);
    CHECK(!l.valid && l.want && l.retries == 1 && l.deadline == drop + SECOND);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, drop + SECOND, false) == BT_ACT_CONNECT);
    CHECK(l.valid && l.retries == 1 && same_addr(l.active, C));
}

static void test_retarget_while_closing(void)
{
    bt_link_t l = {0};
    int64_t t = 0;

    CHECK(bt_link_step(&l, BT_LINK_SELECT, A, t, false) == BT_ACT_CONNECT);
    t = SECOND;
    CHECK(bt_link_step(&l, BT_LINK_SELECT, B, t, false) == BT_ACT_DISCONNECT);
    int64_t deadline = l.deadline;
    CHECK(l.close_attempts == 1 && deadline == t + 5 * SECOND);

    /* Selecting the already requested target while closing changes nothing. */
    CHECK(bt_link_step(&l, BT_LINK_SELECT, B, t + 1, false) == BT_ACT_NONE);
    CHECK(l.deadline == deadline && l.close_attempts == 1 && l.closing);

    /* Retargeting while closing stores C without issuing a second disconnect. */
    CHECK(bt_link_step(&l, BT_LINK_SELECT, C, t + 2, false) == BT_ACT_NONE);
    CHECK(same_addr(l.target, C) && same_addr(l.active, A));
    CHECK(l.want && l.valid && l.closing && l.close_attempts == 1);
    CHECK(l.deadline == deadline && l.retries == 0 && !l.blocked);

    int64_t down = t + 3;
    CHECK(bt_link_step(&l, BT_LINK_DOWN, A, down, false) == BT_ACT_NONE);
    CHECK(!l.valid && l.want && l.deadline == down + 300000);
    CHECK(same_addr(l.target, C));

    int64_t dial = l.deadline;
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, dial - 1, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, dial, false) == BT_ACT_CONNECT);
    CHECK(l.valid && same_addr(l.active, C) && l.deadline == dial + 18 * SECOND);
    CHECK(bt_link_step(&l, BT_LINK_UP, C, dial + 1, false) == BT_ACT_READY);
    CHECK(l.connected && l.retries == 0);
}

static void test_cancel(void)
{
    bt_link_t l = {0};
    int64_t t = 1000;

    /* Cancel with no active link blocks inbound without arming a dial. */
    CHECK(bt_link_step(&l, BT_LINK_CANCEL, NULL, t, false) == BT_ACT_NONE);
    CHECK(l.blocked && !l.want && !l.valid && l.retries == 0);
    CHECK(bt_link_step(&l, BT_LINK_CONNECTING, A, t + 1, false) == BT_ACT_NONE);
    CHECK(!l.valid && l.blocked);
    CHECK(bt_link_step(&l, BT_LINK_UP, A, t + 1, false) == BT_ACT_REJECT);
    CHECK(!l.valid && l.blocked);

    /* Select clears the block and starts a fresh attempt. */
    CHECK(bt_link_step(&l, BT_LINK_SELECT, A, t + 2, false) == BT_ACT_CONNECT);
    CHECK(l.valid && l.want && !l.blocked && l.retries == 0);
    CHECK(l.deadline == t + 2 + 18 * SECOND);

    /* Cancel while connecting emits one disconnect; a second cancel is idle. */
    int64_t c1 = t + SECOND;
    CHECK(bt_link_step(&l, BT_LINK_CANCEL, NULL, c1, false) == BT_ACT_DISCONNECT);
    CHECK(l.blocked && !l.want && l.valid && l.closing && !l.connected);
    CHECK(l.close_attempts == 1 && l.retries == 0 && l.deadline == c1 + 5 * SECOND);
    int64_t c1_deadline = l.deadline;
    CHECK(bt_link_step(&l, BT_LINK_CANCEL, NULL, c1 + SECOND, false) == BT_ACT_NONE);
    CHECK(l.close_attempts == 1 && l.deadline == c1_deadline && l.blocked && l.closing);

    CHECK(bt_link_step(&l, BT_LINK_DOWN, A, c1 + 2 * SECOND, false) == BT_ACT_NONE);
    CHECK(!l.valid && !l.closing && !l.want && l.blocked && l.close_attempts == 0);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, c1 + 100 * SECOND, false) == BT_ACT_NONE);
    CHECK(!l.valid);
    CHECK(bt_link_step(&l, BT_LINK_UP, A, c1 + 100 * SECOND, false) == BT_ACT_REJECT);
    CHECK(!l.valid && l.blocked);

    /* Cancel while connected also closes. */
    int64_t retry_t = c1 + 101 * SECOND;
    CHECK(bt_link_step(&l, BT_LINK_SELECT, A, retry_t, false) == BT_ACT_CONNECT);
    CHECK(l.valid && l.want && !l.blocked && l.retries == 0 && same_addr(l.active, A));
    CHECK(bt_link_step(&l, BT_LINK_UP, A, retry_t + 1, false) == BT_ACT_READY);
    CHECK(l.connected && l.retries == 0);

    int64_t cancel_connected = retry_t + SECOND;
    CHECK(bt_link_step(&l, BT_LINK_CANCEL, NULL, cancel_connected, false) == BT_ACT_DISCONNECT);
    CHECK(l.closing && !l.connected && l.blocked && !l.want);
    CHECK(l.close_attempts == 1 && l.deadline == cancel_connected + 5 * SECOND);
    CHECK(bt_link_step(&l, BT_LINK_CANCEL, NULL, cancel_connected + 1, false) == BT_ACT_NONE);
    CHECK(l.close_attempts == 1);
    CHECK(bt_link_step(&l, BT_LINK_DOWN, A, cancel_connected + SECOND, false) == BT_ACT_NONE);
    CHECK(!l.valid && !l.closing && l.blocked && !l.want);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, cancel_connected + 60 * SECOND, false) == BT_ACT_NONE);
    CHECK(!l.valid);

    /* Cancel during a switch aborts the pending B request too. */
    bt_link_t sw = {0};
    t = 1000000;
    CHECK(bt_link_step(&sw, BT_LINK_SELECT, A, t, false) == BT_ACT_CONNECT);
    CHECK(bt_link_step(&sw, BT_LINK_SELECT, B, t + SECOND, false) == BT_ACT_DISCONNECT);
    CHECK(bt_link_step(&sw, BT_LINK_CANCEL, NULL, t + 2 * SECOND, false) == BT_ACT_NONE);
    CHECK(sw.blocked && !sw.want && sw.closing && sw.valid && sw.close_attempts == 1);
    int64_t sw_deadline = sw.deadline;
    CHECK(bt_link_step(&sw, BT_LINK_DOWN, A, t + 3 * SECOND, false) == BT_ACT_NONE);
    CHECK(!sw.valid && !sw.closing && !sw.want && sw.blocked);
    CHECK(sw.deadline == sw_deadline);
    CHECK(bt_link_step(&sw, BT_LINK_TICK, NULL, t + 100 * SECOND, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&sw, BT_LINK_UP, B, t + 100 * SECOND, false) == BT_ACT_REJECT);
    int64_t select_t = t + 101 * SECOND;
    CHECK(bt_link_step(&sw, BT_LINK_SELECT, B, select_t, false) == BT_ACT_CONNECT);
    CHECK(sw.valid && sw.want && !sw.blocked && sw.retries == 0 && same_addr(sw.active, B));
}

static void test_scan_gate(void)
{
    bt_link_t l = {0};
    int64_t t = 5000;

    /* Scanning blocks the initial dial but preserves the request. */
    CHECK(bt_link_step(&l, BT_LINK_SELECT, A, t, true) == BT_ACT_NONE);
    CHECK(!l.valid && l.want && same_addr(l.target, A) && l.deadline == t);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, t + SECOND, true) == BT_ACT_NONE);
    CHECK(!l.valid && l.deadline == t);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, t + 2 * SECOND, false) == BT_ACT_CONNECT);
    CHECK(l.valid && same_addr(l.active, A));
    CHECK(l.deadline == t + 2 * SECOND + 18 * SECOND);

    /* Once dialed, an UP callback is not gated by the scan flag. */
    CHECK(bt_link_step(&l, BT_LINK_UP, A, t + 3 * SECOND, true) == BT_ACT_READY);
    CHECK(l.connected && l.retries == 0);

    /* Switching closes immediately; only the post-switch dial waits for scan. */
    int64_t sw = t + 4 * SECOND;
    CHECK(bt_link_step(&l, BT_LINK_SELECT, B, sw, true) == BT_ACT_DISCONNECT);
    CHECK(l.closing && !l.connected && same_addr(l.target, B));
    CHECK(bt_link_step(&l, BT_LINK_DOWN, A, sw + 1, true) == BT_ACT_NONE);
    CHECK(!l.valid && l.want && l.deadline == sw + 1 + 300000);
    int64_t dial = l.deadline;
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, dial, true) == BT_ACT_NONE);
    CHECK(!l.valid && l.deadline == dial);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, dial + SECOND, true) == BT_ACT_NONE);
    CHECK(!l.valid);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, dial + 2 * SECOND, false) == BT_ACT_CONNECT);
    CHECK(l.valid && same_addr(l.active, B));
    CHECK(l.deadline == dial + 2 * SECOND + 18 * SECOND);

    /* Retry deadlines are also gated by scanning. */
    bt_link_t r = {0};
    t = 1000000;
    CHECK(bt_link_step(&r, BT_LINK_SELECT, A, t, false) == BT_ACT_CONNECT);
    t += SECOND;
    CHECK(bt_link_step(&r, BT_LINK_CONNECT_ERROR, NULL, t, false) == BT_ACT_NONE);
    CHECK(!r.valid && r.retries == 1 && r.deadline == t + SECOND);
    int64_t retry_at = r.deadline;
    CHECK(bt_link_step(&r, BT_LINK_TICK, NULL, retry_at, true) == BT_ACT_NONE);
    CHECK(bt_link_step(&r, BT_LINK_TICK, NULL, retry_at + 5 * SECOND, true) == BT_ACT_NONE);
    CHECK(!r.valid && r.retries == 1);
    CHECK(bt_link_step(&r, BT_LINK_TICK, NULL, retry_at + 6 * SECOND, false) == BT_ACT_CONNECT);
    CHECK(r.valid && r.retries == 1);
    CHECK(r.deadline == retry_at + 6 * SECOND + 18 * SECOND);
}

static void test_retry_boundaries_connect_error(void)
{
    bt_link_t l = {0};
    int64_t t = 0;

    CHECK(bt_link_step(&l, BT_LINK_SELECT, A, t, false) == BT_ACT_CONNECT);

    t = 10 * SECOND;
    CHECK(bt_link_step(&l, BT_LINK_CONNECT_ERROR, NULL, t, false) == BT_ACT_NONE);
    CHECK(!l.valid && l.want && !l.blocked && l.retries == 1);
    CHECK(l.deadline == t + SECOND && l.close_attempts == 0);
    int64_t d1 = l.deadline;
    /* Re-selecting the same target during backoff must not reset the timer. */
    CHECK(bt_link_step(&l, BT_LINK_SELECT, A, t + 1, false) == BT_ACT_NONE);
    CHECK(l.retries == 1 && l.deadline == d1 && !l.valid);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, d1 - 1, false) == BT_ACT_NONE);
    CHECK(!l.valid);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, d1, false) == BT_ACT_CONNECT);
    CHECK(l.valid && l.retries == 1 && l.deadline == d1 + 18 * SECOND);

    t = d1 + 1;
    CHECK(bt_link_step(&l, BT_LINK_CONNECT_ERROR, NULL, t, false) == BT_ACT_NONE);
    CHECK(!l.valid && l.retries == 2 && l.deadline == t + 2 * SECOND);
    int64_t d2 = l.deadline;
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, d2 - 1, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, d2, false) == BT_ACT_CONNECT);

    t = d2 + 1;
    CHECK(bt_link_step(&l, BT_LINK_CONNECT_ERROR, NULL, t, false) == BT_ACT_NONE);
    CHECK(!l.valid && l.retries == 3 && l.deadline == t + 4 * SECOND);
    int64_t d3 = l.deadline;
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, d3 - 1, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, d3, false) == BT_ACT_CONNECT);

    t = d3 + 1;
    CHECK(bt_link_step(&l, BT_LINK_CONNECT_ERROR, NULL, t, false) == BT_ACT_FAILED);
    CHECK(!l.valid && !l.want && l.blocked && !l.stalled && l.retries == 3);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, t + 100 * SECOND, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&l, BT_LINK_UP, A, t + 100 * SECOND, false) == BT_ACT_REJECT);
    CHECK(!l.valid && l.blocked);

    /* A manual select after FAILED clears the block and resets the retry count. */
    t += 100 * SECOND;
    CHECK(bt_link_step(&l, BT_LINK_SELECT, A, t, false) == BT_ACT_CONNECT);
    CHECK(l.valid && l.want && !l.blocked && l.retries == 0 && same_addr(l.active, A));
    CHECK(l.deadline == t + 18 * SECOND);
    CHECK(bt_link_step(&l, BT_LINK_UP, A, t + 1, false) == BT_ACT_READY);
    CHECK(l.connected && l.retries == 0);
}

static void test_retry_boundaries_down_and_reset(void)
{
    bt_link_t l = {0};
    int64_t t = 0;

    CHECK(bt_link_step(&l, BT_LINK_SELECT, A, t, false) == BT_ACT_CONNECT);
    CHECK(bt_link_step(&l, BT_LINK_UP, A, t + 1, false) == BT_ACT_READY);
    CHECK(l.retries == 0);

    t = SECOND;
    CHECK(bt_link_step(&l, BT_LINK_DOWN, A, t, false) == BT_ACT_NONE);
    CHECK(!l.valid && l.want && l.retries == 1 && l.deadline == t + SECOND);
    int64_t d1 = l.deadline;
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, d1 - 1, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, d1, false) == BT_ACT_CONNECT);

    t = d1 + 1;
    CHECK(bt_link_step(&l, BT_LINK_DOWN, A, t, false) == BT_ACT_NONE);
    CHECK(!l.valid && l.retries == 2 && l.deadline == t + 2 * SECOND);
    int64_t d2 = l.deadline;
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, d2 - 1, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, d2, false) == BT_ACT_CONNECT);

    t = d2 + 1;
    CHECK(bt_link_step(&l, BT_LINK_DOWN, A, t, false) == BT_ACT_NONE);
    CHECK(!l.valid && l.retries == 3 && l.deadline == t + 4 * SECOND);
    int64_t d3 = l.deadline;
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, d3 - 1, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, d3, false) == BT_ACT_CONNECT);

    t = d3 + 1;
    CHECK(bt_link_step(&l, BT_LINK_DOWN, A, t, false) == BT_ACT_NONE);
    CHECK(!l.valid && !l.want && l.blocked && l.retries == 3 && l.recover);
    bt_link_t slow=l, cancel=l, late=l;
    CHECK(bt_link_step(&late,BT_LINK_UP,B,t+1,false)==BT_ACT_REJECT);
    CHECK(bt_link_step(&late,BT_LINK_UP,A,t+2,false)==BT_ACT_READY);
    CHECK(!late.recover && late.connected && !late.blocked);
    CHECK(bt_link_step(&cancel,BT_LINK_CANCEL,NULL,t+1,false)==BT_ACT_NONE);
    CHECK(bt_link_step(&cancel,BT_LINK_TICK,NULL,t+90*SECOND,false)==BT_ACT_NONE);
    CHECK(bt_link_step(&cancel,BT_LINK_UP,A,t+91*SECOND,false)==BT_ACT_REJECT);
    int64_t at=t;
    for (int i=0;i<3;i++) {
        at+=(15*SECOND)<<i;
        CHECK(bt_link_step(&slow,BT_LINK_TICK,NULL,at-1,false)==BT_ACT_NONE);
        CHECK(bt_link_step(&slow,BT_LINK_TICK,NULL,at,true)==BT_ACT_NONE);
        CHECK(bt_link_step(&slow,BT_LINK_TICK,NULL,at,false)==BT_ACT_CONNECT);
        at+=SECOND;
        CHECK(bt_link_step(&slow,BT_LINK_DOWN,A,at,false)==(i<2?BT_ACT_NONE:BT_ACT_FAILED));
    }
    CHECK(!slow.recover && !slow.want);

    /* Another target clears blocked/retries and bypasses the old backoff. */
    t += SECOND;
    CHECK(bt_link_step(&l, BT_LINK_SELECT, B, t, false) == BT_ACT_CONNECT);
    CHECK(l.valid && l.want && !l.blocked && l.retries == 0 && same_addr(l.active, B));
    t += SECOND;
    CHECK(bt_link_step(&l, BT_LINK_CONNECT_ERROR, NULL, t, false) == BT_ACT_NONE);
    CHECK(!l.valid && l.retries == 1 && l.deadline == t + SECOND);
    t += 1000;
    CHECK(bt_link_step(&l, BT_LINK_SELECT, C, t, false) == BT_ACT_CONNECT);
    CHECK(l.valid && l.retries == 0 && !l.blocked && same_addr(l.active, C));
    CHECK(l.deadline == t + 18 * SECOND);
}

static void test_timeouts_and_quarantine(void)
{
    bt_link_t l = {0};
    const int64_t t0 = 100 * SECOND;

    CHECK(bt_link_step(&l, BT_LINK_SELECT, A, t0, false) == BT_ACT_CONNECT);
    int64_t deadline = l.deadline;
    CHECK(deadline == t0 + 18 * SECOND);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, deadline - 1, false) == BT_ACT_NONE);
    CHECK(!l.closing && !l.connected && l.close_attempts == 0);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, deadline, false) == BT_ACT_DISCONNECT);
    CHECK(l.valid && l.closing && !l.connected && l.want);
    CHECK(l.close_attempts == 1 && l.deadline == deadline + 5 * SECOND);
    int64_t close1 = l.deadline;

    /* CONNECT_ERROR is ignored while the disconnect is in flight. */
    CHECK(bt_link_step(&l, BT_LINK_CONNECT_ERROR, NULL, deadline + 1, false) == BT_ACT_NONE);
    CHECK(l.closing && l.valid && l.close_attempts == 1 && l.deadline == close1);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, close1 - 1, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, close1, false) == BT_ACT_DISCONNECT);
    CHECK(l.close_attempts == 2 && l.deadline == close1 + 5 * SECOND);
    int64_t close2 = l.deadline;
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, close2, false) == BT_ACT_DISCONNECT);
    CHECK(l.close_attempts == 3 && l.deadline == close2 + 5 * SECOND);
    int64_t close3 = l.deadline;
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, close3 - 1, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, close3, false) == BT_ACT_FAILED);
    CHECK(l.valid && l.closing && !l.connected && l.stalled && l.blocked);
    CHECK(!l.want && l.close_attempts == 3);

    /* Quarantined link ignores ticks, inbound and CANCEL. */
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, close3 + SECOND, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&l, BT_LINK_UP, A, close3 + 1, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&l, BT_LINK_UP, B, close3 + 1, false) == BT_ACT_REJECT);
    CHECK(bt_link_step(&l, BT_LINK_CANCEL, NULL, close3 + 1, false) == BT_ACT_NONE);
    CHECK(l.stalled && l.blocked && l.close_attempts == 3 && l.valid);

    /* A late DOWN clears quarantine state, but keeps the user block. */
    CHECK(bt_link_step(&l, BT_LINK_DOWN, A, close3 + 2, false) == BT_ACT_NONE);
    CHECK(!l.valid && !l.closing && !l.stalled && !l.want && l.blocked);
    CHECK(l.close_attempts == 0);
    CHECK(bt_link_step(&l, BT_LINK_UP, A, close3 + 3, false) == BT_ACT_REJECT);
    CHECK(!l.valid && l.blocked);

    int64_t retry_t = close3 + 4;
    CHECK(bt_link_step(&l, BT_LINK_SELECT, A, retry_t, false) == BT_ACT_CONNECT);
    CHECK(l.valid && l.want && !l.blocked && !l.stalled && l.retries == 0);
    CHECK(l.deadline == retry_t + 18 * SECOND);
    CHECK(bt_link_step(&l, BT_LINK_UP, A, retry_t + 1, false) == BT_ACT_READY);
    CHECK(l.connected && l.retries == 0);
    /* A connected link has no 18 s timeout. */
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, retry_t + 100 * SECOND, false) == BT_ACT_NONE);
    CHECK(l.connected && l.valid);

    /* SELECT while stalled is the manual-retry path: it clears quarantine. */
    bt_link_t manual = {0};
    const int64_t s = 500 * SECOND;
    CHECK(drive_to_stall(&manual, s));
    int64_t select_t = s + 34 * SECOND;
    CHECK(bt_link_step(&manual, BT_LINK_SELECT, B, select_t, false) == BT_ACT_DISCONNECT);
    CHECK(manual.valid && manual.want && !manual.stalled && !manual.blocked);
    CHECK(manual.closing && !manual.connected && manual.close_attempts == 1);
    CHECK(same_addr(manual.active, A) && same_addr(manual.target, B));
    CHECK(manual.deadline == select_t + 5 * SECOND && manual.retries == 0);
    CHECK(bt_link_step(&manual, BT_LINK_DOWN, A, select_t + 1, false) == BT_ACT_NONE);
    CHECK(!manual.valid && manual.want && manual.deadline == select_t + 1 + 300000);
    int64_t dial = manual.deadline;
    CHECK(bt_link_step(&manual, BT_LINK_TICK, NULL, dial - 1, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&manual, BT_LINK_TICK, NULL, dial, false) == BT_ACT_CONNECT);
    CHECK(manual.valid && same_addr(manual.active, B));
}

static void test_disconnect_error(void)
{
    bt_link_t l = {0};

    CHECK(bt_link_step(&l, BT_LINK_SELECT, A, 0, false) == BT_ACT_CONNECT);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, 18 * SECOND, false) == BT_ACT_DISCONNECT);
    CHECK(l.close_attempts == 1 && l.deadline == 23 * SECOND);

    /* A disconnect error retries the close one second later, not at 23 s. */
    int64_t err_t = 22 * SECOND + 500000;
    CHECK(bt_link_step(&l, BT_LINK_DISCONNECT_ERROR, NULL, err_t, false) == BT_ACT_NONE);
    CHECK(l.closing && l.close_attempts == 1 && l.deadline == err_t + SECOND);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, 23 * SECOND, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, err_t + SECOND, false) == BT_ACT_DISCONNECT);
    CHECK(l.close_attempts == 2 && l.deadline == err_t + SECOND + 5 * SECOND);

    /* Errors are ignored once connected. */
    bt_link_t c = {0};
    CHECK(bt_link_step(&c, BT_LINK_SELECT, A, 0, false) == BT_ACT_CONNECT);
    CHECK(bt_link_step(&c, BT_LINK_UP, A, 1, false) == BT_ACT_READY);
    int64_t connected_deadline = c.deadline;
    CHECK(bt_link_step(&c, BT_LINK_CONNECT_ERROR, NULL, SECOND, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&c, BT_LINK_DISCONNECT_ERROR, NULL, SECOND, false) == BT_ACT_NONE);
    CHECK(c.connected && c.valid && !c.closing && c.retries == 0);
    CHECK(c.deadline == connected_deadline);
}

static void test_inbound_accept_and_close(void)
{
    bt_link_t l = {0};
    const int64_t t0 = 10 * SECOND;

    /* Unsolicited CONNECTING is adopted, then UP completes it. */
    CHECK(bt_link_step(&l, BT_LINK_CONNECTING, A, t0, false) == BT_ACT_NONE);
    CHECK(l.valid && l.want && same_addr(l.active, A) && same_addr(l.target, A));
    CHECK(!l.connected && !l.closing && !l.blocked && !l.stalled);
    CHECK(l.deadline == t0 + 18 * SECOND && l.retries == 0 && l.close_attempts == 0);
    int64_t deadline = l.deadline;
    CHECK(bt_link_step(&l, BT_LINK_UP, A, t0 + SECOND, false) == BT_ACT_READY);
    CHECK(l.connected && l.valid && l.want && !l.closing && l.retries == 0);
    CHECK(l.deadline == deadline);
    CHECK(bt_link_step(&l, BT_LINK_UP, A, t0 + 2 * SECOND, false) == BT_ACT_NONE);
    CHECK(l.connected);

    /* A peer-initiated CLOSING starts the 5 s close watchdog. */
    int64_t t_close = t0 + 3 * SECOND;
    CHECK(bt_link_step(&l, BT_LINK_CLOSING, A, t_close, false) == BT_ACT_NONE);
    CHECK(l.valid && l.want && l.closing && !l.connected && l.close_attempts == 0);
    CHECK(l.deadline == t_close + 5 * SECOND);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, t_close + 5 * SECOND - 1, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, t_close + 5 * SECOND, false) == BT_ACT_DISCONNECT);
    CHECK(l.close_attempts == 1 && l.deadline == t_close + 10 * SECOND && l.closing);

    CHECK(bt_link_step(&l, BT_LINK_DOWN, A, t_close + 6 * SECOND, false) == BT_ACT_NONE);
    CHECK(!l.valid && !l.closing && !l.connected && l.want && l.retries == 1);
    CHECK(l.deadline == t_close + 7 * SECOND);

    /* A direct idle UP accepts and resets retries. */
    bt_link_t up = {0};
    CHECK(bt_link_step(&up, BT_LINK_UP, B, 0, false) == BT_ACT_READY);
    CHECK(up.valid && up.want && up.connected);
    CHECK(same_addr(up.active, B) && same_addr(up.target, B));
    CHECK(up.deadline == 18 * SECOND && up.retries == 0 && up.close_attempts == 0);
}

static void test_inbound_rejections(void)
{
    bt_link_t blk = {0};
    CHECK(bt_link_step(&blk, BT_LINK_CANCEL, NULL, 0, false) == BT_ACT_NONE);
    CHECK(blk.blocked && !blk.want && !blk.valid);
    CHECK(bt_link_step(&blk, BT_LINK_CONNECTING, A, 1, false) == BT_ACT_NONE);
    CHECK(!blk.valid && blk.blocked);
    CHECK(bt_link_step(&blk, BT_LINK_UP, A, 1, false) == BT_ACT_REJECT);
    CHECK(!blk.valid && blk.blocked);

    /* While retrying B, an inbound A must not hijack the target or state. */
    bt_link_t l = {0};
    CHECK(bt_link_step(&l, BT_LINK_SELECT, B, 0, false) == BT_ACT_CONNECT);
    int64_t t = SECOND;
    CHECK(bt_link_step(&l, BT_LINK_CONNECT_ERROR, NULL, t, false) == BT_ACT_NONE);
    CHECK(!l.valid && l.want && l.retries == 1 && l.deadline == t + SECOND && !l.blocked);
    int64_t d = l.deadline;
    CHECK(bt_link_step(&l, BT_LINK_CONNECTING, A, t + 1, false) == BT_ACT_NONE);
    CHECK(!l.valid && l.want && l.retries == 1 && l.deadline == d);
    CHECK(same_addr(l.active, B) && same_addr(l.target, B));
    CHECK(bt_link_step(&l, BT_LINK_UP, A, t + 2, false) == BT_ACT_REJECT);
    CHECK(!l.valid && l.want && l.retries == 1 && l.deadline == d);

    /* A late UP for the requested target is accepted before the retry tick. */
    CHECK(bt_link_step(&l, BT_LINK_UP, B, d, false) == BT_ACT_READY);
    CHECK(l.valid && l.connected && l.want && l.retries == 0);
    CHECK(same_addr(l.active, B) && l.deadline == d + 18 * SECOND);
    CHECK(bt_link_step(&l, BT_LINK_UP, C, d + 1, false) == BT_ACT_REJECT);
    CHECK(bt_link_step(&l, BT_LINK_DOWN, C, d + 1, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&l, BT_LINK_CLOSING, C, d + 1, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&l, BT_LINK_CONNECTING, C, d + 1, false) == BT_ACT_NONE);
    CHECK(l.connected && l.valid && l.retries == 0 && l.deadline == d + 18 * SECOND);

    /* Inbound CLOSING/DOWN without an active link are ignored, not adopted. */
    bt_link_t idle = {0};
    CHECK(bt_link_step(&idle, BT_LINK_CLOSING, A, 0, false) == BT_ACT_NONE);
    CHECK(!idle.valid && idle.deadline == 0);
    CHECK(bt_link_step(&idle, BT_LINK_DOWN, A, 0, false) == BT_ACT_NONE);
    CHECK(!idle.valid && idle.deadline == 0);
}

static void test_null_and_invalid_events(void)
{
    bt_link_t l = {0};

    CHECK(bt_link_step(&l, BT_LINK_SELECT, NULL, 0, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&l, BT_LINK_CONNECTING, NULL, 0, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&l, BT_LINK_UP, NULL, 0, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&l, BT_LINK_CLOSING, NULL, 0, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&l, BT_LINK_DOWN, NULL, 0, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&l, BT_LINK_TICK, NULL, 0, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&l, BT_LINK_CONNECT_ERROR, NULL, 0, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&l, BT_LINK_DISCONNECT_ERROR, NULL, 0, false) == BT_ACT_NONE);
    CHECK(!l.valid && !l.want && !l.connected && !l.closing && !l.blocked && !l.stalled);
    CHECK(l.deadline == 0 && l.retries == 0 && l.close_attempts == 0);

    CHECK(bt_link_step(&l, BT_LINK_CANCEL, NULL, 0, false) == BT_ACT_NONE);
    CHECK(l.blocked && !l.want && !l.valid);

    bt_link_t z = {0};
    CHECK(bt_link_step(&z, BT_LINK_DOWN, A, 0, false) == BT_ACT_NONE);
    CHECK(bt_link_step(&z, BT_LINK_CLOSING, A, 0, false) == BT_ACT_NONE);
    CHECK(!z.valid && z.deadline == 0);
}

static void test_perf_rates(void)
{
    /* Zero interval and zero delta are always zero, never a divide/round path. */
    CHECK(perf_rate(0, 0, 10) == 0);
    CHECK(perf_rate(UINT32_MAX, 0, 100) == 0);
    CHECK(perf_rate(0, 1000000, 10) == 0);

    /* FPS is kept in tenths (scale 10), byte rates use scale 1. */
    CHECK(perf_rate(60, 1000000, 10) == 600);
    CHECK(perf_rate(1024, 1000000, 1) == 1024);
    CHECK(perf_rate(3, 1000000, 100) == 300);

    /* Rounding adds half of the sample interval. */
    CHECK(perf_rate(1, 3, 1) == 333333);
    CHECK(perf_rate(2, 3, 1) == 666667);
    CHECK(perf_rate(1, 6, 1) == 166667);

    /* A 32-bit counter wrap between samples gives the real 15-unit delta. */
    uint32_t before = UINT32_MAX - 9u;
    uint32_t after = 5u;
    uint32_t delta = after - before;
    CHECK(delta == 15u);
    CHECK(perf_rate(delta, 1500000u, 1u) == 10u);

    /* Max uint32 deltas use 64-bit intermediate math and fit the result. */
    CHECK(perf_rate(UINT32_MAX, UINT32_MAX, 100u) == 100000000u);
    CHECK(perf_rate(UINT32_MAX, UINT32_MAX, 1000u) == 1000000000u);
    CHECK(perf_rate(UINT32_MAX, 1000000000u, 1u) == 4294967u);

    /* Busy guards reject zero and over-elapsed idle samples without wrap. */
    CHECK(perf_busy(0, 0) == 0);
    CHECK(perf_busy(UINT32_MAX, 0) == 0);
    CHECK(perf_busy(0, 1000000) == 100);
    CHECK(perf_busy(500000, 1000000) == 50);
    CHECK(perf_busy(300000, 1200000) == 75);
    CHECK(perf_busy(999999, 1000000) == 0);
    CHECK(perf_busy(UINT32_MAX/2, UINT32_MAX) == 50);
    CHECK(perf_busy(1000000, 1000000) == 0);
    CHECK(perf_busy(1000001, 1000000) == 0);
    CHECK(perf_busy(UINT32_MAX, UINT32_MAX) == 0);
    CHECK(perf_busy(1, UINT32_MAX) == 100);
}

int main(void)
{
    RUN(test_switch_stale_and_handover);
    RUN(test_retarget_while_closing);
    RUN(test_cancel);
    RUN(test_scan_gate);
    RUN(test_retry_boundaries_connect_error);
    RUN(test_retry_boundaries_down_and_reset);
    RUN(test_timeouts_and_quarantine);
    RUN(test_disconnect_error);
    RUN(test_inbound_accept_and_close);
    RUN(test_inbound_rejections);
    RUN(test_null_and_invalid_events);
    RUN(test_perf_rates);

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    puts("PASS phase2: bt_link switch/stale/cancel/scan/retry/timeout/inbound + perf wrap/rounding");
    return 0;
}
