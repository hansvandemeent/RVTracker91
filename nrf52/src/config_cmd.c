/* Terminal configuration commands forwarded to the nRF91 over UART0. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#if defined(CONFIG_BT)
#include "ble.h"
#endif
#include "../../shared/config_wire.h"
#include "../../shared/wall_clock.h"
#include "config_cmd.h"
#include "debug_log.h"
#include "force_arm.h"
#include "log_store.h"
#include "nrf91_uart.h"
#include "sensitivity.h"
#include "usb_console.h"

#define CONFIG_ACK_TIMEOUT K_SECONDS(8)

LOG_MODULE_REGISTER(config_cmd, CONFIG_LOG_DEFAULT_LEVEL);
static K_SEM_DEFINE(save_ack, 0, 1);
static atomic_t pending_id;
static atomic_t ack_result;
static uint32_t next_id;
/* Staged edits start as a copy of the nRF91 settings and are never overwritten
 * by later CFGM replies, so a periodic CFGGET cannot discard in-progress edits. */
static struct device_config staged;
static bool staged_valid;
static char tx_line[CFG_LINE_SIZE];
static char apn_hex[CFG_APN_SIZE * 2];
static char url_hex[CFG_WEBHOOK_URL_SIZE * 2];
static char fence_hex[CFG_FENCE_SIZE * 2];

/* Commands can arrive from the USB and the BLE terminal; run one at a time. */
static K_MUTEX_DEFINE(cmd_lock);

static void execute_command(char *line);

static void stage_defaults(void)
{
	memset(&staged, 0, sizeof(staged));
}

static void print_help(void)
{
	usb_console_write(
		"Commands:\n"
		"  SHOW              show current settings\n"
		"  APN <value>       LTE access point name; APN without a value\n"
		"                    uses the network default\n"
		"  WEBHOOK <url>     HTTPS webhook URL, https://host/path\n"
		"  FENCE <radius>    fence radius in metres; the centre is\n"
		"                    learned from the tracker's fixes; FENCE\n"
		"                    without a value clears the fence\n"
		"  TAG <name>        nearby BLE tag's advertised name; the tracker\n"
		"                    disarms while the tag or a paired phone is\n"
		"                    seen. TAG without a value stops scanning\n"
		"  FORCEARM 1|0      force the armed state; Bluetooth is off while\n"
		"                    forced. FORCEARM without a value shows the state\n"
		"  GPS <lat> <lon>   simulate the position in degrees; no GNSS search\n"
		"  GPS               stop simulating; use GNSS again\n"
		"  DEBUGLOG 1|0      deliver every log line when 1; when 0 only the\n"
		"                    LTE send reasons and skipped-send warnings\n"
		"  SENSITIVITY 1-10  movement threshold; 1 large movements and shocks,\n"
		"                    10 little movements\n"
		"  SAVE              validate and save on the nRF91\n"
		"  PAIR              allow a new BLE device to pair for a limited time\n"
		"  LOG               print the stored log lines\n"
		"  CLEARLOG          erase the stored log lines\n");
}

static void print_staged(void)
{
	if (!staged_valid) {
		usb_console_write("Settings not received from the nRF91 yet\n");
		return;
	}
	char line[CFG_LINE_SIZE];

	int len = snprintk(line, sizeof(line),
			   "APN: %s\nWebhook: %s\nFence: %s\n",
			   staged.apn[0] ? staged.apn : "(network default)",
			   staged.webhook_url[0] ? staged.webhook_url : "(not set)",
			   staged.fence[0] ? staged.fence : "(not set)");
	if (len > 0 && len < sizeof(line)) usb_console_write(line);
#if defined(CONFIG_BT)
	const char *tag = ble_tag_get();

	if (tag[0]) {
		len = snprintk(line, sizeof(line), "Tag: %s\n", tag);
		if (len > 0 && len < sizeof(line)) usb_console_write(line);
	}
	for (int i = 0; i < BLE_PHONES_MAX; i++) {
		char phone[BT_ADDR_LE_STR_LEN];

		if (!ble_phone_key_get(i, phone, sizeof(phone))) break;
		len = snprintk(line, sizeof(line), "Phone: %s\n", phone);
		if (len > 0 && len < sizeof(line)) usb_console_write(line);
	}
#endif
	len = snprintk(line, sizeof(line), "Debug log: %s\n",
		       debug_log_enabled() ? "on" : "off");
	if (len > 0 && len < sizeof(line)) usb_console_write(line);
	len = snprintk(line, sizeof(line), "Force arm: %s\n",
		       force_arm_get() ? "on" : "off");
	if (len > 0 && len < sizeof(line)) usb_console_write(line);
	len = snprintk(line, sizeof(line), "Sensitivity: %u\n", sensitivity_get());
	if (len > 0 && len < sizeof(line)) usb_console_write(line);
}

/* Returns the value part of "CMD value"; "" when the command has no value. */
static const char *command_value(const char *line, const char *command)
{
	size_t length = strlen(command);
	if (strncmp(line, command, length) != 0) return NULL;
	const char *value = line + length;
	while (*value == ' ') value++;
	return value;
}

static bool stage_text(char *dst, size_t capacity, const char *value)
{
	if (strlen(value) >= capacity) {
		usb_console_write("ERROR: value too long\n");
		return false;
	}
	for (const char *p = value; *p; p++) {
		if (*p < 0x20 || *p > 0x7e) {
			usb_console_write("ERROR: use printable ASCII characters\n");
			return false;
		}
	}
	strcpy(dst, value);
	return true;
}

static int save_to_nrf91(void)
{
	if (!cfg_hex_encode(apn_hex, sizeof(apn_hex), staged.apn) ||
	    !cfg_hex_encode(url_hex, sizeof(url_hex), staged.webhook_url) ||
	    !cfg_hex_encode(fence_hex, sizeof(fence_hex), staged.fence)) return -EINVAL;
	if (++next_id == 0) ++next_id;
	int len = snprintk(tx_line, sizeof(tx_line), "CFG1|%u|%s|%s|%s\n",
			   next_id, apn_hex, url_hex, fence_hex);
	if (len < 0 || len >= sizeof(tx_line)) return -EINVAL;
	k_sem_reset(&save_ack);
	atomic_set(&ack_result, 0);
	atomic_set(&pending_id, (atomic_val_t)next_id);
	nrf91_uart_send(tx_line);
	int ret = k_sem_take(&save_ack, CONFIG_ACK_TIMEOUT);
	atomic_set(&pending_id, 0);
	if (ret) return -ETIMEDOUT;
	return atomic_get(&ack_result) == 1 ? 0 : -EIO;
}

void config_cmd_execute(char *line)
{
	k_mutex_lock(&cmd_lock, K_FOREVER);
	execute_command(line);
	k_mutex_unlock(&cmd_lock);
}

static void execute_command(char *line)
{
	const char *value;

	if (strcmp(line, "HELP") == 0) {
		print_help();
		return;
	}
	if (strcmp(line, "SHOW") == 0) {
		print_staged();
		return;
	}
	if ((value = command_value(line, "APN")) != NULL) {
		if (stage_text(staged.apn, sizeof(staged.apn), value)) {
			usb_console_write(staged.apn[0] ?
				"OK: APN staged; use SAVE to store it\n" :
				"OK: APN cleared; SAVE uses the network default\n");
		}
		return;
	}
	if ((value = command_value(line, "WEBHOOK")) != NULL) {
		if (!value[0]) {
			usb_console_write("ERROR: a webhook URL is required\n");
			return;
		}
		if (!cfg_valid_webhook_url(value)) {
			usb_console_write("ERROR: use https://host/path\n");
			return;
		}
		if (stage_text(staged.webhook_url, sizeof(staged.webhook_url), value)) {
			usb_console_write("OK: webhook staged; use SAVE to store it\n");
		}
		return;
	}
	if ((value = command_value(line, "FENCE")) != NULL) {
		if (!value[0]) {
			staged.fence[0] = '\0';
			usb_console_write("OK: fence cleared; SAVE removes it\n");
			return;
		}
		if (!cfg_parse_fence(value, NULL)) {
			usb_console_write("ERROR: use FENCE <radius> in metres, e.g. FENCE 200\n");
			return;
		}
		strcpy(staged.fence, value);
		usb_console_write("OK: fence staged; use SAVE to store it\n");
		return;
	}
#if defined(CONFIG_BT)
	if ((value = command_value(line, "TAG")) != NULL) {
		char name[BLE_TAG_NAME_MAX + 1];
		size_t length;

		if (!stage_text(name, sizeof(name), value)) return;
		length = strlen(name);
		while (length && name[length - 1] == ' ') name[--length] = '\0';
		if (ble_tag_set(name)) {
			usb_console_write("ERROR: the tag name could not be stored\n");
		} else if (name[0]) {
			int len = snprintk(tx_line, sizeof(tx_line),
					   "OK: scanning for tag %s; nearby disarms the tracker\n",
					   name);
			if (len > 0 && len < sizeof(tx_line)) usb_console_write(tx_line);
		} else {
			usb_console_write("OK: tag cleared; scanning stopped\n");
		}
		return;
	}
#endif
	if ((value = command_value(line, "FORCEARM")) != NULL) {
		bool on;
		int ret;

		if (!value[0]) {
			int len = snprintk(tx_line, sizeof(tx_line),
					   "Force arm: %s\n",
					   force_arm_get() ? "on" : "off");
			if (len > 0 && len < sizeof(tx_line)) usb_console_write(tx_line);
			return;
		}
		if (strcmp(value, "0") == 0) on = false;
		else if (strcmp(value, "1") == 0) on = true;
		else {
			usb_console_write("ERROR: use FORCEARM 1 or FORCEARM 0\n");
			return;
		}
		ret = force_arm_set(on);
		if (ret == -EIO) {
			usb_console_write("ERROR: the force arm setting could not be stored\n");
			return;
		}
		int len = snprintk(tx_line, sizeof(tx_line), on ?
			"OK: force armed; Bluetooth is off and the tracker stays armed\n" :
			"OK: force arm off; BLE presence decides arming again\n");
		if (len > 0 && len < sizeof(tx_line)) usb_console_write(tx_line);
		if (ret) {
			len = snprintk(tx_line, sizeof(tx_line),
				       "WARNING: the Bluetooth change failed (%d)\n", ret);
			if (len > 0 && len < sizeof(tx_line)) usb_console_write(tx_line);
		}
		return;
	}
	if ((value = command_value(line, "DEBUGLOG")) != NULL) {
		bool on;

		if (!value[0] || strcmp(value, "0") == 0) on = false;
		else if (strcmp(value, "1") == 0) on = true;
		else {
			usb_console_write("ERROR: use DEBUGLOG 1 or DEBUGLOG 0\n");
			return;
		}
		debug_log_set(on);
		usb_console_write(on ?
			"OK: debug log on; every log line is delivered\n" :
			"OK: debug log off; only LTE send reasons are delivered\n");
		return;
	}
	if ((value = command_value(line, "SENSITIVITY")) != NULL) {
		char *end;
		long level = strtol(value, &end, 10);

		if (end == value || *end || level < 1 || level > 10) {
			usb_console_write("ERROR: use SENSITIVITY 1-10\n");
			return;
		}
		if (sensitivity_set((unsigned int)level)) {
			usb_console_write("ERROR: the sensitivity could not be stored\n");
			return;
		}
		int len = snprintk(tx_line, sizeof(tx_line), "SENS|%ld\n", level);
		if (len > 0 && len < sizeof(tx_line)) nrf91_uart_send(tx_line);
		len = snprintk(tx_line, sizeof(tx_line),
			       "OK: movement sensitivity %ld; 1 large movements and shocks, 10 little\n",
			       level);
		if (len > 0 && len < sizeof(tx_line)) usb_console_write(tx_line);
		return;
	}
	if ((value = command_value(line, "GPS")) != NULL) {
		if (!value[0]) {
			nrf91_uart_send("GPS|\n");
			usb_console_write("OK: GPS simulation off; using GNSS\n");
			return;
		}
		char *end;
		double latitude = strtod(value, &end);
		while (*end == ' ') end++;
		double longitude = strtod(end, &end);
		if (end == value || *end ||
		    latitude < -90.0 || latitude > 90.0 ||
		    longitude < -180.0 || longitude > 180.0) {
			usb_console_write("ERROR: use GPS <lat> <lon> in degrees, e.g. GPS 52.1 5.1\n");
			return;
		}
		int len = snprintk(tx_line, sizeof(tx_line), "GPS|%ld|%ld\n",
				   (long)(latitude * 1000000.0 + (latitude < 0 ? -0.5 : 0.5)),
				   (long)(longitude * 1000000.0 + (longitude < 0 ? -0.5 : 0.5)));
		if (len < 0 || len >= sizeof(tx_line)) {
			usb_console_write("ERROR: GPS position does not fit\n");
			return;
		}
		nrf91_uart_send(tx_line);
		usb_console_write("OK: GPS simulation set\n");
		return;
	}
	if (strcmp(line, "SAVE") == 0) {
		if (!staged_valid) {
			usb_console_write("ERROR: settings not received from the nRF91 yet\n");
			return;
		}
		if ((staged.apn[0] && !cfg_valid_hostname(staged.apn)) ||
		    !cfg_valid_webhook_url(staged.webhook_url) ||
		    (staged.fence[0] && !cfg_parse_fence(staged.fence, NULL))) {
			usb_console_write("ERROR: invalid APN, webhook URL or fence; use SHOW\n");
			return;
		}
		int ret = save_to_nrf91();
		if (ret == -ETIMEDOUT) {
			usb_console_write("ERROR: no confirmation from the nRF91; settings may have been saved\n");
		} else if (ret) {
			usb_console_write("ERROR: the nRF91 could not save the settings\n");
		} else {
			usb_console_write("OK: saved on nRF91\n");
		}
		return;
	}
	if (strcmp(line, "PAIR") == 0) {
#if defined(CONFIG_BT)
		if (force_arm_get()) {
			usb_console_write("ERROR: Bluetooth is off; use FORCEARM 0 first\n");
			return;
		}
		ble_pairing_open();
		usb_console_write("OK: BLE pairing enabled for a limited time\n");
#else
		usb_console_write("ERROR: Bluetooth is not enabled\n");
#endif
		return;
	}
	if (strcmp(line, "LOG") == 0) {
		char entry[LOG_STORE_LINE_MAX];
		char header[32];
		size_t count = log_store_count();

		int len = snprintk(header, sizeof(header), "Log: %u entries\n",
				   (unsigned int)count);
		if (len > 0 && len < sizeof(header)) usb_console_write(header);
		for (size_t i = 0; i < count; i++) {
			if (log_store_read(i, entry, sizeof(entry)) > 0) {
				usb_console_write(entry);
				usb_console_write("\n");
			}
		}
		return;
	}
	if (strcmp(line, "CLEARLOG") == 0) {
		usb_console_write(log_store_clear() ?
			"ERROR: the log could not be erased\n" : "OK: log cleared\n");
		return;
	}
	usb_console_write("ERROR: unknown command; type HELP\n");
}

bool config_cmd_handle_nrf91_line(char *line)
{
	if (strcmp(line, "CFGERR") == 0) {
		LOG_WRN("nRF91 settings storage is not ready");
		return true;
	}
	if (strncmp(line, "CFGA|", 5) == 0) {
		char *parts[3];
		uint32_t id, result;
		if (cfg_split(line, parts, ARRAY_SIZE(parts)) && cfg_parse_u32(parts[1], &id) &&
		    cfg_parse_u32(parts[2], &result) && result <= 1 &&
		    id == (uint32_t)atomic_get(&pending_id)) {
			atomic_set(&ack_result, result ? 1 : -1);
			k_sem_give(&save_ack);
		}
		return true;
	}
	if (strncmp(line, "CLOCK|", 6) == 0) {
		char *end;
		long long epoch = strtoll(line + 6, &end, 10);

		if (*end == '|' && epoch > 0) {
			wall_clock_set(epoch, (int)strtol(end + 1, NULL, 10));
		} else {
			LOG_WRN("Ignoring invalid nRF91 clock message");
		}
		return true;
	}
	if (strncmp(line, "CFGM|", 5) == 0) {
		char *parts[4];
		char field[CFG_APN_SIZE > CFG_WEBHOOK_URL_SIZE ?
			   CFG_APN_SIZE : CFG_WEBHOOK_URL_SIZE];

		if (staged_valid) return true;
		if (!cfg_split(line, parts, ARRAY_SIZE(parts)) ||
		    !cfg_hex_decode(field, sizeof(field), parts[1]) ||
		    !cfg_hex_decode(field, sizeof(field), parts[2]) ||
		    !cfg_hex_decode(field, sizeof(field), parts[3])) {
			LOG_WRN("Ignoring invalid nRF91 settings message");
			return true;
		}
		stage_defaults();
		if (!cfg_hex_decode(staged.apn, sizeof(staged.apn), parts[1]) ||
		    !cfg_hex_decode(staged.webhook_url, sizeof(staged.webhook_url), parts[2]) ||
		    !cfg_hex_decode(staged.fence, sizeof(staged.fence), parts[3])) {
			stage_defaults();
			return true;
		}
		staged_valid = true;
		return true;
	}
	return false;
}
