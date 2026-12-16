/* Force-arm terminal setting, stored on the nRF52840. */
#include <string.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/atomic.h>
#include "../../shared/config_wire.h"
#include "force_arm.h"
#include "nrf91_uart.h"
#if defined(CONFIG_BT)
#include "ble.h"
#endif

LOG_MODULE_REGISTER(force_arm, CONFIG_LOG_DEFAULT_LEVEL);

static atomic_t force_armed;

bool force_arm_get(void) { return atomic_get(&force_armed) != 0; }

int force_arm_set(bool on)
{
	int ret = 0;
	char frame[8];
	int len;

	if (on == force_arm_get()) return 0;
	if (on) {
		if (settings_save_one("rvtracer/force_arm", "1", 1)) {
			LOG_WRN("Force arm could not be stored");
			return -EIO;
		}
	} else {
		(void)settings_delete("rvtracer/force_arm");
	}
	atomic_set(&force_armed, on ? 1 : 0);
	/* The nRF91 learns first: its armed state is the security decision;
	 * Bluetooth going away follows. */
	len = snprintk(frame, sizeof(frame), "FARM|%u\n", on ? 1U : 0U);
	if (len > 0 && len < sizeof(frame)) nrf91_uart_send(frame);
#if defined(CONFIG_BT)
	ret = on ? ble_suspend() : ble_resume();
	if (ret) LOG_WRN("Bluetooth %s failed: %d", on ? "disable" : "enable", ret);
#endif
	LOG_INF("Force arm %s", on ? "enabled" : "disabled");
	return ret;
}

/* The choice is stored with the existing settings backend and is loaded
 * together with the other rvtracer settings during ble_init(). */
static int forcearm_settings_set(const char *key, size_t len,
				 settings_read_cb read_cb, void *cb_arg)
{
	char value[2] = {0};

	if (strcmp(key, "force_arm") || len >= sizeof(value)) return -ENOENT;
	if (read_cb(cb_arg, value, len) != (int)len) return -EIO;
	atomic_set(&force_armed, value[0] == '1' ? 1 : 0);
	return 0;
}
SETTINGS_STATIC_HANDLER_DEFINE(rvtracer_force_arm, "rvtracer", NULL,
			       forcearm_settings_set, NULL, NULL);
