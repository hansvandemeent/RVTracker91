#include <errno.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include "status_light.h"
#include "user_button.h"
#include "webhook/webhook_connection.h"

LOG_MODULE_REGISTER(user_button, LOG_LEVEL_INF);

#define BUTTON_POLL_MS 25
#define BUTTON_DEBOUNCE_MS 50

static const struct gpio_dt_spec button = GPIO_DT_SPEC_GET(DT_ALIAS(sw0), gpios);

static void button_thread(void)
{
	bool candidate = false, stable = false;
	int64_t changed_at = k_uptime_get();

	while (true) {
		int64_t now = k_uptime_get();
		int sample = gpio_pin_get_dt(&button);

		if (sample < 0) {
			status_light_set(STATUS_ERROR);
			k_sleep(K_MSEC(BUTTON_POLL_MS));
			continue;
		}
		if ((bool)sample != candidate) {
			candidate = (bool)sample;
			changed_at = now;
		}
		if (candidate != stable && now - changed_at >= BUTTON_DEBOUNCE_MS) {
			stable = candidate;
			if (stable) {
				LOG_INF("BUTTON PRESSED");
			} else {
				/* A short press requests an immediate upload. */
				webhook_request_update();
			}
		}
		k_sleep(K_MSEC(BUTTON_POLL_MS));
	}
}
K_THREAD_DEFINE(button_thread_id, 1024, button_thread, NULL, NULL, NULL,
		K_PRIO_PREEMPT(7), 0, -1);

int user_button_init(void)
{
	int ret;

	if (!gpio_is_ready_dt(&button)) {
		return -ENODEV;
	}
	ret = gpio_pin_configure_dt(&button, GPIO_INPUT);
	if (ret) {
		return ret;
	}
	k_thread_start(button_thread_id);
	return 0;
}
