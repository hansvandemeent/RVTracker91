#include <zephyr/logging/log.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>

#include "armed_state.h"

LOG_MODULE_REGISTER(armed_state, CONFIG_LOG_DEFAULT_LEVEL);

static atomic_t armed = ATOMIC_INIT(1);
K_MSGQ_DEFINE(armed_changes, sizeof(bool), 32, 1);

const char *log_armed_marker(void)
{
	return armed_state_is_armed() ? "[A]" : "[D]";
}

void armed_state_init(void)
{
	atomic_set(&armed, 1);
	LOG_INF("Armed");
}

void armed_state_set(bool value)
{
	atomic_val_t next = value ? 1 : 0;

	if (atomic_set(&armed, next) != next) {
		LOG_INF("%s", value ? "Armed" : "Disarmed");
		if (k_msgq_put(&armed_changes, &value, K_NO_WAIT)) {
			LOG_ERR("Armed state upload queue is full");
		}
	}
}

bool armed_state_pending(bool *value)
{
	return k_msgq_peek(&armed_changes, value) == 0;
}

void armed_state_acknowledge(void)
{
	bool unused;
	(void)k_msgq_get(&armed_changes, &unused, K_NO_WAIT);
}

bool armed_state_is_armed(void)
{
	return atomic_get(&armed) != 0;
}
