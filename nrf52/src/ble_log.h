#ifndef BLE_LOG_H_
#define BLE_LOG_H_

#include <stdint.h>

struct bt_conn;

/* Live log streaming over BLE as Nordic-UART-style notifications. The
 * stream mirrors the stored log: the DEBUGLOG gate decides which lines
 * are delivered, and only an authenticated (paired) phone that subscribes
 * to the TX characteristic receives them. */

/* Feeds one byte of the captured log stream; call from the log forwarder. */
void ble_log_capture_byte(uint8_t byte);
/* Feeds terminal text (command echoes and replies) into the same stream. */
void ble_log_terminal_feed(const char *text);

/* Stops streaming to a connection that went away. */
void ble_log_disconnected(struct bt_conn *conn);

/* Drops the stream subscriber before the Bluetooth stack goes down. */
void ble_log_suspend(void);

/* Standard Nordic UART Service UUIDs; the TX characteristic carries the
 * log stream so generic NUS terminal apps work unchanged. */
#define BLE_LOG_NUS_SERVICE_UUID \
	BT_UUID_128_ENCODE(0x6e400001, 0xb5a3, 0xf393, 0xe0a9, 0xe50e24dcca9e)

#endif
