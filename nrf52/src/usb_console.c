/* Terminal for configuration commands on the USB CDC serial port. */
#include <errno.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/ring_buffer.h>
#include <zephyr/usb/usb_device.h>

#include "usb_console.h"
#include "../../shared/config_wire.h"
#include "config_cmd.h"
#if defined(CONFIG_BT)
#include "ble_log.h"
#endif

#define CMD_LINE_MAX CFG_LINE_SIZE

static const struct device *const usb_uart = DEVICE_DT_GET(DT_NODELABEL(cdc_acm_uart0));

static K_MUTEX_DEFINE(cdc_tx_lock);
static bool cdc_previous_cr;
/* Room for a full command line pasted from either terminal. */
RING_BUF_DECLARE(cmd_ring, 1024);
K_SEM_DEFINE(cmd_data_ready, 0, 1);

struct cmd_line {
	char text[CMD_LINE_MAX];
};
K_MSGQ_DEFINE(cmd_lines, sizeof(struct cmd_line), 4, 4);

/* Normalize LF to CRLF while preserving input that already contains CRLF. */
static void cdc_putc_locked(uint8_t byte)
{
	if (byte == '\n' && !cdc_previous_cr) {
		uart_poll_out(usb_uart, '\r');
	}
	uart_poll_out(usb_uart, byte);
	cdc_previous_cr = byte == '\r';
}

void usb_console_putc(uint8_t byte)
{
	k_mutex_lock(&cdc_tx_lock, K_FOREVER);
	cdc_putc_locked(byte);
	k_mutex_unlock(&cdc_tx_lock);
}

void usb_console_write(const char *text)
{
#if defined(CONFIG_BT)
	/* The BLE terminal sees the same console: echoes and command replies. */
	ble_log_terminal_feed(text);
#endif
	k_mutex_lock(&cdc_tx_lock, K_FOREVER);
	while (*text) cdc_putc_locked((uint8_t)*text++);
	k_mutex_unlock(&cdc_tx_lock);
}

void usb_console_input_byte(uint8_t byte)
{
	(void)ring_buf_put(&cmd_ring, &byte, 1);
	k_sem_give(&cmd_data_ready);
}

/* Non-blocking bulk output for the log forwarder: uart_fifo_fill only queues
 * into the CDC ring and never sleeps, so a stalled host cannot back up the
 * log forwarder. Bytes dropped here affect the live view only. */
void usb_console_try_write_bytes(const uint8_t *data, size_t length)
{
	if (k_mutex_lock(&cdc_tx_lock, K_NO_WAIT) != 0) return;
	for (size_t i = 0; i < length; i++) {
		uint8_t pair[2];
		size_t n = 0;

		if (data[i] == '\n' && !cdc_previous_cr) pair[n++] = '\r';
		pair[n++] = data[i];
		cdc_previous_cr = data[i] == '\r';
		if (uart_fifo_fill(usb_uart, pair, (int)n) != (int)n) break;
	}
	k_mutex_unlock(&cdc_tx_lock);
}

static void usb_rx_isr(const struct device *dev, void *user_data)
{
	uint8_t buf[32];
	int count;

	ARG_UNUSED(user_data);
	while (uart_irq_update(dev) && uart_irq_rx_ready(dev)) {
		count = uart_fifo_read(dev, buf, sizeof(buf));
		if (count <= 0) {
			break;
		}
		(void)ring_buf_put(&cmd_ring, buf, count);
		k_sem_give(&cmd_data_ready);
	}
}

static void cmd_thread(void *a, void *b, void *c)
{
	struct cmd_line line;
	size_t len = 0;
	bool overflow = false;

	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	while (true) {
		k_sem_take(&cmd_data_ready, K_FOREVER);
		uint8_t byte;
		while (ring_buf_get(&cmd_ring, &byte, 1) == 1) {
			if (byte == '\n' || byte == '\r') {
				if (!overflow) {
					line.text[len] = '\0';
					if (line.text[0]) {
						usb_console_write("> ");
						usb_console_write(line.text);
						usb_console_write("\n");
						config_cmd_execute(line.text);
					}
				}
				len = 0;
				overflow = false;
			} else if (!overflow) {
				if (len < sizeof(line.text) - 1) {
					line.text[len++] = (char)byte;
				} else {
					overflow = true;
				}
			}
		}
	}
}
K_THREAD_DEFINE(cmd_thread_id, 4096, cmd_thread, NULL, NULL, NULL,
		K_PRIO_PREEMPT(7), 0, 0);

int usb_console_init(void)
{
	if (!device_is_ready(usb_uart)) {
		return -ENODEV;
	}
	int ret = usb_enable(NULL);
	if (ret && ret != -EALREADY) {
		return ret;
	}
	ret = uart_irq_callback_user_data_set(usb_uart, usb_rx_isr, NULL);
	if (ret) {
		return ret;
	}
	uart_irq_rx_enable(usb_uart);
	k_thread_start(cmd_thread_id);
	return 0;
}
