
/* The Thingy:91 X RGB LED is connected to the nRF9151 PWM peripheral. */
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <zephyr/drivers/pwm.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include "status_light.h"
#include "config_store.h"
#include "armed_state.h"
#include "webhook/webhook_connection.h"

LOG_MODULE_REGISTER(status_light, CONFIG_LOG_DEFAULT_LEVEL);

#define STATUS_LINE_MAX CFG_LINE_SIZE
#define STATUS_BLINK_MS 200
#define STATUS_ARMED_PHASE_MS 800
#define STATUS_GNSS_ARMED_PHASE_MS 4800
#define STATUS_SUCCESS_HOLD_MS 2000
#define STATUS_SUCCESS_QUEUE_SIZE 8
#define PRESENCE_TIMEOUT_MS 10000

static const struct pwm_dt_spec red = PWM_DT_SPEC_GET(DT_ALIAS(pwm_led0));
static const struct pwm_dt_spec green = PWM_DT_SPEC_GET(DT_ALIAS(pwm_led1));
static const struct pwm_dt_spec blue = PWM_DT_SPEC_GET(DT_ALIAS(pwm_led2));
static atomic_t current_state = ATOMIC_INIT(STATUS_IDLE);
static atomic_t forced_visible;
static enum status_light_state desired_state = STATUS_IDLE;
static enum status_light_state success_queue[STATUS_SUCCESS_QUEUE_SIZE];
static size_t success_head, success_count;
static int64_t hold_until;
static bool fatal_error;
static struct k_spinlock status_lock;

struct status_line {
	char text[STATUS_LINE_MAX];
};
K_MSGQ_DEFINE(status_lines, sizeof(struct status_line), 8, 4);
static struct status_line rx_line;
static size_t rx_len;
static bool rx_overflow;

void status_light_set(enum status_light_state state)
{
	k_spinlock_key_t key = k_spin_lock(&status_lock);
	int64_t now = k_uptime_get();
	if (fatal_error) {
		k_spin_unlock(&status_lock, key);
		return;
	}
	if (state == STATUS_ERROR) {
		fatal_error = true;
		desired_state = state;
		success_count = 0;
		hold_until = 0;
		atomic_set(&current_state, state);
	} else if (state != desired_state) {
		desired_state = state;
		bool success = state == STATUS_LTE_CONNECTED || state == STATUS_GNSS_FIX;
		if (now < hold_until || success_count) {
			if (success && success_count < STATUS_SUCCESS_QUEUE_SIZE) {
				success_queue[(success_head + success_count) % STATUS_SUCCESS_QUEUE_SIZE] = state;
				success_count++;
			}
		} else {
			atomic_set(&current_state, state);
			/* Begin the hold only after the LED thread drives this state. */
			hold_until = success ? INT64_MAX : 0;
		}
	}
	k_spin_unlock(&status_lock, key);
}

static void status_light_advance(int64_t now)
{
	k_spinlock_key_t key = k_spin_lock(&status_lock);
	if (!fatal_error && now >= hold_until) {
		enum status_light_state next = desired_state;
		if (success_count) {
			next = success_queue[success_head];
			success_head = (success_head + 1) % STATUS_SUCCESS_QUEUE_SIZE;
			success_count--;
			hold_until = INT64_MAX;
		} else hold_until = 0;
		if (atomic_get(&current_state) != next) {
			atomic_set(&current_state, next);
		}
	}
	k_spin_unlock(&status_lock, key);
}

static void status_light_rendered(enum status_light_state state)
{
	k_spinlock_key_t key = k_spin_lock(&status_lock);
	if (!fatal_error && atomic_get(&current_state) == state && hold_until == INT64_MAX)
		hold_until = k_uptime_get() + STATUS_SUCCESS_HOLD_MS;
	k_spin_unlock(&status_lock, key);
}

void status_light_clear_error(void)
{
	k_spinlock_key_t key = k_spin_lock(&status_lock);

	if (!fatal_error) {
		k_spin_unlock(&status_lock, key);
		return;
	}
	fatal_error = false;
	desired_state = STATUS_IDLE;
	hold_until = 0;
	success_count = 0;
	atomic_set(&current_state, STATUS_IDLE);
	k_spin_unlock(&status_lock, key);
}

void status_light_visible(bool on)
{
	atomic_set(&forced_visible, on ? 1 : 0);
}

static void rx_callback(const struct device *uart, void *user_data)
{
	uint8_t byte;

	ARG_UNUSED(user_data);
	while (uart_irq_update(uart) && uart_irq_rx_ready(uart)) {
		while (uart_fifo_read(uart, &byte, 1) == 1) {
			if (byte == '\n') {
				if (!rx_overflow) {
					rx_line.text[rx_len] = '\0';
					(void)k_msgq_put(&status_lines, &rx_line, K_NO_WAIT);
				}
				memset(rx_line.text, 0, rx_len);
				rx_len = 0;
				rx_overflow = false;
			} else if (byte != '\r' && !rx_overflow) {
				if (rx_len < sizeof(rx_line.text) - 1) {
					rx_line.text[rx_len++] = byte;
				} else {
					rx_overflow = true;
				}
			}
		}
	}
}

static void light_thread(void)
{
	struct status_line line;
	int64_t next_blink = k_uptime_get() + STATUS_BLINK_MS;
	bool lit = true;
	bool phone_present = false;
	int64_t presence_deadline = 0;
	enum status_light_state previous = -1;

	while (true) {
		int64_t now = k_uptime_get();
		int64_t delay = MIN(50, MAX(0, next_blink - now));

		if (k_msgq_get(&status_lines, &line, K_MSEC(delay)) == 0) {
			if (strncmp(line.text, "LOG|", 4) == 0) {
				LOG_INF("nRF53: %s", line.text + 4);
			} else if (strcmp(line.text, "PRESENCE|1") == 0) {
				phone_present = true;
				presence_deadline = k_uptime_get() + PRESENCE_TIMEOUT_MS;
				armed_state_set(false);
			} else if (strcmp(line.text, "PRESENCE|0") == 0) {
				phone_present = false;
				armed_state_set(true);
			} else if (strcmp(line.text, "FARM|1") == 0) {
				armed_state_force(true);
			} else if (strcmp(line.text, "FARM|0") == 0) {
				armed_state_force(false);
			} else if (strncmp(line.text, "GPS|", 4) == 0) {
				webhook_handle_gps_frame(line.text + 4);
			} else if (strncmp(line.text, "SENS|", 5) == 0) {
				webhook_handle_sensitivity_frame(line.text + 5);
			} else (void)config_store_handle_line(line.text);
			/* A configuration frame may contain a secret. */
			memset(&line, 0, sizeof(line));
		}
		now = k_uptime_get();
		if (phone_present && now >= presence_deadline) {
			phone_present = false;
			LOG_WRN("BLE presence reports timed out");
			armed_state_set(true);
		}
		status_light_advance(now);
		enum status_light_state state = atomic_get(&current_state);
		if (now >= next_blink) {
			lit = !lit;
			next_blink = now + (lit ? STATUS_BLINK_MS :
				(state == STATUS_GNSS_SEARCH ? STATUS_GNSS_ARMED_PHASE_MS :
				 STATUS_ARMED_PHASE_MS));
		}
		if (state != previous) {
			lit = true;
			next_blink = now + STATUS_BLINK_MS;
			previous = state;
		}
		bool visible = atomic_get(&forced_visible) != 0;
		/* Only the button-send window shows every state bright;
		 * otherwise the LED stays dark and shows no activity.
		 * Errors always show bright. */
		bool show_status = state == STATUS_ERROR || visible;
		uint32_t level = 10U;
		uint32_t r = 0, g = 0, b = 0;

		if (show_status) {
			switch (state) {
			case STATUS_ERROR: r = level; break;
			case STATUS_IDLE: g = level; break;
			case STATUS_LTE_CONNECTING:
				if (!lit) break;
				__fallthrough;
			case STATUS_LTE_CONNECTED:
				r = level; g = MAX(1U, level / 5U); break;
			case STATUS_GNSS_SEARCH:
				if (!lit) break;
				__fallthrough;
			case STATUS_GNSS_FIX:
				r = level; g = level; b = level; break;
			}
		}
		(void)pwm_set_pulse_dt(&red, red.period * r / 100U);
		(void)pwm_set_pulse_dt(&green, green.period * g / 100U);
		(void)pwm_set_pulse_dt(&blue, blue.period * b / 100U);
		status_light_rendered(state);
	}
}
K_THREAD_DEFINE(light_thread_id, 4096, light_thread, NULL, NULL, NULL,
		K_PRIO_PREEMPT(7), 0, -1);

int status_light_init(const struct device *uart)
{
	int ret;

	if (!pwm_is_ready_dt(&red) || !pwm_is_ready_dt(&green) || !pwm_is_ready_dt(&blue)) {
		return -ENODEV;
	}
	k_thread_start(light_thread_id);
	if (!device_is_ready(uart)) {
		return -ENODEV;
	}
	ret = uart_irq_callback_user_data_set(uart, rx_callback, NULL);
	if (ret) {
		return ret;
	}
	uart_irq_rx_enable(uart);
	return 0;
}
