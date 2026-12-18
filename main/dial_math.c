#include "dial_math.h"

#include <stddef.h>

#define DIAL_MIN_YEAR 2024
#define DIAL_MAX_YEAR 2099
#define DIAL_UTC_OFFSET_SECONDS INT64_C(28800)

static bool dial_is_leap_year(int year)
{
    return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

static int dial_days_in_month(int year, int month)
{
    static const int days[12] = {
        31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
    };

    if (month == 2 && dial_is_leap_year(year)) {
        return 29;
    }
    return days[month - 1];
}

static bool dial_valid_time(const dial_time_t *t)
{
    if (t == NULL) {
        return false;
    }
    if (t->year < DIAL_MIN_YEAR || t->year > DIAL_MAX_YEAR) {
        return false;
    }
    if (t->month < 1 || t->month > 12) {
        return false;
    }
    if (t->day < 1 || t->day > dial_days_in_month(t->year, t->month)) {
        return false;
    }
    if (t->hour < 0 || t->hour > 23) {
        return false;
    }
    if (t->minute < 0 || t->minute > 59) {
        return false;
    }
    if (t->second < 0 || t->second > 59) {
        return false;
    }
    return true;
}

/* Days since 1970-01-01 in the proleptic Gregorian calendar. */
static int64_t dial_days_from_civil(int year, int month, int day)
{
    int64_t y = (int64_t)year - (month <= 2 ? 1 : 0);
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned mp = (unsigned)(month > 2 ? month - 3 : month + 9);
    unsigned doy = (153u * mp + 2u) / 5u + (unsigned)day - 1u;
    unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;

    return era * 146097 + (int64_t)doe - 719468;
}

static void dial_civil_from_days(int64_t days, int *year, int *month, int *day)
{
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    int y = (int)((int64_t)yoe + era * 400);
    unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    int mp = (int)((5u * doy + 2u) / 153u);
    int d = (int)(doy - (153u * (unsigned)mp + 2u) / 5u + 1u);
    int m = mp + (mp < 10 ? 3 : -9);

    y += (m <= 2 ? 1 : 0);
    *year = y;
    *month = m;
    *day = d;
}

static int64_t dial_min_utc(void)
{
    return dial_days_from_civil(DIAL_MIN_YEAR, 1, 1) * INT64_C(86400) -
           DIAL_UTC_OFFSET_SECONDS;
}

static int64_t dial_max_utc(void)
{
    return dial_days_from_civil(DIAL_MAX_YEAR + 1, 1, 1) * INT64_C(86400) -
           DIAL_UTC_OFFSET_SECONDS - INT64_C(1);
}

bool dial_from_epoch(int64_t utc, dial_time_t *out)
{
    if (out == NULL || utc < dial_min_utc() || utc > dial_max_utc()) {
        return false;
    }

    int64_t local = utc + DIAL_UTC_OFFSET_SECONDS;
    int64_t days = local / INT64_C(86400);
    int64_t remainder = local % INT64_C(86400);
    int year, month, day;

    dial_civil_from_days(days, &year, &month, &day);

    int hour = (int)(remainder / INT64_C(3600));
    remainder %= INT64_C(3600);
    int minute = (int)(remainder / INT64_C(60));
    int second = (int)(remainder % INT64_C(60));

    dial_time_t value;
    value.year = year;
    value.month = month;
    value.day = day;
    value.hour = hour;
    value.minute = minute;
    value.second = second;

    if (!dial_valid_time(&value)) {
        return false;
    }
    *out = value;
    return true;
}

bool dial_to_epoch(const dial_time_t *t, int64_t *utc)
{
    if (utc == NULL || !dial_valid_time(t)) {
        return false;
    }

    int64_t days = dial_days_from_civil(t->year, t->month, t->day);
    int64_t result = days * INT64_C(86400) +
                     (int64_t)t->hour * INT64_C(3600) +
                     (int64_t)t->minute * INT64_C(60) +
                     (int64_t)t->second - DIAL_UTC_OFFSET_SECONDS;

    *utc = result;
    return true;
}

void dial_adjust(dial_time_t *t, int field, int step)
{
    if (t == NULL || field < 0 || field > 4 ||
        (step != 1 && step != -1) || !dial_valid_time(t)) {
        return;
    }

    if (field == 0) {
        int year = t->year + step;
        if (year > DIAL_MAX_YEAR) {
            year = DIAL_MIN_YEAR;
        } else if (year < DIAL_MIN_YEAR) {
            year = DIAL_MAX_YEAR;
        }
        t->year = year;
        int last_day = dial_days_in_month(t->year, t->month);
        if (t->day > last_day) {
            t->day = last_day;
        }
    } else if (field == 1) {
        int month = t->month + step;
        if (month > 12) {
            month = 1;
        } else if (month < 1) {
            month = 12;
        }
        t->month = month;
        int last_day = dial_days_in_month(t->year, t->month);
        if (t->day > last_day) {
            t->day = last_day;
        }
    } else if (field == 2) {
        int last_day = dial_days_in_month(t->year, t->month);
        int day = t->day + step;
        if (day > last_day) {
            day = 1;
        } else if (day < 1) {
            day = last_day;
        }
        t->day = day;
    } else if (field == 3) {
        t->hour = (t->hour + step + 24) % 24;
    } else {
        t->minute = (t->minute + step + 60) % 60;
    }

    t->second = 0;
}

void dial_angles(const dial_time_t *t, int *h, int *m, int *s)
{
    if (h == NULL || m == NULL || s == NULL || !dial_valid_time(t)) {
        return;
    }

    int hour = (t->hour % 12) * 300 + t->minute * 5 + t->second / 12;
    int minute = t->minute * 60 + t->second;
    int second = t->second * 60;

    *h = hour % 3600;
    *m = minute % 3600;
    *s = second % 3600;
}
