#include "rf_policy.h"
#include <assert.h>

static rf_policy_t policy_at(unsigned level)
{
    rf_policy_t policy = { level, false };
    return policy;
}

static void test_caps(void)
{
    assert(rf_policy_cap(RF_POLICY_FULL, 80) == 80);
    assert(rf_policy_cap(RF_POLICY_14_DBM, 80) == 56);
    assert(rf_policy_cap(RF_POLICY_8_5_DBM, 80) == 34);
    assert(rf_policy_cap(RF_POLICY_5_DBM, 80) == 20);

    for (int original = 0; original <= 84; ++original) {
        for (unsigned level = RF_POLICY_FULL;
             level < RF_POLICY_LEVEL_COUNT; ++level) {
            int cap = rf_policy_cap(level, original);
            assert(cap <= original);
        }
    }

    // A lower original limit must never be raised by a tier target.
    assert(rf_policy_cap(RF_POLICY_14_DBM, 50) == 50);
    assert(rf_policy_cap(RF_POLICY_8_5_DBM, 50) == 34);
    assert(rf_policy_cap(RF_POLICY_5_DBM, 50) == 20);
    assert(rf_policy_cap(RF_POLICY_14_DBM, 20) == 20);
    assert(rf_policy_cap(RF_POLICY_8_5_DBM, 20) == 20);
    assert(rf_policy_cap(RF_POLICY_5_DBM, 20) == 20);
    assert(rf_policy_cap(RF_POLICY_14_DBM, 12) == 12);
    assert(rf_policy_cap(RF_POLICY_8_5_DBM, 12) == 12);
    assert(rf_policy_cap(RF_POLICY_5_DBM, 12) == 12);
    assert(rf_policy_cap(RF_POLICY_5_DBM, 0) == 0);
}

static void test_entry_boundaries_and_recount(void)
{
    rf_policy_t p = policy_at(RF_POLICY_FULL);
    assert(rf_policy_step(&p, -61) == RF_POLICY_FULL);
    assert(rf_policy_step(&p, -60) == RF_POLICY_FULL);
    assert(rf_policy_step(&p, -60) == RF_POLICY_14_DBM);
    assert(rf_policy_step(&p, -51) == RF_POLICY_14_DBM);
    assert(rf_policy_step(&p, -50) == RF_POLICY_14_DBM);
    assert(rf_policy_step(&p, -50) == RF_POLICY_8_5_DBM);
    assert(rf_policy_step(&p, -41) == RF_POLICY_8_5_DBM);
    assert(rf_policy_step(&p, -40) == RF_POLICY_8_5_DBM);
    assert(rf_policy_step(&p, -40) == RF_POLICY_5_DBM);
    assert(rf_policy_step(&p, -40) == RF_POLICY_5_DBM);

    // Even a very strong link must walk one tier per two fresh samples.
    p = policy_at(RF_POLICY_FULL);
    assert(rf_policy_step(&p, -40) == RF_POLICY_FULL);
    assert(rf_policy_step(&p, -40) == RF_POLICY_14_DBM);
    assert(rf_policy_step(&p, -40) == RF_POLICY_14_DBM);
    assert(rf_policy_step(&p, -40) == RF_POLICY_8_5_DBM);
    assert(rf_policy_step(&p, -40) == RF_POLICY_8_5_DBM);
    assert(rf_policy_step(&p, -40) == RF_POLICY_5_DBM);
    assert(rf_policy_step(&p, -40) == RF_POLICY_5_DBM);

    p = policy_at(RF_POLICY_FULL);
    assert(rf_policy_step(&p, -60) == RF_POLICY_FULL);
    assert(rf_policy_step(&p, -61) == RF_POLICY_FULL);
    assert(rf_policy_step(&p, -60) == RF_POLICY_FULL);
    assert(rf_policy_step(&p, -60) == RF_POLICY_14_DBM);
}

static void test_exit_boundaries_and_cross_level(void)
{
    rf_policy_t p = policy_at(RF_POLICY_5_DBM);
    assert(rf_policy_step(&p, -45) == RF_POLICY_5_DBM);
    assert(rf_policy_step(&p, -46) == RF_POLICY_8_5_DBM);
    assert(rf_policy_step(&p, -55) == RF_POLICY_8_5_DBM);
    assert(rf_policy_step(&p, -56) == RF_POLICY_14_DBM);
    assert(rf_policy_step(&p, -66) == RF_POLICY_14_DBM);
    assert(rf_policy_step(&p, -67) == RF_POLICY_FULL);

    p = policy_at(RF_POLICY_5_DBM);
    assert(rf_policy_step(&p, -60) == RF_POLICY_14_DBM);
    p = policy_at(RF_POLICY_5_DBM);
    assert(rf_policy_step(&p, -70) == RF_POLICY_FULL);
    p = policy_at(RF_POLICY_8_5_DBM);
    assert(rf_policy_step(&p, -68) == RF_POLICY_FULL);

    // One weak sample exits; two fresh strong samples are needed to re-enter.
    p = policy_at(RF_POLICY_8_5_DBM);
    assert(rf_policy_step(&p, -56) == RF_POLICY_14_DBM);
    assert(rf_policy_step(&p, -50) == RF_POLICY_14_DBM);
    assert(rf_policy_step(&p, -50) == RF_POLICY_8_5_DBM);

    p = policy_at(RF_POLICY_14_DBM);
    assert(rf_policy_step(&p, -67) == RF_POLICY_FULL);
    assert(rf_policy_step(&p, -60) == RF_POLICY_FULL);
    assert(rf_policy_step(&p, -60) == RF_POLICY_14_DBM);
}

static void test_invalid_and_disconnect(void)
{
    rf_policy_t p = policy_at(RF_POLICY_5_DBM);
    unsigned level = rf_policy_step(&p, 0);
    assert(level == RF_POLICY_FULL);
    assert(rf_policy_cap(level, 80) == 80);

    p = policy_at(RF_POLICY_8_5_DBM);
    assert(rf_policy_step(&p, 1) == RF_POLICY_FULL);

    p = policy_at(RF_POLICY_FULL);
    assert(rf_policy_step(&p, -60) == RF_POLICY_FULL);
    assert(rf_policy_step(&p, 0) == RF_POLICY_FULL);
    assert(rf_policy_step(&p, -60) == RF_POLICY_FULL);
    assert(rf_policy_step(&p, -60) == RF_POLICY_14_DBM);
}

static void test_legacy_single_step(void)
{
    bool strong = false;
    assert(!rf_reduce(-34, false, &strong));
    assert(!rf_reduce(-61, false, &strong));
    assert(!rf_reduce(-60, false, &strong));
    assert(rf_reduce(-60, false, &strong));
    assert(rf_reduce(-66, true, &strong));
    assert(!rf_reduce(-67, true, &strong));
    assert(!rf_reduce(-34, false, &strong));
    assert(!rf_reduce(0, true, &strong));
    assert(!rf_reduce(-34, false, &strong));
    assert(!rf_reduce(-90, false, &strong));
}

int main(void)
{
    test_caps();
    test_entry_boundaries_and_recount();
    test_exit_boundaries_and_cross_level();
    test_invalid_and_disconnect();
    test_legacy_single_step();
    return 0;
}
