/* Movement sensitivity terminal setting, stored on the nRF52840. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/settings/settings.h>
#include "sensitivity.h"

LOG_MODULE_REGISTER(sensitivity, CONFIG_LOG_DEFAULT_LEVEL);

#define SENSITIVITY_DEFAULT 5

static atomic_t sensitivity;

unsigned int sensitivity_get(void)
{
	unsigned int value = (unsigned int)atomic_get(&sensitivity);

	return value ? value : SENSITIVITY_DEFAULT;
}

int sensitivity_set(unsigned int value)
{
	char text[4];
	int len;

	if (value < 1 || value > 10) return -EINVAL;
	len = snprintk(text, sizeof(text), "%u", value);
	if (settings_save_one("rvtracer/sensitivity", text, (size_t)len)) {
		LOG_WRN("Movement sensitivity could not be stored");
		return -EIO;
	}
	atomic_set(&sensitivity, (atomic_val_t)value);
	return 0;
}

/* The value is stored with the existing settings backend and is loaded
 * together with the other rvtracer settings during ble_init(). */
static int sensitivity_settings_set(const char *key, size_t len,
				    settings_read_cb read_cb, void *cb_arg)
{
	char value[3] = {0};

	if (strcmp(key, "sensitivity") || len >= sizeof(value)) return -ENOENT;
	if (read_cb(cb_arg, value, len) != (int)len) return -EIO;
	atomic_set(&sensitivity, (atomic_val_t)atoi(value));
	return 0;
}
SETTINGS_STATIC_HANDLER_DEFINE(rvtracer_sensitivity, "rvtracer", NULL,
			       sensitivity_settings_set, NULL, NULL);
