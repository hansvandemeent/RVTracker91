#include <zephyr/logging/log.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>

#include "armed_state.h"

LOG_MODULE_REGISTER(armed_state, CONFIG_LOG_DEFAULT_LEVEL);

static atomic_t armed = ATOMIC_INIT(1);
static atomic_t forced;
/* The last presence-derived state; the force override hides it while on. */
static bool presence_armed = true;
/* The state the webhook has last been told about; only changes queue. */
static char reported_state = 'A';
K_MSGQ_DEFINE(armed_changes, sizeof(char), 32, 1);

const char *log_armed_marker(void)
{
	if (atomic_get(&forced)) return "[F]";
	return armed_state_is_armed() ? "[A]" : "[D]";
}

/* 'A' armed, 'D' disarmed, 'F' force armed; force armed counts as armed. */
static void armed_apply(char state)
{
	if (state == reported_state) return;
	atomic_set(&armed, state != 'D');
	reported_state = state;
	LOG_INF("%s", state == 'A' ? "Armed" :
		      state == 'D' ? "Disarmed" : "Force armed");
	if (k_msgq_put(&armed_changes, &state, K_NO_WAIT)) {
		LOG_ERR("Armed state upload queue is full");
	}
}

void armed_state_init(void)
{
	atomic_set(&armed, 1);
	atomic_set(&forced, 0);
	presence_armed = true;
	reported_state = 'A';
	LOG_INF("Armed");
}

void armed_state_set(bool value)
{
	presence_armed = value;
	armed_apply(atomic_get(&forced) ? 'F' : value ? 'A' : 'D');
}

/* The force override keeps the tracker armed and the companion's Bluetooth
 * off until it clears; arming then returns to the presence sources. The
 * companion repeats the frame, so only a change reports. */
void armed_state_force(bool on)
{
	if (atomic_set(&forced, on ? 1 : 0) == (atomic_val_t)(on ? 1 : 0)) return;
	LOG_INF("Force arm %s", on ? "enabled; Bluetooth is off" : "disabled");
	armed_apply(on ? 'F' : presence_armed ? 'A' : 'D');
}

bool armed_state_is_forced(void)
{
	return atomic_get(&forced) != 0;
}

bool armed_state_pending(char *state)
{
	return k_msgq_peek(&armed_changes, state) == 0;
}

void armed_state_acknowledge(void)
{
	char unused;
	(void)k_msgq_get(&armed_changes, &unused, K_NO_WAIT);
}

bool armed_state_is_armed(void)
{
	return atomic_get(&armed) != 0;
}
