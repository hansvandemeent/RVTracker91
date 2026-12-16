#include <ctype.h>
#include <errno.h>
#include <string.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/printk.h>

#include "ble.h"
#include "ble_log.h"
#include "force_arm.h"

LOG_MODULE_REGISTER(ble, CONFIG_LOG_DEFAULT_LEVEL);

static atomic_t pairing_allowed;
/* Force arm keeps the whole Bluetooth stack down; while it is set nothing
 * restarts the radio work behind the suspend. */
static bool suspended;

/* The tracker disarms while a BLE tag with the configured name shows up in
 * nearby advertisements; Find My style tags advertise every few seconds. */
#define TAG_PRESENCE_TIMEOUT_MS 30000

static char tag_name[BLE_TAG_NAME_MAX + 1];
static atomic_t tag_last_seen; /* k_uptime_get_32() of the latest match; 0 = none */
static atomic_t tag_scanning;
static struct bt_conn *tag_conn; /* held connection; presence rides on it */
static int64_t tag_create_last; /* last connect attempt, for the retry backoff */
static bt_addr_le_t tag_addr; /* address of the latest sighting */
static bool tag_matched; /* the parsed advertisement carried the tag name */
/* Identity addresses of paired phones. iOS rotates the advertised address,
 * but the host resolves every advertisement of a bonded peer before the scan
 * callback sees it, so the identities keep showing up. Empty slots hold
 * BT_ADDR_LE_ANY. */
static bt_addr_le_t phone_keys[BLE_PHONES_MAX];
static atomic_t phone_seen; /* k_uptime_get_32() of the latest sighting; 0 = none */

static bool phone_known(void)
{
	for (int i = 0; i < BLE_PHONES_MAX; i++) {
		if (bt_addr_le_cmp(&phone_keys[i], BT_ADDR_LE_ANY) != 0) return true;
	}
	return false;
}

static bool presence_scan_needed(void)
{
	return tag_name[0] || phone_known();
}

static bool tag_ad_matches(struct bt_data *data, void *user_data)
{
	size_t length = strlen(tag_name);

	ARG_UNUSED(user_data);
	if (data->type != BT_DATA_NAME_COMPLETE && data->type != BT_DATA_NAME_SHORTENED) {
		return true;
	}
	if (data->data_len != length) return true;
	for (size_t i = 0; i < length; i++) {
		if (tolower((unsigned char)data->data[i]) != tolower((unsigned char)tag_name[i])) {
			return true;
		}
	}
	atomic_set(&tag_last_seen, (atomic_val_t)k_uptime_get_32());
	tag_matched = true;
	return false;
}

static void tag_connect_start(struct k_work *work);
static void tag_scan_restart(void);

static K_WORK_DEFINE(tag_connect_work, tag_connect_start);

static void tag_scan_recv(const struct bt_le_scan_recv_info *info, struct net_buf_simple *buf)
{
	for (int i = 0; i < BLE_PHONES_MAX; i++) {
		if (bt_addr_le_cmp(info->addr, &phone_keys[i]) == 0) {
			atomic_set(&phone_seen, (atomic_val_t)k_uptime_get_32());
			break;
		}
	}
	if (!tag_name[0]) return;
	tag_matched = false;
	(void)bt_data_parse(buf, tag_ad_matches, NULL);
	if (tag_matched) {
		bt_addr_le_copy(&tag_addr, info->addr);
		k_work_submit(&tag_connect_work);
	}
}

/* Holding a connection keeps the tag visible even when it stops advertising
 * and blocks the owner's phone from connecting and silencing it. */
static void tag_connect_start(struct k_work *work)
{
	struct bt_le_conn_param *conn_param = BT_LE_CONN_PARAM(320, 400, 4, 600);
	int err;

	ARG_UNUSED(work);
	if (tag_conn || k_uptime_get() - tag_create_last < 10000) return;
	/* Initiating cannot run while the explicit scanner runs; stop it and
	 * restart once the attempt is decided. While connected the scanner
	 * stays off and presence rides on the connection. */
	if (atomic_get(&tag_scanning)) {
		atomic_clear(&tag_scanning);
		(void)bt_le_scan_stop();
	}
	err = bt_conn_le_create(&tag_addr,
				BT_CONN_LE_CREATE_CONN,
				conn_param, &tag_conn);
	if (err) {
		tag_conn = NULL;
		tag_create_last = k_uptime_get();
		LOG_WRN("Tag connect failed: %d", err);
		tag_scan_restart();
	}
}

static struct bt_le_scan_cb tag_scan_cb = { .recv = tag_scan_recv };

static int tag_scan_start(void)
{
	/* Active scanning fetches the tag name from scan responses; the
	 * 300 ms interval with a 60 ms window keeps the radio mostly idle
	 * while still catching advertisements every few seconds. */
	struct bt_le_scan_param param = {
		.type = BT_LE_SCAN_TYPE_ACTIVE,
		.options = BT_LE_SCAN_OPT_NONE,
		.interval = 480, /* 300 ms */
		.window = 96, /* 60 ms */
	};
	int ret = bt_le_scan_start(&param, NULL);

	if (ret == -EALREADY) return 0;
	if (ret) {
		LOG_WRN("BLE tag scanning failed to start: %d", ret);
		return ret;
	}
	atomic_set(&tag_scanning, 1);
	if (tag_name[0]) LOG_INF("BLE scanning for tag %s", tag_name);
	else LOG_INF("BLE scanning for the paired phone");
	return 0;
}

static void tag_scan_restart(void)
{
	if (suspended) return;
	if (presence_scan_needed() && !atomic_get(&tag_scanning)) (void)tag_scan_start();
}

int ble_tag_set(const char *name)
{
	if (tag_conn) bt_conn_disconnect(tag_conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
	if (name[0]) {
		int ret = settings_save_one("rvtracer/tag", name, strlen(name));

		if (ret) {
			LOG_WRN("BLE tag name could not be stored: %d", ret);
			return ret;
		}
		strcpy(tag_name, name);
		atomic_set(&tag_last_seen, 0);
		if (suspended) return 0;
		return tag_scan_start();
	}
	(void)settings_delete("rvtracer/tag");
	tag_name[0] = '\0';
	if (atomic_get(&tag_scanning) && !presence_scan_needed()) {
		atomic_clear(&tag_scanning);
		(void)bt_le_scan_stop();
		LOG_INF("BLE tag scanning stopped");
	}
	return 0;
}

const char *ble_tag_get(void) { return tag_name; }

bool ble_phone_key_get(int index, char *buffer, size_t length)
{
	if (!buffer || !length || index < 0 || index >= BLE_PHONES_MAX) return false;
	if (bt_addr_le_cmp(&phone_keys[index], BT_ADDR_LE_ANY) == 0) return false;
	int n = snprintk(buffer, length, "%s", bt_addr_le_str(&phone_keys[index]));
	return n > 0 && n < length;
}

bool ble_tag_present(void)
{
	uint32_t now = (uint32_t)k_uptime_get_32();
	uint32_t last;

	if (tag_conn) return true;
	last = (uint32_t)atomic_get(&tag_last_seen);
	if (last && now - last < TAG_PRESENCE_TIMEOUT_MS) return true;
	last = (uint32_t)atomic_get(&phone_seen);
	return last && now - last < TAG_PRESENCE_TIMEOUT_MS;
}

/* The name is stored with the existing settings backend and is loaded
 * together with the pairing bonds during ble_init(). */
static int tag_settings_set(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg)
{
	if (strcmp(key, "phone") == 0) {
		bool ok;

		if (len == sizeof(phone_keys)) {
			ok = read_cb(cb_arg, phone_keys, len) == (int)len;
		} else if (len == sizeof(phone_keys[0])) {
			/* A single phone stored by an earlier version. */
			ok = read_cb(cb_arg, &phone_keys[0], len) == (int)len;
		} else {
			ok = false;
		}
		if (!ok) {
			memset(phone_keys, 0, sizeof(phone_keys));
			return -EIO;
		}
		return 0;
	}
	if (strcmp(key, "tag") || len >= sizeof(tag_name)) return -ENOENT;
	if (read_cb(cb_arg, tag_name, len) != (int)len) {
		tag_name[0] = '\0';
		return -EIO;
	}
	tag_name[len] = '\0';
	return 0;
}
SETTINGS_STATIC_HANDLER_DEFINE(rvtracer_tag, "rvtracer", NULL, tag_settings_set, NULL, NULL);

static void pairing_window_expire(struct k_work *work)
{
	ARG_UNUSED(work);
	if (atomic_set(&pairing_allowed, 0) == 1) {
		LOG_INF("BLE pairing window closed");
	}
}

static K_WORK_DELAYABLE_DEFINE(pairing_window_work, pairing_window_expire);

void ble_pairing_open(void)
{
	if (suspended) {
		LOG_WRN("BLE pairing rejected: Bluetooth is off");
		return;
	}
	if (atomic_set(&pairing_allowed, 1) != 1) {
		LOG_INF("BLE pairing enabled for %d seconds",
			CONFIG_APP_PAIRING_WINDOW_SECONDS);
		(void)k_work_reschedule(&pairing_window_work,
					K_SECONDS(CONFIG_APP_PAIRING_WINDOW_SECONDS));
	}
}

/* The service identifies RVTracer to a future iPhone companion app. */
#define RVTRACER_SERVICE_UUID BT_UUID_128_ENCODE(0x61e9a76d, 0xa678, 0x48f1, 0x8b39, 0xedbf2a97b065)
static const struct bt_uuid_128 service_uuid = BT_UUID_INIT_128(RVTRACER_SERVICE_UUID);
BT_GATT_SERVICE_DEFINE(rvtracer_service, BT_GATT_PRIMARY_SERVICE(&service_uuid));

static const struct bt_data advertisement[] = {
	BT_DATA_BYTES(BT_DATA_FLAGS, BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR),
	BT_DATA_BYTES(BT_DATA_UUID128_ALL, RVTRACER_SERVICE_UUID),
};
static const struct bt_data scan_response[] = {
	BT_DATA(BT_DATA_NAME_COMPLETE, CONFIG_BT_DEVICE_NAME, sizeof(CONFIG_BT_DEVICE_NAME) - 1),
	/* The log stream advertises NUS so generic terminal apps find it. */
	BT_DATA_BYTES(BT_DATA_UUID128_ALL, BLE_LOG_NUS_SERVICE_UUID),
};

static void advertise(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(advertise_work, advertise);

static void advertise(struct k_work *work)
{
	ARG_UNUSED(work);
	if (suspended) return;
	int ret = bt_le_adv_start(BT_LE_ADV_CONN_FAST_1, advertisement,
				  ARRAY_SIZE(advertisement), scan_response,
				  ARRAY_SIZE(scan_response));
	if (ret && ret != -EALREADY) {
		LOG_WRN("BLE advertising failed: %d; retrying", ret);
		(void)k_work_reschedule(&advertise_work, K_SECONDS(2));
	} else if (!ret) {
		LOG_INF("BLE advertising as %s", CONFIG_BT_DEVICE_NAME);
	}
}

static void connected(struct bt_conn *conn, uint8_t err)
{
	if (conn == tag_conn) {
		if (err) {
			LOG_WRN("Tag connection failed: %u", err);
			bt_conn_unref(tag_conn);
			tag_conn = NULL;
			tag_create_last = k_uptime_get();
			tag_scan_restart();
			return;
		}
		LOG_INF("Tag connected");
		return;
	}
	if (err) {
		LOG_WRN("BLE connection failed: %u", err);
		if (!suspended) (void)k_work_reschedule(&advertise_work, K_SECONDS(2));
	} else {
		int ret = bt_conn_set_security(conn, BT_SECURITY_L3);
		LOG_INF("BLE connected; authenticating");
		if (ret) LOG_WRN("BLE security request failed: %d", ret);
	}
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	ble_log_disconnected(conn);
	if (conn == tag_conn) {
		LOG_INF("Tag connection lost: %u", reason);
		bt_conn_unref(tag_conn);
		tag_conn = NULL;
		tag_create_last = k_uptime_get();
		tag_scan_restart();
		return;
	}
	LOG_INF("BLE disconnected: %u", reason);
	if (!suspended) (void)k_work_reschedule(&advertise_work, K_SECONDS(2));
}

/* The identity address lets the tracker recognise the phone in nearby
 * advertisements later; phones are stored the same way as the tag name. */
static void phone_key_learn(struct bt_conn *conn)
{
	struct bt_conn_info info;

	if (bt_conn_get_info(conn, &info) || !bt_addr_le_is_identity(info.le.dst)) return;
	for (int i = 0; i < BLE_PHONES_MAX; i++) {
		if (bt_addr_le_cmp(info.le.dst, &phone_keys[i]) == 0) return;
	}
	for (int i = 0; i < BLE_PHONES_MAX; i++) {
		if (bt_addr_le_cmp(&phone_keys[i], BT_ADDR_LE_ANY) != 0) continue;
		bt_addr_le_copy(&phone_keys[i], info.le.dst);
		if (settings_save_one("rvtracer/phone", &phone_keys, sizeof(phone_keys))) {
			LOG_WRN("Paired phone could not be stored");
			return;
		}
		LOG_INF("Paired phone %s keeps the tracker disarmed when nearby",
			bt_addr_le_str(&phone_keys[i]));
		tag_scan_restart();
		return;
	}
	LOG_WRN("Phone list full; unpair a phone first");
}

static void security_changed(struct bt_conn *conn, bt_security_t level,
			     enum bt_security_err err)
{
	bool trusted = !err && level >= BT_SECURITY_L3 &&
		bt_le_bond_exists(BT_ID_DEFAULT, bt_conn_get_dst(conn));
	LOG_INF("BLE security level %u, trusted: %s", level, trusted ? "yes" : "no");
	if (trusted) phone_key_learn(conn);
}

BT_CONN_CB_DEFINE(ble_callbacks) = {
	.connected = connected,
	.disconnected = disconnected,
	.security_changed = security_changed,
};

static enum bt_security_err pairing_accept(struct bt_conn *conn,
					   const struct bt_conn_pairing_feat *const feat)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(feat);
	if (!atomic_get(&pairing_allowed)) {
		LOG_WRN("BLE pairing rejected: window closed");
		return BT_SECURITY_ERR_PAIR_NOT_ALLOWED;
	}
	return BT_SECURITY_ERR_SUCCESS;
}

static void passkey_display(struct bt_conn *conn, unsigned int passkey)
{
	ARG_UNUSED(conn);
	LOG_INF("BLE pairing passkey: %06u", passkey);
}

static void pairing_cancel(struct bt_conn *conn)
{
	ARG_UNUSED(conn);
	LOG_INF("BLE pairing cancelled");
}

static void pairing_complete(struct bt_conn *conn, bool bonded)
{
	bool trusted = bonded && bt_conn_get_security(conn) >= BT_SECURITY_L3;
	LOG_INF("BLE pairing completed; trusted: %s", trusted ? "yes" : "no");
	if (trusted) phone_key_learn(conn);
}

static struct bt_conn_auth_cb auth_callbacks = {
	.pairing_accept = pairing_accept,
	.passkey_display = passkey_display,
	.cancel = pairing_cancel,
};
static struct bt_conn_auth_info_cb auth_info_callbacks = {
	.pairing_complete = pairing_complete,
};

/* Force arm keeps the whole Bluetooth stack down: stop the advertising,
 * scanning, and connection work first so nothing reschedules behind the
 * disable, then turn the controller off. */
int ble_suspend(void)
{
	int err;

	suspended = true;
	(void)k_work_cancel_delayable(&advertise_work);
	(void)bt_le_adv_stop();
	if (atomic_get(&tag_scanning)) {
		atomic_clear(&tag_scanning);
		(void)bt_le_scan_stop();
	}
	if (tag_conn) {
		struct bt_conn *conn = tag_conn;

		/* The disconnect completion runs the phone path from here on;
		 * our create reference goes with it. */
		tag_conn = NULL;
		(void)bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
		bt_conn_unref(conn);
	}
	ble_log_suspend();
	err = bt_disable();
	if (err) {
		LOG_WRN("Bluetooth disable failed: %d", err);
		return err;
	}
	LOG_INF("Bluetooth off: force arm is on");
	return 0;
}

/* Bringing Bluetooth back re-enables the controller and reloads the
 * settings: the disable clears the in-RAM identity and bond keys. */
int ble_resume(void)
{
	int err;

	if (!suspended) return 0;
	suspended = false;
	err = bt_enable(NULL);
	if (err) {
		LOG_WRN("Bluetooth enable failed: %d", err);
		return err;
	}
	err = settings_load();
	if (err) {
		LOG_WRN("Settings reload failed: %d", err);
		return err;
	}
	if (presence_scan_needed()) (void)tag_scan_start();
	(void)k_work_reschedule(&advertise_work, K_NO_WAIT);
	LOG_INF("Bluetooth on: force arm is off");
	return 0;
}

int ble_init(void)
{
	int ret;

#if DT_NODE_HAS_PROP(DT_PATH(zephyr_user), short_range_rf_fe_enable_gpios)
	/* Thingy:91 X powers its short-range RF front end through this GPIO. */
	static const struct gpio_dt_spec rf_front_end = GPIO_DT_SPEC_GET(
		DT_PATH(zephyr_user), short_range_rf_fe_enable_gpios);

	if (!gpio_is_ready_dt(&rf_front_end)) {
		return -ENODEV;
	}
	ret = gpio_pin_configure_dt(&rf_front_end, GPIO_OUTPUT_ACTIVE);
	if (ret) {
		return ret;
	}
#endif
	ret = bt_conn_auth_cb_register(&auth_callbacks);
	if (ret) return ret;
	ret = bt_conn_auth_info_cb_register(&auth_info_callbacks);
	if (ret) return ret;
	ret = bt_enable(NULL);

	if (ret) {
		return ret;
	}
	bt_le_scan_cb_register(&tag_scan_cb);
	ret = settings_load();
	if (ret) return ret;
	if (force_arm_get()) {
		/* The stored override keeps Bluetooth down from boot on;
		 * the stack came up only to load its settings. */
		(void)ble_suspend();
		return 0;
	}
	if (presence_scan_needed()) (void)tag_scan_start();
	(void)k_work_reschedule(&advertise_work, K_NO_WAIT);
	return 0;
}
