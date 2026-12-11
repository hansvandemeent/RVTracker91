#ifndef WALL_CLOCK_H_
#define WALL_CLOCK_H_

#include <stdbool.h>
#include <stdint.h>

struct wall_clock_time {
	int year;
	int month;
	int day;
	int hour;
	int minute;
	int second;
	/* Local days since 1970-01-01; used to detect midnight. */
	int64_t day_index;
};

/* Synchronize from the LTE network: seconds since the Unix epoch in UTC
 * and the timezone offset in minutes east of UTC. */
void wall_clock_set(int64_t epoch_utc, int tz_offset_minutes);

/* The raw sync values; false until the first synchronization. */
bool wall_clock_get(int64_t *epoch_utc, int *tz_offset_minutes);

/* Current local wall time; false until the first synchronization. */
bool wall_clock_local(struct wall_clock_time *out);

/* Seconds since the Unix epoch for the given UTC civil date and time. */
int64_t wall_clock_epoch(int year, int month, int day,
			 int hour, int minute, int second);

#endif
