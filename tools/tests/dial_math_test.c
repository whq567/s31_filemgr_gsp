#include "dial_math.h"

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

static dial_time_t make_time(int year, int month, int day,
                             int hour, int minute, int second)
{
    dial_time_t t;
    t.year = year;
    t.month = month;
    t.day = day;
    t.hour = hour;
    t.minute = minute;
    t.second = second;
    return t;
}

static bool same_time(const dial_time_t *a, const dial_time_t *b)
{
    return a->year == b->year && a->month == b->month && a->day == b->day &&
           a->hour == b->hour && a->minute == b->minute &&
           a->second == b->second;
}

static bool test_is_leap_year(int year)
{
    return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

static int test_days_in_month(int year, int month)
{
    static const int days[12] = {
        31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
    };

    if (month == 2 && test_is_leap_year(year)) {
        return 29;
    }
    return days[month - 1];
}

static void expect_adjust(dial_time_t before, int field, int step,
                          dial_time_t expected)
{
    dial_time_t t = before;
    dial_adjust(&t, field, step);
    assert(same_time(&t, &expected));
}

static void expect_angles(dial_time_t t, int expected_h,
                          int expected_m, int expected_s)
{
    int h = -1;
    int m = -1;
    int s = -1;

    dial_angles(&t, &h, &m, &s);
    assert(h == expected_h);
    assert(m == expected_m);
    assert(s == expected_s);
}

static void test_epoch_known_values(void)
{
    dial_time_t t;
    dial_time_t expected;
    dial_time_t out;
    int64_t utc = 0;

    t = make_time(2024, 1, 1, 0, 0, 0);
    assert(dial_to_epoch(&t, &utc));
    assert(utc == INT64_C(1704038400));

    t = make_time(2024, 1, 1, 8, 0, 0);
    assert(dial_to_epoch(&t, &utc));
    assert(utc == INT64_C(1704067200));

    t = make_time(2024, 3, 1, 0, 30, 0);
    assert(dial_to_epoch(&t, &utc));
    assert(utc == INT64_C(1709224200));

    t = make_time(2024, 2, 29, 23, 59, 59);
    assert(dial_to_epoch(&t, &utc));
    assert(utc == INT64_C(1709222399));

    t = make_time(2099, 12, 31, 23, 59, 59);
    assert(dial_to_epoch(&t, &utc));
    assert(utc == INT64_C(4102415999));

    assert(dial_from_epoch(INT64_C(1704038400), &out));
    expected = make_time(2024, 1, 1, 0, 0, 0);
    assert(same_time(&out, &expected));

    assert(dial_from_epoch(INT64_C(1704067200), &out));
    expected = make_time(2024, 1, 1, 8, 0, 0);
    assert(same_time(&out, &expected));

    /* 2024-02-29 16:30 UTC is 2024-03-01 00:30 in Beijing. */
    assert(dial_from_epoch(INT64_C(1709224200), &out));
    expected = make_time(2024, 3, 1, 0, 30, 0);
    assert(same_time(&out, &expected));

    assert(dial_from_epoch(INT64_C(1709222399), &out));
    expected = make_time(2024, 2, 29, 23, 59, 59);
    assert(same_time(&out, &expected));

    /* 2024-12-31 16:00 UTC is 2025-01-01 00:00 in Beijing. */
    assert(dial_from_epoch(INT64_C(1735660800), &out));
    expected = make_time(2025, 1, 1, 0, 0, 0);
    assert(same_time(&out, &expected));

    assert(dial_from_epoch(INT64_C(4102415999), &out));
    expected = make_time(2099, 12, 31, 23, 59, 59);
    assert(same_time(&out, &expected));
}

static void test_epoch_boundaries(void)
{
    dial_time_t out;
    dial_time_t sentinel = make_time(2030, 5, 6, 7, 8, 9);
    int64_t utc = 0;
    dial_time_t t;

    out = sentinel;
    assert(!dial_from_epoch(INT64_C(1704038399), &out));
    assert(same_time(&out, &sentinel));

    out = sentinel;
    assert(!dial_from_epoch(INT64_C(4102416000), &out));
    assert(same_time(&out, &sentinel));

    out = sentinel;
    assert(!dial_from_epoch(INT64_MIN, &out));
    assert(same_time(&out, &sentinel));

    out = sentinel;
    assert(!dial_from_epoch(INT64_MAX, &out));
    assert(same_time(&out, &sentinel));

    assert(!dial_from_epoch(INT64_C(1704038400), NULL));

    t = make_time(2023, 12, 31, 23, 59, 59);
    utc = INT64_C(12345);
    assert(!dial_to_epoch(&t, &utc));
    assert(utc == INT64_C(12345));

    t = make_time(2100, 1, 1, 0, 0, 0);
    utc = INT64_C(12345);
    assert(!dial_to_epoch(&t, &utc));
    assert(utc == INT64_C(12345));

    t = make_time(2024, 1, 1, 0, 0, 0);
    assert(!dial_to_epoch(&t, NULL));
    assert(!dial_to_epoch(NULL, &utc));
}

static void test_epoch_invalid_dates(void)
{
    static const dial_time_t invalid[] = {
        { 2024, 0, 1, 0, 0, 0 },
        { 2024, 13, 1, 0, 0, 0 },
        { 2024, 1, 0, 0, 0, 0 },
        { 2024, 1, 32, 0, 0, 0 },
        { 2024, 4, 31, 0, 0, 0 },
        { 2025, 2, 29, 0, 0, 0 },
        { 2099, 2, 29, 0, 0, 0 },
        { 2024, 1, 1, 24, 0, 0 },
        { 2024, 1, 1, -1, 0, 0 },
        { 2024, 1, 1, 0, 60, 0 },
        { 2024, 1, 1, 0, -1, 0 },
        { 2024, 1, 1, 0, 0, 60 },
        { 2024, 1, 1, 0, 0, -1 }
    };
    size_t i;

    for (i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        int64_t utc = INT64_C(777);
        assert(!dial_to_epoch(&invalid[i], &utc));
        assert(utc == INT64_C(777));
    }
}

static void test_epoch_roundtrips(void)
{
    int year;
    int month;
    int day;

    for (year = 2024; year <= 2099; ++year) {
        for (month = 1; month <= 12; ++month) {
            int last_day = test_days_in_month(year, month);
            for (day = 1; day <= last_day; ++day) {
                dial_time_t t = make_time(year, month, day, 12, 34, 56);
                dial_time_t out;
                int64_t utc;

                assert(dial_to_epoch(&t, &utc));
                assert(dial_from_epoch(utc, &out));
                assert(same_time(&t, &out));
            }
        }
    }
}

static void test_adjust_wrap_and_clip(void)
{
    expect_adjust(make_time(2099, 12, 31, 23, 59, 45), 0, 1,
                  make_time(2024, 12, 31, 23, 59, 0));
    expect_adjust(make_time(2024, 1, 1, 0, 0, 45), 0, -1,
                  make_time(2099, 1, 1, 0, 0, 0));
    expect_adjust(make_time(2024, 2, 29, 12, 34, 56), 0, 1,
                  make_time(2025, 2, 28, 12, 34, 0));
    expect_adjust(make_time(2024, 2, 29, 12, 34, 56), 0, -1,
                  make_time(2099, 2, 28, 12, 34, 0));
    expect_adjust(make_time(2096, 2, 29, 1, 2, 3), 0, 1,
                  make_time(2097, 2, 28, 1, 2, 0));

    expect_adjust(make_time(2099, 12, 31, 23, 59, 59), 1, 1,
                  make_time(2099, 1, 31, 23, 59, 0));
    expect_adjust(make_time(2024, 1, 31, 12, 34, 56), 1, -1,
                  make_time(2024, 12, 31, 12, 34, 0));
    expect_adjust(make_time(2024, 1, 31, 12, 34, 56), 1, 1,
                  make_time(2024, 2, 29, 12, 34, 0));
    expect_adjust(make_time(2025, 1, 31, 12, 34, 56), 1, 1,
                  make_time(2025, 2, 28, 12, 34, 0));
    expect_adjust(make_time(2024, 3, 31, 1, 2, 3), 1, -1,
                  make_time(2024, 2, 29, 1, 2, 0));
    expect_adjust(make_time(2024, 3, 31, 1, 2, 3), 1, 1,
                  make_time(2024, 4, 30, 1, 2, 0));

    expect_adjust(make_time(2024, 2, 29, 12, 34, 56), 2, 1,
                  make_time(2024, 2, 1, 12, 34, 0));
    expect_adjust(make_time(2024, 2, 1, 12, 34, 56), 2, -1,
                  make_time(2024, 2, 29, 12, 34, 0));
    expect_adjust(make_time(2024, 1, 31, 23, 59, 45), 2, 1,
                  make_time(2024, 1, 1, 23, 59, 0));
    expect_adjust(make_time(2025, 4, 30, 6, 7, 8), 2, 1,
                  make_time(2025, 4, 1, 6, 7, 0));

    expect_adjust(make_time(2024, 1, 15, 23, 59, 45), 3, 1,
                  make_time(2024, 1, 15, 0, 59, 0));
    expect_adjust(make_time(2024, 1, 15, 0, 0, 45), 3, -1,
                  make_time(2024, 1, 15, 23, 0, 0));
    expect_adjust(make_time(2024, 1, 15, 12, 59, 45), 4, 1,
                  make_time(2024, 1, 15, 12, 0, 0));
    expect_adjust(make_time(2024, 1, 15, 12, 0, 45), 4, -1,
                  make_time(2024, 1, 15, 12, 59, 0));
}

static void test_adjust_invalid(void)
{
    dial_time_t original = make_time(2024, 2, 29, 12, 34, 56);
    dial_time_t t = original;
    dial_time_t invalid = make_time(2025, 2, 29, 12, 34, 56);

    dial_adjust(NULL, 0, 1);

    dial_adjust(&t, -1, 1);
    assert(same_time(&t, &original));
    dial_adjust(&t, 5, 1);
    assert(same_time(&t, &original));
    dial_adjust(&t, 0, 0);
    assert(same_time(&t, &original));
    dial_adjust(&t, 0, 2);
    assert(same_time(&t, &original));
    dial_adjust(&t, 0, -2);
    assert(same_time(&t, &original));

    t = invalid;
    dial_adjust(&t, 0, 1);
    assert(same_time(&t, &invalid));
}

static void test_angles(void)
{
    int hour;
    int minute;
    int second;
    int h;
    int m;
    int s;
    dial_time_t t;

    expect_angles(make_time(2024, 1, 1, 12, 0, 0), 0, 0, 0);
    expect_angles(make_time(2024, 1, 1, 0, 0, 0), 0, 0, 0);
    expect_angles(make_time(2024, 1, 1, 3, 0, 0), 900, 0, 0);
    expect_angles(make_time(2024, 1, 1, 3, 30, 0), 1050, 1800, 0);
    expect_angles(make_time(2024, 1, 1, 6, 15, 30), 1877, 930, 1800);
    expect_angles(make_time(2024, 1, 1, 9, 45, 12), 2926, 2712, 720);
    expect_angles(make_time(2024, 1, 1, 1, 2, 3), 310, 123, 180);
    expect_angles(make_time(2024, 1, 1, 23, 59, 59), 3599, 3599, 3540);
    expect_angles(make_time(2024, 1, 1, 12, 59, 59), 299, 3599, 3540);
    expect_angles(make_time(2024, 1, 1, 12, 30, 0), 150, 1800, 0);

    for (hour = 0; hour < 24; ++hour) {
        for (minute = 0; minute < 60; ++minute) {
            for (second = 0; second < 60; ++second) {
                t = make_time(2024, 1, 1, hour, minute, second);
                dial_angles(&t, &h, &m, &s);
                assert(h >= 0 && h < 3600);
                assert(m == (minute * 60 + second) % 3600);
                assert(s == (second * 60) % 3600);
            }
        }
    }

    t = make_time(2024, 1, 1, 6, 15, 30);
    h = 111;
    m = 222;
    s = 333;
    dial_angles(NULL, &h, &m, &s);
    assert(h == 111 && m == 222 && s == 333);

    dial_angles(&t, NULL, &m, &s);
    assert(h == 111 && m == 222 && s == 333);
    dial_angles(&t, &h, NULL, &s);
    assert(h == 111 && m == 222 && s == 333);
    dial_angles(&t, &h, &m, NULL);
    assert(h == 111 && m == 222 && s == 333);

    t.hour = 24;
    dial_angles(&t, &h, &m, &s);
    assert(h == 111 && m == 222 && s == 333);
}

int main(void)
{
    test_epoch_known_values();
    test_epoch_boundaries();
    test_epoch_invalid_dates();
    test_epoch_roundtrips();
    test_adjust_wrap_and_clip();
    test_adjust_invalid();
    test_angles();

    puts("dial_math tests OK");
    return 0;
}
