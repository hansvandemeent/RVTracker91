#include <errno.h>
#include <limits.h>
#include <nrf_modem_gnss.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/spinlock.h>
#include "gnss.h"
#include "status_light.h"

LOG_MODULE_REGISTER(gnss, LOG_LEVEL_INF);

static struct k_spinlock location_lock;
static struct gnss_location latest_location;
static bool location_valid;
static bool configured;
static bool running;

static bool coordinate_to_e6(double coordinate, int32_t *result)
{
	double scaled = coordinate * 1000000.0;
	if (scaled < (double)INT32_MIN || scaled > (double)INT32_MAX) return false;
	*result = (int32_t)(scaled >= 0.0 ? scaled + 0.5 : scaled - 0.5);
	return true;
}

static void gnss_event_handler(int event_id)
{
	struct nrf_modem_gnss_pvt_data_frame pvt;
	int err;

	switch (event_id) {
	case NRF_MODEM_GNSS_EVT_PERIODIC_WAKEUP:
		status_light_set(STATUS_GNSS_SEARCH);
		break;
	case NRF_MODEM_GNSS_EVT_FIX:
		{
		int32_t latitude_e6, longitude_e6;
		unsigned int tracked = 0, used = 0;
		err = nrf_modem_gnss_read(&pvt, sizeof(pvt), NRF_MODEM_GNSS_DATA_PVT);
		if (err) {
			LOG_WRN("Could not read GNSS PVT: %d", err);
			return;
		}
		for (size_t i = 0; i < NRF_MODEM_GNSS_MAX_SATELLITES; i++) {
			if (!pvt.sv[i].sv) continue;
			tracked++;
			if (pvt.sv[i].flags & NRF_MODEM_GNSS_SV_FLAG_USED_IN_FIX) used++;
		}
		if (!(pvt.flags & NRF_MODEM_GNSS_PVT_FLAG_FIX_VALID) ||
		    !coordinate_to_e6(pvt.latitude, &latitude_e6) ||
		    !coordinate_to_e6(pvt.longitude, &longitude_e6)) {
			LOG_WRN("Ignoring invalid GNSS fix");
			return;
		}
		k_spinlock_key_t key = k_spin_lock(&location_lock);
		latest_location.latitude_e6 = latitude_e6;
		latest_location.longitude_e6 = longitude_e6;
		location_valid = true;
		k_spin_unlock(&location_lock, key);
		status_light_set(STATUS_GNSS_FIX);
		LOG_INF("Valid GNSS fix: %u of %u satellites used", used, tracked);
		break;
		}
	default:
		break;
	}
}

int gnss_init(void)
{
	int err;

	if (running) return 0;
	if (!configured) {
		err = nrf_modem_gnss_event_handler_set(gnss_event_handler);
		if (err) return err;
		configured = true;
	}
	err = nrf_modem_gnss_use_case_set(NRF_MODEM_GNSS_USE_CASE_MULTIPLE_HOT_START);
	if (err) return err;
	err = nrf_modem_gnss_fix_interval_set(0);
	if (err) return err;
	err = nrf_modem_gnss_fix_retry_set(0);
	if (err) return err;
	err = nrf_modem_gnss_start();
	if (!err) {
		running = true;
		status_light_set(STATUS_GNSS_SEARCH);
		LOG_INF("GNSS acquisition started");
	}
	return err;
}

int gnss_stop(void)
{
	if (!running) return 0;
	int err = nrf_modem_gnss_stop();
	if (!err) running = false;
	return err;
}

void gnss_clear_fix(void)
{
	k_spinlock_key_t key = k_spin_lock(&location_lock);
	location_valid = false;
	k_spin_unlock(&location_lock, key);
}

bool gnss_location_get(struct gnss_location *location)
{
	if (!location) return false;
	k_spinlock_key_t key = k_spin_lock(&location_lock);
	bool valid = location_valid;
	if (valid) *location = latest_location;
	k_spin_unlock(&location_lock, key);
	return valid;
}
