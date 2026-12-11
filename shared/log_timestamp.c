#include <stdint.h>
#include <zephyr/init.h>
#include <zephyr/logging/log_output.h>
#include <zephyr/logging/log_output_custom.h>

#include "wall_clock.h"

/* The nRF91 build overrides this to tag lines with the armed state;
 * elsewhere the marker is empty. */
__weak const char *log_armed_marker(void) { return ""; }

/* Wall-clock time once the LTE network provided it; before the first
 * sync, the uptime wrapped into a 24 hour clock. The date itself is
 * only logged explicitly, after boot and at midnight. */
static int timestamp_format(const struct log_output *output, log_timestamp_t timestamp,
			    log_timestamp_printer_t printer)
{
	struct wall_clock_time wall;
	unsigned int hours, minutes, secs;

	if (wall_clock_local(&wall)) {
		hours = (unsigned int)wall.hour;
		minutes = (unsigned int)wall.minute;
		secs = (unsigned int)wall.second;
	} else {
		uint64_t seconds = log_output_timestamp_to_us(timestamp) / 1000000U;

		hours = (unsigned int)((seconds / 3600U) % 24U);
		minutes = (unsigned int)((seconds / 60U) % 60U);
		secs = (unsigned int)(seconds % 60U);
	}
	return printer(output, "[%02u:%02u:%02u]%s ", hours, minutes, secs, log_armed_marker());
}

static int timestamp_init(void)
{
	log_custom_timestamp_set(timestamp_format);
	return 0;
}
SYS_INIT(timestamp_init, PRE_KERNEL_1, 0);
