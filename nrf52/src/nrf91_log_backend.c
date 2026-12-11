#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/logging/log_backend.h>
#include <zephyr/logging/log_backend_std.h>
#include <zephyr/logging/log_output.h>
#include <zephyr/sys/util.h>

#include "../../shared/config_wire.h"
#include "nrf91_uart.h"

#define LOG_LINE_MAX (CFG_LINE_SIZE - sizeof("LOG|\n"))

static const struct device *const data_uart = DEVICE_DT_GET(DT_NODELABEL(uart0));
static uint8_t output_buffer[128];
static char log_line[LOG_LINE_MAX];
static char log_frame[CFG_LINE_SIZE];
static size_t log_line_len;
static bool log_line_overflow;
static uint32_t log_format_current = LOG_OUTPUT_TEXT;

static void send_log_line(void)
{
	static const char truncated[] = " [truncated]";
	size_t len = log_line_len;

	if (len == 0 && !log_line_overflow) {
		return;
	}

	if (log_line_overflow) {
		if (len + sizeof(truncated) - 1 > sizeof(log_line)) {
			len = sizeof(log_line) - (sizeof(truncated) - 1);
		}
		memcpy(&log_line[len], truncated, sizeof(truncated) - 1);
		len += sizeof(truncated) - 1;
	}

	if (device_is_ready(data_uart)) {
		memcpy(log_frame, "LOG|", 4);
		memcpy(&log_frame[4], log_line, len);
		log_frame[4 + len] = '\n';
		log_frame[5 + len] = '\0';
		nrf91_uart_send(log_frame);
	}

	log_line_len = 0;
	log_line_overflow = false;
}

static int output_data(uint8_t *data, size_t length, void *ctx)
{
	ARG_UNUSED(ctx);

	for (size_t i = 0; i < length; i++) {
		uint8_t byte = data[i];

		if (byte == '\n') {
			send_log_line();
		} else if (byte != '\r') {
			if (log_line_len < sizeof(log_line)) {
				log_line[log_line_len++] = byte == '\0' ? '?' : (char)byte;
			} else {
				log_line_overflow = true;
			}
		}
	}

	return length;
}

LOG_OUTPUT_DEFINE(log_output_nrf91, output_data, output_buffer, sizeof(output_buffer));

static void process(const struct log_backend *const backend, union log_msg_generic *msg)
{
	log_format_func_t format = log_format_func_t_get(log_format_current);

	ARG_UNUSED(backend);
	format(&log_output_nrf91, &msg->log, log_backend_std_get_flags());
	send_log_line();
}

static void dropped(const struct log_backend *const backend, uint32_t count)
{
	ARG_UNUSED(backend);
	log_backend_std_dropped(&log_output_nrf91, count);
	send_log_line();
}

static void panic(const struct log_backend *const backend)
{
	ARG_UNUSED(backend);
	send_log_line();
}

static int format_set(const struct log_backend *const backend, uint32_t log_type)
{
	ARG_UNUSED(backend);
	log_format_current = log_type;
	return 0;
}

static void init(const struct log_backend *const backend)
{
	ARG_UNUSED(backend);
	log_output_ctx_set(&log_output_nrf91, NULL);
}

static const struct log_backend_api log_backend_nrf91_api = {
	.process = process,
	.dropped = IS_ENABLED(CONFIG_LOG_MODE_IMMEDIATE) ? NULL : dropped,
	.panic = panic,
	.init = init,
	.format_set = format_set,
};

LOG_BACKEND_DEFINE(log_backend_nrf91, log_backend_nrf91_api, true);
