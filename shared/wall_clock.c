/* Wall clock synchronized from the LTE network, shared by both cores.
 * The nRF9160 reads the modem time and forwards it to the nRF52840 over
 * the inter-chip UART; both sides advance it from their own uptime. */
#include <zephyr/kernel.h>

#include "wall_clock.h"

static int64_t sync_epoch_utc;
static int64_t sync_uptime_ms;
static int tz_offset_min;
static bool synced;

void wall_clock_set(int64_t epoch_utc, int tz_offset_minutes)
{
	sync_epoch_utc = epoch_utc;
	sync_uptime_ms = k_uptime_get();
	tz_offset_min = tz_offset_minutes;
	synced = true;
}

bool wall_clock_get(int64_t *epoch_utc, int *tz_offset_minutes)
{
	if (!synced) return false;
	if (epoch_utc) *epoch_utc = sync_epoch_utc;
	if (tz_offset_minutes) *tz_offset_minutes = tz_offset_min;
	return true;
}

/* Howard Hinnant's civil_from_days: days since 1970-01-01 to calendar date. */
static void civil_from_days(int64_t days, int *year, int *month, int *day)
{
	int64_t z = days + 719468;
	int64_t era = (z >= 0 ? z : z - 146096) / 146097;
	uint32_t doe = (uint32_t)(z - era * 146097);
	uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	uint32_t mp = (5 * doy + 2) / 153;

	*day = (int)(doy - (153 * mp + 2) / 5 + 1);
	*month = (int)(mp < 10 ? mp + 3 : mp - 9);
	*year = (int)(yoe + era * 400 + (*month <= 2));
}

int64_t wall_clock_epoch(int year, int month, int day,
			 int hour, int minute, int second)
{
	int64_t y = year - (month <= 2);
	int64_t era = (y >= 0 ? y : y - 399) / 400;
	uint32_t yoe = (uint32_t)(y - era * 400);
	uint32_t doy = (153u * (uint32_t)(month > 2 ? month - 3 : month + 9) + 2) / 5 +
		       (uint32_t)day - 1;
	uint32_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;

	return (era * 146097 + (int64_t)doe - 719468) * 86400 +
	       hour * 3600 + minute * 60 + second;
}

bool wall_clock_local(struct wall_clock_time *out)
{
	if (!out || !synced) return false;

	int64_t now = sync_epoch_utc + (k_uptime_get() - sync_uptime_ms + 500) / 1000 +
		      (int64_t)tz_offset_min * 60;
	int64_t secs_of_day = now - now / 86400 * 86400;

	civil_from_days(now / 86400, &out->year, &out->month, &out->day);
	out->hour = (int)(secs_of_day / 3600);
	out->minute = (int)((secs_of_day / 60) % 60);
	out->second = (int)(secs_of_day % 60);
	out->day_index = now / 86400;
	return true;
}
