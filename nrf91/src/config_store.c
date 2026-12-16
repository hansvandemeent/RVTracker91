#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <zephyr/drivers/flash.h>
#include <zephyr/fs/nvs.h>
#include <zephyr/kernel.h>
#include <zephyr/storage/flash_map.h>
#include "../../shared/wall_clock.h"
#include "config_store.h"
#include "user_button.h"

#define CONFIG_NVS_ID 1
#define CONFIG_MAGIC 0x43464731U
#define CONFIG_VERSION 3U

struct stored_config {
	uint32_t magic;
	uint32_t version;
	struct device_config value;
};

static struct nvs_fs store;
static struct stored_config saved = {
	.magic = CONFIG_MAGIC, .version = CONFIG_VERSION,
};
static bool storage_ready;
K_MUTEX_DEFINE(config_lock);
static const struct device *const data_uart = DEVICE_DT_GET(DT_NODELABEL(uart0));

/* These buffers are used only by the UART receive worker. */
static char tx_line[CFG_LINE_SIZE];
static char apn_hex[CFG_APN_SIZE * 2];
static char url_hex[CFG_WEBHOOK_URL_SIZE * 2];
static char fence_hex[CFG_FENCE_SIZE * 2];
static struct stored_config candidate;

static bool stored_strings_valid(const struct device_config *value)
{
	return memchr(value->apn, '\0', sizeof(value->apn)) &&
		memchr(value->webhook_url, '\0', sizeof(value->webhook_url)) &&
		memchr(value->fence, '\0', sizeof(value->fence));
}

int config_store_init(void)
{
	struct flash_pages_info page;
	int ret;

	store.flash_device = FIXED_PARTITION_DEVICE(config_storage_partition);
	store.offset = FIXED_PARTITION_OFFSET(config_storage_partition);
	if (!device_is_ready(store.flash_device)) return -ENODEV;
	ret = flash_get_page_info_by_offs(store.flash_device, store.offset, &page);
	if (ret) return ret;
	if (!page.size || FIXED_PARTITION_SIZE(config_storage_partition) % page.size ||
	    FIXED_PARTITION_SIZE(config_storage_partition) / page.size < 2) return -EINVAL;
	store.sector_size = page.size;
	store.sector_count = FIXED_PARTITION_SIZE(config_storage_partition) / page.size;
	ret = nvs_mount(&store);
	if (ret) return ret;
	ret = nvs_read(&store, CONFIG_NVS_ID, &candidate, sizeof(candidate));
	if (ret == -ENOENT) {
		storage_ready = true;
		return 0;
	}
	if (ret != sizeof(candidate) || candidate.magic != CONFIG_MAGIC ||
	    candidate.version != CONFIG_VERSION || !stored_strings_valid(&candidate.value)) {
		/* Stale or pre-webhook record: drop it and start unconfigured. */
		if (ret > 0) nvs_delete(&store, CONFIG_NVS_ID);
		memset(&candidate, 0, sizeof(candidate));
		storage_ready = true;
		return 0;
	}
	saved = candidate;
	/* Older firmware stored the fence as "lat,lon,radius"; the centre
	 * is learned from fixes now, so only the radius survives. */
	if (saved.value.fence[0] && !cfg_parse_fence(saved.value.fence, NULL)) {
		double latitude, longitude, radius;

		if (cfg_parse_fence_legacy(saved.value.fence, &latitude,
					   &longitude, &radius)) {
			snprintk(saved.value.fence, sizeof(saved.value.fence),
				 "%d", (int)radius);
		} else {
			saved.value.fence[0] = '\0';
		}
		nvs_write(&store, CONFIG_NVS_ID, &saved, sizeof(saved));
	}
	memset(&candidate, 0, sizeof(candidate));
	storage_ready = true;
	return 0;
}

int config_store_get(struct device_config *value)
{
	if (!value) return -EINVAL;
	k_mutex_lock(&config_lock, K_FOREVER);
	if (!storage_ready) {
		k_mutex_unlock(&config_lock);
		return -EIO;
	}
	*value = saved.value;
	k_mutex_unlock(&config_lock);
	return 0;
}

static void send_metadata(void)
{
	if (!storage_ready ||
	    !cfg_hex_encode(apn_hex, sizeof(apn_hex), saved.value.apn) ||
	    !cfg_hex_encode(url_hex, sizeof(url_hex), saved.value.webhook_url) ||
	    !cfg_hex_encode(fence_hex, sizeof(fence_hex), saved.value.fence)) {
		data_uart_send(data_uart, "CFGERR\n");
		return;
	}
	int len = snprintk(tx_line, sizeof(tx_line), "CFGM|%s|%s|%s\n",
			   apn_hex, url_hex, fence_hex);
	if (len > 0 && len < sizeof(tx_line)) data_uart_send(data_uart, tx_line);
}

static void send_ack(uint32_t id, bool success)
{
	snprintk(tx_line, sizeof(tx_line), "CFGA|%u|%u\n", id, success);
	data_uart_send(data_uart, tx_line);
}

static void send_clock(void)
{
	int64_t epoch_utc;
	int tz_minutes;
	int len;

	if (!wall_clock_get(&epoch_utc, &tz_minutes)) return;
	len = snprintk(tx_line, sizeof(tx_line), "CLOCK|%lld|%d\n",
		       (long long)epoch_utc, tz_minutes);
	if (len > 0 && len < sizeof(tx_line)) data_uart_send(data_uart, tx_line);
}

bool config_store_handle_line(char *line)
{
	char *parts[5];
	uint32_t id;
	bool ok = false;

	if (strcmp(line, "CFGGET") == 0) {
		send_metadata();
		send_clock();
		return true;
	}
	if (strncmp(line, "CFG1|", 5) != 0) return false;
	if (!cfg_split(line, parts, ARRAY_SIZE(parts)) || !cfg_parse_u32(parts[1], &id)) {
		return true;
	}
	candidate = saved;
	if (storage_ready &&
	    cfg_hex_decode(candidate.value.apn, sizeof(candidate.value.apn), parts[2]) &&
	    cfg_hex_decode(candidate.value.webhook_url,
			   sizeof(candidate.value.webhook_url), parts[3]) &&
	    cfg_hex_decode(candidate.value.fence,
			   sizeof(candidate.value.fence), parts[4]) &&
	    (!candidate.value.apn[0] || cfg_valid_hostname(candidate.value.apn)) &&
	    cfg_valid_webhook_url(candidate.value.webhook_url) &&
	    (!candidate.value.fence[0] ||
	     cfg_parse_fence(candidate.value.fence, NULL))) {
		int ret = nvs_write(&store, CONFIG_NVS_ID, &candidate, sizeof(candidate));
		if (ret >= 0) {
			k_mutex_lock(&config_lock, K_FOREVER);
			saved = candidate;
			k_mutex_unlock(&config_lock);
			ok = true;
		}
	}
	memset(&candidate, 0, sizeof(candidate));
	if (ok) send_metadata();
	send_ack(id, ok);
	return true;
}
