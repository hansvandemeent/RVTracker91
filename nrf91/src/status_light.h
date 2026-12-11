#ifndef STATUS_LIGHT_H_
#define STATUS_LIGHT_H_

#include <zephyr/device.h>

enum status_light_state {
	STATUS_ERROR,
	STATUS_IDLE,
	STATUS_LTE_CONNECTING,
	STATUS_LTE_CONNECTED,
	STATUS_GNSS_SEARCH,
	STATUS_GNSS_FIX,
};

int status_light_init(const struct device *uart);
void status_light_set(enum status_light_state state);
/* Lifts a STATUS_ERROR latch so the routine states show again; a boot-time
 * error keeps the LED red until reset. */
void status_light_clear_error(void);
/* Keep the LED bright while on, regardless of the armed state. */
void status_light_visible(bool on);

#endif
