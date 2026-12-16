/* Live log streaming over BLE: a Nordic UART Service style notify
 * characteristic fed from the shared log capture path. Only an
 * authenticated (paired) phone can subscribe; lines the phone has not
 * consumed in time are dropped, the stored log is unaffected. */
#include <errno.h>
#include <string.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/util.h>

#include "ble_log.h"
#include "log_store.h"
#include "usb_console.h"

LOG_MODULE_REGISTER(ble_log, CONFIG_LOG_DEFAULT_LEVEL);

#define NUS_TX_UUID \
	BT_UUID_128_ENCODE(0x6e400003, 0xb5a3, 0xf393, 0xe0a9, 0xe50e24dcca9e)
#define NUS_RX_UUID \
	BT_UUID_128_ENCODE(0x6e400002, 0xb5a3, 0xf393, 0xe0a9, 0xe50e24dcca9e)

/* The stream is one-way for log data; the RX characteristic feeds the
 * shared terminal input, so commands can be typed from a BLE terminal. */
static ssize_t log_rx_write(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			    const void *buf, uint16_t len, uint16_t offset, uint8_t flags)
{
	const uint8_t *data = buf;

	ARG_UNUSED(conn);
	ARG_UNUSED(attr);
	ARG_UNUSED(flags);
	if (offset) return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
	for (uint16_t i = 0; i < len; i++) {
		usb_console_input_byte(data[i]);
	}
	return len;
}

static void log_ccc_changed(const struct bt_gatt_attr *attr, uint16_t value);
static ssize_t log_ccc_write(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			     uint16_t value);

static struct bt_gatt_ccc_managed_user_data log_ccc = {
	.cfg_changed = log_ccc_changed,
	.cfg_write = log_ccc_write,
};

BT_GATT_SERVICE_DEFINE(nus_log_service,
	BT_GATT_PRIMARY_SERVICE(BT_UUID_DECLARE_128(BLE_LOG_NUS_SERVICE_UUID)),
	BT_GATT_CHARACTERISTIC(BT_UUID_DECLARE_128(NUS_TX_UUID),
			       BT_GATT_CHRC_NOTIFY,
			       BT_GATT_PERM_READ_AUTHEN,
			       NULL, NULL, NULL),
	BT_GATT_CCC_MANAGED(&log_ccc, BT_GATT_PERM_WRITE_AUTHEN),
	BT_GATT_CHARACTERISTIC(BT_UUID_DECLARE_128(NUS_RX_UUID),
			       BT_GATT_CHRC_WRITE | BT_GATT_CHRC_WRITE_WITHOUT_RESP,
			       BT_GATT_PERM_WRITE_AUTHEN,
			       NULL, log_rx_write, NULL));

/* One line per record, \r\n terminated for terminal apps. */
#define BLE_LOG_LINE_MAX LOG_STORE_LINE_MAX
struct ble_log_line {
	uint8_t text[BLE_LOG_LINE_MAX + 2];
	uint8_t length;
};

K_MSGQ_DEFINE(ble_lines, sizeof(struct ble_log_line), 8, 4);

static uint8_t assembly[BLE_LOG_LINE_MAX];
static size_t assembly_len;

/* Log capture and terminal feed come from different threads. */
static K_MUTEX_DEFINE(capture_lock);

/* The one allowed subscriber; NULL while nobody listens. */
static struct bt_conn *subscriber;
static struct k_spinlock subscriber_lock;

static struct bt_conn *subscriber_get(void)
{
	struct bt_conn *conn = NULL;
	k_spinlock_key_t key = k_spin_lock(&subscriber_lock);

	if (subscriber) conn = bt_conn_ref(subscriber);
	k_spin_unlock(&subscriber_lock, key);
	return conn;
}

static void subscriber_set(struct bt_conn *conn, bool subscribed)
{
	struct bt_conn *old;
	k_spinlock_key_t key;

	if (subscribed && conn) bt_conn_ref(conn);
	key = k_spin_lock(&subscriber_lock);
	old = subscriber;
	subscriber = (subscribed && conn) ? conn : NULL;
	k_spin_unlock(&subscriber_lock, key);
	if (old) bt_conn_unref(old);
}

static void log_ccc_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
	ARG_UNUSED(attr);
	if (!(value & BT_GATT_CCC_NOTIFY)) {
		subscriber_set(NULL, false);
		LOG_INF("BLE log streaming stopped");
	}
}

/* The managed CCC write runs after the AUTHEN permission check, so only a
 * bonded phone reaches here. */
static ssize_t log_ccc_write(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			     uint16_t value)
{
	ARG_UNUSED(attr);

	if (value & BT_GATT_CCC_NOTIFY) {
		LOG_INF("BLE log streaming enabled");
	} else {
		LOG_INF("BLE log streaming stopped");
	}
	subscriber_set(conn, (value & BT_GATT_CCC_NOTIFY) != 0);
	return sizeof(value);
}

void ble_log_disconnected(struct bt_conn *conn)
{
	k_spinlock_key_t key = k_spin_lock(&subscriber_lock);
	bool match = subscriber && conn && subscriber == conn;

	k_spin_unlock(&subscriber_lock, key);
	if (match) {
		subscriber_set(NULL, false);
		LOG_INF("BLE log streaming stopped");
	}
}

void ble_log_suspend(void)
{
	subscriber_set(NULL, false);
}

/* Blocking only on the controller's buffers and never on the peer: the
 * notification goes out with the next connection event. A stalled phone
 * back-pressures into the retry cap and the rest of the line is dropped. */
static void send_line(const struct ble_log_line *line)
{
	struct bt_conn *conn = subscriber_get();
	uint16_t chunk_max;
	size_t offset = 0;
	int64_t deadline = k_uptime_get() + 1000;

	if (!conn) return;

	chunk_max = bt_gatt_get_mtu(conn) - 3;
	while (offset < line->length) {
		size_t n = MIN(line->length - offset, chunk_max);
		int err = bt_gatt_notify(conn, &nus_log_service.attrs[1],
					 &line->text[offset], n);

		if (err == 0) {
			offset += n;
			continue;
		}
		if (err == -EBUSY || err == -ENOMEM || err == -EAGAIN) {
			if (k_uptime_get() >= deadline) break;
			k_sleep(K_MSEC(20));
			continue;
		}
		/* The link is gone or unsecured; stop streaming to it. */
		if (err == -ENOTCONN || err == -EACCES || err == -ECONNRESET) {
			subscriber_set(NULL, false);
		}
		break;
	}
	bt_conn_unref(conn);
}

static void capture_byte_locked(uint8_t byte)
{
	if (byte == '\n') {
		struct ble_log_line line;
		size_t len = assembly_len;

		if (len == 0) return;
		memcpy(line.text, assembly, len);
		line.text[len++] = '\r';
		line.text[len++] = '\n';
		line.length = (uint8_t)len;
		assembly_len = 0;
		if (k_msgq_put(&ble_lines, &line, K_NO_WAIT) != 0) {
			struct ble_log_line oldest;

			/* Drop the oldest line instead of the newest; the
			 * stored log keeps everything. */
			if (k_msgq_get(&ble_lines, &oldest, K_NO_WAIT) == 0) {
				(void)k_msgq_put(&ble_lines, &line, K_NO_WAIT);
			}
		}
		return;
	}
	if (byte == '\r' || assembly_len >= BLE_LOG_LINE_MAX) return;
	assembly[assembly_len++] = byte;
}

void ble_log_capture_byte(uint8_t byte)
{
	k_mutex_lock(&capture_lock, K_FOREVER);
	capture_byte_locked(byte);
	k_mutex_unlock(&capture_lock);
}

void ble_log_terminal_feed(const char *text)
{
	k_mutex_lock(&capture_lock, K_FOREVER);
	while (*text) capture_byte_locked((uint8_t)*text++);
	k_mutex_unlock(&capture_lock);
}

static void ble_log_thread(void *a, void *b, void *c)
{
	struct ble_log_line line;

	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	while (true) {
		k_msgq_get(&ble_lines, &line, K_FOREVER);
		send_line(&line);
	}
}
K_THREAD_DEFINE(ble_log_thread_id, 1536, ble_log_thread, NULL, NULL, NULL,
		K_PRIO_PREEMPT(9), 0, 0);
