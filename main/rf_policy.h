#pragma once
#include <stdbool.h>

// Two strong samples to enter, one weak or invalid sample to leave.
static inline bool rf_reduce(int rssi, bool reduced, bool *previous_strong)
{
    bool strong = rssi < 0 && rssi >= -60;
    bool next = reduced ? (rssi < 0 && rssi > -67) : strong && *previous_strong;
    *previous_strong = strong;
    return next;
}
