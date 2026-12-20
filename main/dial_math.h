#ifndef DIAL_MATH_H
#define DIAL_MATH_H

#include <stdbool.h>
#include <stdint.h>

typedef struct { int year,month,day,hour,minute,second; } dial_time_t;

/* Convert a UTC Unix timestamp (int64_t) to Beijing time (UTC+8).
 * Only local years 2024..2099 are accepted. On failure, *out is untouched. */
bool dial_from_epoch(int64_t utc, dial_time_t *out);

/* Convert a Beijing local time (UTC+8) to a UTC Unix timestamp.
 * Only valid local dates/times in years 2024..2099 are accepted.
 * On failure, *utc is untouched. */
bool dial_to_epoch(const dial_time_t *t, int64_t *utc);

/* Adjust one field in place: 0=year, 1=month, 2=day, 3=hour, 4=minute.
 * step must be +1 or -1. Each field wraps within its own range; there is no
 * carry into a neighbouring field. Changing the year or month clips the day
 * to the last valid day of the resulting month. Seconds are always cleared.
 * Invalid arguments are ignored. */
void dial_adjust(dial_time_t *t, int field, int step);

/* Clock-hand angles clockwise from 12 o'clock, in tenths of a degree
 * (0..3599). The hour hand includes minute and second contributions; the
 * minute hand includes the second contribution. Fractional tenths are
 * truncated. Invalid arguments leave all outputs untouched. */
void dial_angles(const dial_time_t *t, int *h, int *m, int *s);

#endif
