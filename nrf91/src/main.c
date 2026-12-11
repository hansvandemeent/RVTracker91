/* nRF9160 sensor, LTE, and BLE companion application. */
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include "status_light.h"
#include "user_button.h"
#include "config_store.h"
#include "armed_state.h"

LOG_MODULE_REGISTER(tracker_nrf91, CONFIG_LOG_DEFAULT_LEVEL);

#define DATA_UART DEVICE_DT_GET(DT_NODELABEL(uart0))
static K_MUTEX_DEFINE(data_uart_tx_lock);
void webhook_start(void);

void data_uart_send(const struct device *uart, const char *message)
{
	k_mutex_lock(&data_uart_tx_lock, K_FOREVER);
	for (const char *p = message; *p; ++p) {
		uart_poll_out(uart, *p);
	}
	k_mutex_unlock(&data_uart_tx_lock);
}

int main(void)
{
	const struct device *uart = DATA_UART;

	LOG_INF("nRF91 sensor and LTE application starting");
	armed_state_init();
	int storage_ret = config_store_init();
	int ret = status_light_init(uart);

	if (ret) {
		LOG_ERR("Status light initialization failed: %d", ret);
		status_light_set(STATUS_ERROR);
	}
	if (storage_ret) {
		LOG_ERR("Settings storage initialization failed: %d", storage_ret);
		status_light_set(STATUS_ERROR);
	}
	if (!device_is_ready(uart)) {
		LOG_ERR("nRF53 data UART is not ready");
		status_light_set(STATUS_ERROR);
		return 0;
	}
	ret = user_button_init();
	if (ret) {
		LOG_ERR("User button initialization failed: %d", ret);
		status_light_set(STATUS_ERROR);
	}
	LOG_INF("nRF53 UART ready: %s, 115200 baud", uart->name);
	webhook_start();

	return 0;
}
