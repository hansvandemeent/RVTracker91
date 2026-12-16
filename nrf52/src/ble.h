#ifndef RVTRACER_BLE_H_
#define RVTRACER_BLE_H_

#include <stdbool.h>
#include <stddef.h>
#include <zephyr/bluetooth/addr.h>

/* A complete BLE name fits in one advertisement packet. */
#define BLE_TAG_NAME_MAX 29
/* Paired phones remembered for presence; bounded by the bond slots. */
#define BLE_PHONES_MAX CONFIG_BT_MAX_PAIRED

int ble_init(void);
/* Opens a limited-time window during which new BLE devices may pair. */
void ble_pairing_open(void);
/* Stores the advertised tag name and scans for it; an empty name stops
 * scanning. The name survives resets. */
int ble_tag_set(const char *name);
const char *ble_tag_get(void);
/* Copies the identity address of paired phone <index>; false when absent.
 * Indexes are contiguous from 0. */
bool ble_phone_key_get(int index, char *buffer, size_t length);
/* True while the configured tag is connected or was seen in the last 30
 * seconds. */
bool ble_tag_present(void);
/* Force arm keeps the whole Bluetooth stack down: suspend stops the
 * advertising, scanning, and connection work, then disables the controller.
 * Resume re-enables it and reloads the settings, because the disable clears
 * the in-RAM identity and bond keys. */
int ble_suspend(void);
int ble_resume(void);

#endif
