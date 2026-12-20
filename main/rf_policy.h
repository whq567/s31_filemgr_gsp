#pragma once
#include <stdbool.h>

// Single-threshold helper kept for existing callers.
static inline bool rf_reduce(int rssi, bool reduced, bool *previous_strong)
{
    bool strong = rssi < 0 && rssi >= -60;
    bool next = reduced ? (rssi < 0 && rssi > -67) : strong && *previous_strong;
    *previous_strong = strong;
    return next;
}

enum rf_policy_level {
    RF_POLICY_FULL = 0,
    RF_POLICY_14_DBM,
    RF_POLICY_8_5_DBM,
    RF_POLICY_5_DBM,
    RF_POLICY_LEVEL_COUNT
};

// Driver TX limits are in quarter-dBm.
enum {
    RF_POLICY_CAP_14_DBM = 14 * 4,
    RF_POLICY_CAP_8_5_DBM = 34,
    RF_POLICY_CAP_5_DBM = 5 * 4
};

typedef struct {
    unsigned level;
    bool previous_strong;
} rf_policy_t;

// Never request more than the driver limit captured before any reduction.
static inline int rf_policy_cap(unsigned level, int original)
{
    int cap;
    switch (level) {
    case RF_POLICY_14_DBM: cap = RF_POLICY_CAP_14_DBM; break;
    case RF_POLICY_8_5_DBM: cap = RF_POLICY_CAP_8_5_DBM; break;
    case RF_POLICY_5_DBM: cap = RF_POLICY_CAP_5_DBM; break;
    default: return original;
    }
    return cap < original ? cap : original;
}

// Two valid strong samples per tier step down; one weak sample can step up
// several tiers. Invalid samples restore the original limit.
static inline unsigned rf_policy_step(rf_policy_t *policy, int rssi)
{
    static const int enter_rssi[] = { -60, -50, -40 };
    static const int exit_rssi[] = { -67, -56, -46 };

    if (policy->level >= RF_POLICY_LEVEL_COUNT) {
        policy->level = RF_POLICY_FULL;
        policy->previous_strong = false;
    }
    if (rssi >= 0) {
        policy->level = RF_POLICY_FULL;
        policy->previous_strong = false;
        return policy->level;
    }

    while (policy->level > RF_POLICY_FULL &&
           rssi <= exit_rssi[policy->level - 1]) {
        --policy->level;
        policy->previous_strong = false;
    }

    if (policy->level == RF_POLICY_5_DBM) {
        policy->previous_strong = false;
    } else if (rssi >= enter_rssi[policy->level]) {
        if (policy->previous_strong) {
            ++policy->level;
            policy->previous_strong = false;
        } else {
            policy->previous_strong = true;
        }
    } else {
        policy->previous_strong = false;
    }
    return policy->level;
}
