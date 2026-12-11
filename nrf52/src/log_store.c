/* Persistent log ring in the dedicated log flash partition. */
#include <errno.h>
#include <string.h>
#include <zephyr/drivers/flash.h>
#include <zephyr/fs/nvs.h>
#include <zephyr/kernel.h>
#include <zephyr/storage/flash_map.h>
#include "log_store.h"

#define LOG_STORE_COUNT 1280
#define LOG_SEQUENCE_ID 1
#define LOG_FIRST_ENTRY_ID 2
#define LOG_TRUNCATED " [truncated]"
#define LOG_SEQUENCE_MAGIC 0x314C4756U

struct log_sequence {
	uint32_t magic;
	uint32_t value;
};

static struct nvs_fs store;
static bool ready;
static uint32_t sequence;
K_MUTEX_DEFINE(log_lock);

/* Line assembler for the raw log stream; only the log forward thread writes. */
static char pending_line[LOG_STORE_LINE_MAX];
static size_t pending_len;
static bool pending_overflow;

int log_store_init(void)
{
	struct flash_pages_info page;
	int ret;

	if (ready) return 0;
	store.flash_device = FIXED_PARTITION_DEVICE(log_partition);
	store.offset = FIXED_PARTITION_OFFSET(log_partition);
	if (!device_is_ready(store.flash_device)) return -ENODEV;
	ret = flash_get_page_info_by_offs(store.flash_device, store.offset, &page);
	if (ret) return ret;
	if (!page.size || FIXED_PARTITION_SIZE(log_partition) % page.size ||
	    FIXED_PARTITION_SIZE(log_partition) / page.size < 2) return -EINVAL;
	store.sector_size = page.size;
	store.sector_count = FIXED_PARTITION_SIZE(log_partition) / page.size;
	ret = nvs_mount(&store);
	if (ret) return ret;
	struct log_sequence header;
	ret = nvs_read(&store, LOG_SEQUENCE_ID, &header, sizeof(header));
	if (ret != sizeof(header) || header.magic != LOG_SEQUENCE_MAGIC) {
		/* A foreign or truncated store: erase and start over. */
		ret = nvs_clear(&store);
		if (ret) return ret;
		ret = nvs_mount(&store);
		if (ret) return ret;
		header.magic = LOG_SEQUENCE_MAGIC;
		header.value = 0;
		if (nvs_write(&store, LOG_SEQUENCE_ID, &header, sizeof(header)) < 0) {
			return -EIO;
		}
		sequence = 0;
	} else {
		sequence = header.value;
	}
	ready = true;
	return 0;
}

static void store_pending(void)
{
	/* Appends never log failures: log_store output loops back through
	 * the same capture path and would repeat forever. */
	uint32_t total = sequence + 1;
	uint16_t id = LOG_FIRST_ENTRY_ID + (uint16_t)(sequence % LOG_STORE_COUNT);

	if (nvs_write(&store, id, pending_line, pending_len + 1) < 0) return;
	sequence = total;
	struct log_sequence header = { LOG_SEQUENCE_MAGIC, total };

	(void)nvs_write(&store, LOG_SEQUENCE_ID, &header, sizeof(header));
}

void log_store_capture_byte(uint8_t byte)
{
	if (!ready) return;
	if (byte == '\r') return;
	if (byte != '\n') {
		if (pending_len + 1 < sizeof(pending_line)) {
			pending_line[pending_len++] = (char)(byte ? byte : '?');
		} else {
			pending_overflow = true;
		}
		return;
	}
	k_mutex_lock(&log_lock, K_FOREVER);
	if (pending_len && !pending_overflow) {
		pending_line[pending_len] = '\0';
		store_pending();
	} else if (pending_overflow) {
		size_t marker = sizeof(LOG_TRUNCATED) - 1;

		if (pending_len < marker) pending_len = marker;
		memcpy(&pending_line[pending_len - marker], LOG_TRUNCATED, marker);
		pending_line[pending_len] = '\0';
		store_pending();
	}
	pending_len = 0;
	pending_overflow = false;
	k_mutex_unlock(&log_lock);
}

size_t log_store_count(void)
{
	k_mutex_lock(&log_lock, K_FOREVER);
	size_t count = sequence < LOG_STORE_COUNT ? (size_t)sequence : LOG_STORE_COUNT;
	k_mutex_unlock(&log_lock);
	return count;
}

int log_store_read(size_t index, char *buf, size_t capacity)
{
	if (!ready || !capacity) return -EINVAL;
	k_mutex_lock(&log_lock, K_FOREVER);
	size_t available = sequence < LOG_STORE_COUNT ? (size_t)sequence : LOG_STORE_COUNT;
	int ret = -EINVAL;

	if (index < available) {
		uint32_t slot = sequence - available + (uint32_t)index;
		uint16_t id = LOG_FIRST_ENTRY_ID + (uint16_t)(slot % LOG_STORE_COUNT);

		ret = nvs_read(&store, id, buf, capacity);
		if (ret > 0) {
			buf[(size_t)ret < capacity ? (size_t)ret : capacity - 1] = '\0';
		}
	}
	k_mutex_unlock(&log_lock);
	return ret;
}

int log_store_clear(void)
{
	if (!ready) return -EIO;
	k_mutex_lock(&log_lock, K_FOREVER);
	int ret = nvs_clear(&store);

	if (!ret) {
		ret = nvs_mount(&store);
		if (!ret) {
			sequence = 0;
			struct log_sequence header = { LOG_SEQUENCE_MAGIC, 0 };
			if (nvs_write(&store, LOG_SEQUENCE_ID, &header, sizeof(header)) < 0) {
				ret = -EIO;
			}
		}
	}
	k_mutex_unlock(&log_lock);
	return ret;
}
