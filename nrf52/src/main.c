/*
 * Copyright (c) 2024 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

/** @file RVTracer nRF52840 companion: BLE tag presence, USB console, and nRF91 bridge. */

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(companion, CONFIG_LOG_DEFAULT_LEVEL);

#include <zephyr/drivers/uart.h>
#if defined(CONFIG_BT)
#include "ble.h"
#endif
#include <zephyr/sys/atomic.h>
#include <stdio.h>
#include <string.h>
#include "usb_console.h"
#include "config_cmd.h"
#include "force_arm.h"
#include "nrf91_uart.h"
#include "sensitivity.h"
#include "../../shared/config_wire.h"

#define NRF91_DATA_UART DEVICE_DT_GET(DT_NODELABEL(uart0))
#define NRF91_JSON_LINE_MAX CFG_LINE_SIZE

static K_MUTEX_DEFINE(nrf91_uart_tx_lock);

void nrf91_uart_send(const char *message)
{
	k_mutex_lock(&nrf91_uart_tx_lock, K_FOREVER);
	for (const char *p = message; *p; ++p) uart_poll_out(NRF91_DATA_UART, *p);
	k_mutex_unlock(&nrf91_uart_tx_lock);
}

/* Periodic reports also synchronize after either processor restarts. */
static void report_thread(void)
{
	unsigned int tick = 0;
	bool tag_reported = false;
	while (true) {
#if defined(CONFIG_BT)
		bool present = ble_tag_present();
		if (present != tag_reported) {
			tag_reported = present;
			if (ble_tag_get()[0]) {
				LOG_INF("Tag %s: %s", present ? "present" : "lost",
					ble_tag_get());
			} else {
				char phone[BT_ADDR_LE_STR_LEN];

				if (ble_phone_key_get(0, phone, sizeof(phone))) {
					LOG_INF("Phone %s",
						present ? "present" : "lost");
				}
			}
		}
		nrf91_uart_send(present ? "PRESENCE|1\n" : "PRESENCE|0\n");
#endif
		if (tick++ % 3 == 0) {
			char sensitivity_line[16];
			char force_line[10];

			nrf91_uart_send("CFGGET\n");
			/* The periodic repeat re-syncs the sensitivity after
			 * an nRF9160 restart; the value also goes on every
			 * SENSITIVITY command. The force-arm override rides
			 * the same cadence so both chips agree after either
			 * one restarts. */
			int len = snprintk(sensitivity_line, sizeof(sensitivity_line),
					   "SENS|%u\n", sensitivity_get());
			if (len > 0 && len < sizeof(sensitivity_line))
				nrf91_uart_send(sensitivity_line);
			len = snprintk(force_line, sizeof(force_line),
				       "FARM|%u\n", force_arm_get() ? 1U : 0U);
			if (len > 0 && len < sizeof(force_line))
				nrf91_uart_send(force_line);
		}
		k_sleep(K_SECONDS(2));
	}
}
K_THREAD_DEFINE(report_thread_id, 1024, report_thread, NULL, NULL, NULL,
		K_PRIO_PREEMPT(7), 0, -1);

static char nrf91_json_line[NRF91_JSON_LINE_MAX];
static size_t nrf91_json_line_len;
static bool nrf91_json_overflow;
struct nrf91_json_message {
	char text[NRF91_JSON_LINE_MAX];
};
K_MSGQ_DEFINE(nrf91_json_messages, sizeof(struct nrf91_json_message), 2, 4);

static void nrf91_process_json_line(char *line)
{
	if (config_cmd_handle_nrf91_line(line)) return;

	LOG_WRN("Ignoring invalid nRF91 message");
}

static void nrf91_json_thread(void)
{
	struct nrf91_json_message message;

	while (true) {
		k_msgq_get(&nrf91_json_messages, &message, K_FOREVER);
		nrf91_process_json_line(message.text);
	}
}
K_THREAD_DEFINE(nrf91_json_thread_id, 3072, nrf91_json_thread, NULL, NULL, NULL,
		K_PRIO_PREEMPT(7), 0, 0);

static void nrf91_data_uart_isr(const struct device *uart, void *user_data)
{
	uint8_t byte;

	ARG_UNUSED(user_data);
	while (uart_irq_update(uart) && uart_irq_rx_ready(uart)) {
		while (uart_fifo_read(uart, &byte, 1) == 1) {
			if (byte == '\n') {
				if (!nrf91_json_overflow) {
					nrf91_json_line[nrf91_json_line_len] = '\0';
					k_msgq_put(&nrf91_json_messages, nrf91_json_line, K_NO_WAIT);
				}
				nrf91_json_line_len = 0;
				nrf91_json_overflow = false;
			} else if (byte != '\r' && !nrf91_json_overflow) {
				if (nrf91_json_line_len < NRF91_JSON_LINE_MAX - 1) {
					nrf91_json_line[nrf91_json_line_len++] = byte;
				} else {
					nrf91_json_overflow = true;
				}
			}
		}
	}
}

static int nrf91_data_uart_init(void)
{
	const struct device *uart = NRF91_DATA_UART;

	if (!device_is_ready(uart)) {
		LOG_ERR("nRF91 data UART is not ready");
		return -ENODEV;
	}

	uart_irq_callback_user_data_set(uart, nrf91_data_uart_isr, NULL);
	uart_irq_rx_enable(uart);
	k_thread_start(report_thread_id);
	LOG_INF("Listening for nRF91 messages on UART0");
	return 0;
}

int main(void)
{
	int ret = nrf91_data_uart_init();
	if (ret) {
		return ret;
	}

	ret = usb_console_init();
	if (ret) {
		LOG_ERR("USB console initialization failed: %d", ret);
		return ret;
	}

#if defined(CONFIG_BT)
	ret = ble_init();
	if (ret) {
		LOG_ERR("Bluetooth initialization failed: %d", ret);
		return ret;
	}
#endif

	return 0;
}
