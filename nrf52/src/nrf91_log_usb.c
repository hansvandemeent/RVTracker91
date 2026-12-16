/* Forward nRF9151 UART1 output to the nRF5340 USB CDC serial port. */
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/ring_buffer.h>
#include <zephyr/sys/util.h>
#include <zephyr/usb/usb_device.h>
#include "debug_log.h"
#include "log_severity.h"
#include "log_store.h"
#include "usb_console.h"
#if defined(CONFIG_BT)
#include "ble_log.h"
#endif

LOG_MODULE_REGISTER(nrf91_log_usb, CONFIG_LOG_DEFAULT_LEVEL);

static const struct device *const log_uart = DEVICE_DT_GET(DT_NODELABEL(uart1));
static const struct device *const usb_uart = DEVICE_DT_GET(DT_NODELABEL(cdc_acm_uart0));
/* Large enough to absorb NVS sector erases and USB hiccups at 115200 baud. */
RING_BUF_DECLARE(log_ring, 8192);
K_SEM_DEFINE(log_data_ready, 0, 1);

static atomic_t debug_log;

void debug_log_set(bool on)
{
	atomic_set(&debug_log, on ? 1 : 0);
	if (on) {
		if (settings_save_one("rvtracer/debuglog", "1", 1)) {
			LOG_WRN("Debug log setting could not be stored");
		}
	} else {
		(void)settings_delete("rvtracer/debuglog");
	}
}

bool debug_log_enabled(void) { return atomic_get(&debug_log) != 0; }

/* The choice is stored with the existing settings backend and is loaded
 * together with the other rvtracer settings during ble_init(). */
static int debuglog_settings_set(const char *key, size_t len,
				 settings_read_cb read_cb, void *cb_arg)
{
	char value[2] = {0};

	if (strcmp(key, "debuglog") || len >= sizeof(value)) return -ENOENT;
	if (read_cb(cb_arg, value, len) != (int)len) return -EIO;
	atomic_set(&debug_log, value[0] == '1' ? 1 : 0);
	return 0;
}
SETTINGS_STATIC_HANDLER_DEFINE(rvtracer_debuglog, "rvtracer", NULL,
			       debuglog_settings_set, NULL, NULL);

/* The USB sink is flushed in batches and never blocks: a stalled host or a
 * command dump only pauses the live view, never the shared capture path. */
static uint8_t usb_stage[256];
static size_t usb_stage_len;

static void usb_stage_flush(void)
{
	if (usb_stage_len == 0) return;
	usb_console_try_write_bytes(usb_stage, usb_stage_len);
	usb_stage_len = 0;
}

static void usb_emit(uint8_t byte, void *context)
{
	ARG_UNUSED(context);
	if (usb_stage_len == sizeof(usb_stage)) usb_stage_flush();
	usb_stage[usb_stage_len++] = byte;
}

/* Stored lines drop the severity tag exactly like the USB output. */
static struct log_severity_filter capture_filter;

static void capture_emit(uint8_t byte, void *context)
{
	ARG_UNUSED(context);
	log_store_capture_byte(byte);
#if defined(CONFIG_BT)
	ble_log_capture_byte(byte);
#endif
}

/* Two DMA buffers keep reception running in hardware while the CPU is busy
 * with BLE radio work; the TIMER assigned in the devicetree counts received
 * bytes so delayed interrupts cannot drop them. */
#define LOG_RX_BUFFER_SIZE 512
#define LOG_RX_TIMEOUT_US 20000
static uint8_t rx_buffers[2][LOG_RX_BUFFER_SIZE];
static uint8_t *rx_free = rx_buffers[1];

static void log_uart_callback(const struct device *dev, struct uart_event *evt, void *user_data)
{
	ARG_UNUSED(user_data);

	switch (evt->type) {
	case UART_RX_RDY:
		if (evt->data.rx.len &&
		    ring_buf_put(&log_ring, evt->data.rx.buf + evt->data.rx.offset,
				 evt->data.rx.len) > 0) {
			k_sem_give(&log_data_ready);
		}
		break;
	case UART_RX_BUF_REQUEST:
		if (rx_free) {
			uart_rx_buf_rsp(dev, rx_free, LOG_RX_BUFFER_SIZE);
			rx_free = NULL;
		}
		break;
	case UART_RX_BUF_RELEASED:
		rx_free = evt->data.rx_buf.buf;
		break;
	case UART_RX_DISABLED:
		/* The log stream never ends; re-arm after an error. */
		rx_free = rx_buffers[1];
		(void)uart_rx_enable(dev, rx_buffers[0], LOG_RX_BUFFER_SIZE,
				     LOG_RX_TIMEOUT_US);
		break;
	default:
		break;
	}
}

/* With debug logging off, only lines that explain an uplink decision are
 * delivered; everything else is dropped before both sinks. */
static const char *const reason_markers[] = {
	"BUTTON PRESSED",
	"Movement detected",
	"LTE environment send:",
	"LTE location send:",
	"LTE armed state send:",
	"LTE moved send:",
	/* A fence fix that sends nothing still explains the decision. */
	"Location inside the fence:",
	"Location outside the fence:",
	"transmission skipped",
	/* Pairing needs its passkey on the terminal; there is no display. */
	"BLE pairing",
	/* Force arm changes are security relevant and need no display. */
	"Force arm",
	/* Clock sync results decide whether timestamps are wall time. */
	"date/time",
};

struct log_gate {
	char line[LOG_STORE_LINE_MAX];
	size_t length;
	bool reason;
	bool overflow;
};

static void gate_feed(struct log_gate *gate, char byte, bool dtr,
		      struct log_severity_filter *usb_filter)
{
	if (byte == '\n') {
		if (gate->reason && !gate->overflow) {
			gate->line[gate->length] = '\0';
			for (size_t j = 0; j < gate->length; j++) {
				log_severity_filter_byte(&capture_filter, (uint8_t)gate->line[j],
							 capture_emit, NULL);
				if (dtr) {
					log_severity_filter_byte(usb_filter, (uint8_t)gate->line[j],
								 usb_emit, NULL);
				}
			}
			/* The stored log and the BLE stream split on '\n';
			 * a delivered line must end with one. */
			log_severity_filter_byte(&capture_filter, '\r', capture_emit, NULL);
			log_severity_filter_byte(&capture_filter, '\n', capture_emit, NULL);
			if (dtr) {
				log_severity_filter_byte(usb_filter, '\r', usb_emit, NULL);
				log_severity_filter_byte(usb_filter, '\n', usb_emit, NULL);
			}
		}
		gate->length = 0;
		gate->reason = false;
		gate->overflow = false;
		return;
	}
	if (byte == '\r') return;
	if (gate->overflow) return;
	if (gate->length >= sizeof(gate->line) - 1) {
		gate->overflow = true;
		return;
	}
	gate->line[gate->length++] = byte;
	if (!gate->reason) {
		gate->line[gate->length] = '\0';
		for (size_t i = 0; i < ARRAY_SIZE(reason_markers); i++) {
			if (strstr(gate->line, reason_markers[i])) {
				gate->reason = true;
				break;
			}
		}
	}
}

static void log_forward_thread(void *a, void *b, void *c)
{
	uint8_t buf[64];
	uint32_t dtr;
	int ret;
	bool usb_ready;
	struct log_severity_filter filter = {0};
	struct log_gate gate = {0};

	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	if (!device_is_ready(log_uart)) {
		LOG_ERR("nRF91 log UART is not ready");
		return;
	}
	usb_ready = device_is_ready(usb_uart);
	if (usb_ready) {
		ret = usb_enable(NULL);
		if (ret && ret != -EALREADY) {
			LOG_ERR("USB enable failed: %d", ret);
			usb_ready = false;
		}
	} else {
		LOG_ERR("USB CDC is not ready");
	}
	ret = log_store_init();
	if (ret) {
		LOG_ERR("Log storage unavailable: %d", ret);
	}
	ret = uart_callback_set(log_uart, log_uart_callback, NULL);
	if (ret) {
		LOG_ERR("Cannot start log UART: %d", ret);
		return;
	}
	ret = uart_rx_enable(log_uart, rx_buffers[0], LOG_RX_BUFFER_SIZE,
			     LOG_RX_TIMEOUT_US);
	if (ret) {
		LOG_ERR("Cannot enable log UART reception: %d", ret);
		return;
	}
	LOG_INF("nRF91 logs available on USB CDC");
	while (true) {
		uint32_t count;

		k_sem_take(&log_data_ready, K_MSEC(100));
		dtr = 0;
		if (usb_ready) (void)uart_line_ctrl_get(usb_uart, UART_LINE_CTRL_DTR, &dtr);
		if (!dtr) memset(&filter, 0, sizeof(filter));
		while ((count = ring_buf_get(&log_ring, buf, sizeof(buf))) > 0) {
			for (uint32_t i = 0; i < count; i++) {
				/* Debug mode delivers every line, armed or
				 * not; the USB emission follows the DTR gate.
				 * Quiet mode assembles lines and delivers
				 * only the uplink decision lines. */
				if (debug_log_enabled()) {
					log_severity_filter_byte(&capture_filter, buf[i],
								 capture_emit, NULL);
					if (dtr) {
						log_severity_filter_byte(&filter, buf[i],
									 usb_emit, NULL);
					}
				} else {
					gate_feed(&gate, (char)buf[i], dtr, &filter);
				}
			}
		}
		usb_stage_flush();
	}
}
K_THREAD_DEFINE(nrf91_log_forward_id, 1536, log_forward_thread, NULL, NULL, NULL,
		K_PRIO_PREEMPT(8), 0, 0);
