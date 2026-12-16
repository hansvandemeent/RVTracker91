/* Background LTE, GNSS, and sensor work with webhook uplink. */
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <modem/lte_lc.h>
#include <modem/nrf_modem_lib.h>
#include <nrf_modem_at.h>
#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>
#include "../../../shared/wall_clock.h"
#include "config_store.h"
#include "gnss.h"
#include "status_light.h"
#include "armed_state.h"
#include "webhook/webhook_telemetry.h"
#include "sensors/accelerometer.h"
#include "sensors/environmental.h"
#include "webhook/webhook_connection.h"

LOG_MODULE_REGISTER(webhook_connection, LOG_LEVEL_INF);

/* The inter-chip UART carries the synced clock to the nRF52840. */
#define DATA_UART DEVICE_DT_GET(DT_NODELABEL(uart0))

void data_uart_send(const struct device *uart, const char *message);

static atomic_t registered;
static atomic_t lte_active;
static atomic_t sample_requested;
static atomic_t location_requested;
static atomic_t sim_active;
static atomic_t sim_latitude_e6;
static atomic_t sim_longitude_e6;
static atomic_t movement_sensitivity = ATOMIC_INIT(5);
static char active_apn[CFG_APN_SIZE];
static bool clock_session_synced;
static int64_t clock_announced_day = -1;

#define LOCATION_CHECK_INTERVAL_MS 300000LL
#define ENVIRONMENT_SAMPLE_INTERVAL_MS 900000LL
#define ENVIRONMENT_FORCE_INTERVAL_MS 3600000LL
#define LOCATION_FORCE_INTERVAL_MS 3600000LL
#define LOCATION_FORCE_RETRY_INTERVAL_MS 300000LL
#define LTE_RETRY_INTERVAL_MS 30000LL
#define MOVEMENT_SEND_COOLDOWN_MS 300000LL
/* After a movement-triggered fix, further movement detections wait out
 * this spacing before they trigger the next fix attempt. */
#define MOVEMENT_FIX_COOLDOWN_MS 300000LL
/* The periodic GNSS check keeps running this long after the last detected
 * movement; a parked tracker skips it until something moves again. */
#define GNSS_MOTION_WINDOW_MS 900000LL
/* Automatic location sends wait out this spacing since the previous
 * location; button presses and GPS simulations are not limited. */
#define LOCATION_SEND_COOLDOWN_MS 300000LL
/* A location is sent once per day even when the tracker has not moved;
 * the heartbeat also runs while disarmed. */
#define LOCATION_HEARTBEAT_INTERVAL_MS 86400000LL
#define EARTH_RADIUS_METERS 6371000.0
#define PI 3.14159265358979323846

/* Read the modem's network time (AT+CCLK?, format "yy/MM/dd,hh:mm:ss±zz")
 * and share it with the nRF52840. */
static void lte_clock_sync(void)
{
	static bool unavailable_warned;
	unsigned int yy, mm, dd, hh, mi, ss;
	int tz_quarters = 0;
	char frame[48];
	int len;
	int64_t epoch_utc;

	/* Some networks leave out the timezone offset. */
	int rc = nrf_modem_at_scanf("AT+CCLK?",
				    "+CCLK: \"%u/%u/%u,%u:%u:%u%d\"",
				    &yy, &mm, &dd, &hh, &mi, &ss, &tz_quarters);
	if (rc != 6 && rc != 7) {
		if (!unavailable_warned) {
			LOG_WRN("LTE date/time unavailable: %d", rc);
			unavailable_warned = true;
		}
		return;
	}

	int tz_minutes = tz_quarters * 15;

	epoch_utc = wall_clock_epoch(2000 + yy, mm, dd, hh, mi, ss) -
		    (int64_t)tz_minutes * 60;
	wall_clock_set(epoch_utc, tz_minutes);
	LOG_DBG("LTE date/time synced: %04u-%02u-%02u %02u:%02u:%02u %+03d%02d",
		2000 + yy, mm, dd, hh, mi, ss, tz_minutes / 60, abs(tz_minutes % 60));
	len = snprintk(frame, sizeof(frame), "CLOCK|%lld|%d\n",
		       (long long)epoch_utc, tz_minutes);
	if (len > 0 && len < sizeof(frame)) data_uart_send(DATA_UART, frame);
}

static void lte_handler(const struct lte_lc_evt *evt)
{
	if (evt->type == LTE_LC_EVT_CELL_UPDATE) {
		LOG_INF("LTE cell: id %u, tracking area %u", evt->cell.id, evt->cell.tac);
		return;
	}
	if (evt->type != LTE_LC_EVT_NW_REG_STATUS) return;
	if (!atomic_get(&lte_active)) return;
	bool connected = evt->nw_reg_status == LTE_LC_NW_REG_REGISTERED_HOME ||
			 evt->nw_reg_status == LTE_LC_NW_REG_REGISTERED_ROAMING;
	atomic_set(&registered, connected);
	status_light_set(connected ? STATUS_LTE_CONNECTED : STATUS_LTE_CONNECTING);
	const char *state = "unknown";
	switch (evt->nw_reg_status) {
	case LTE_LC_NW_REG_NOT_REGISTERED: state = "not registered"; break;
	case LTE_LC_NW_REG_SEARCHING: state = "searching"; break;
	case LTE_LC_NW_REG_REGISTERED_HOME: state = "registered on home network"; break;
	case LTE_LC_NW_REG_REGISTERED_ROAMING: state = "registered while roaming"; break;
	case LTE_LC_NW_REG_REGISTRATION_DENIED: state = "registration denied"; break;
	case LTE_LC_NW_REG_UICC_FAIL: state = "SIM failure"; break;
	case LTE_LC_NW_REG_NO_SUITABLE_CELL: state = "no suitable cell"; break;
	default: break;
	}
	LOG_INF("LTE registration: %s (%d)", state, evt->nw_reg_status);
}

/* Context 0 can only be changed while the modem is offline; an empty APN
 * leaves the network default in place. */
static int lte_activate(const char *apn)
{
	int err;
	char applied_apn[CFG_APN_SIZE];

	status_light_set(STATUS_LTE_CONNECTING);
	if (apn[0]) {
		if (!cfg_valid_hostname(apn)) {
			LOG_ERR("Invalid APN: use letters, digits, dots and hyphens");
			return -EINVAL;
		}
		err = nrf_modem_at_printf("AT+CGDCONT=0,\"IP\",\"%s\"", apn);
		if (err) { LOG_ERR("Failed to configure LTE APN: %d", err); return -EIO; }
		err = nrf_modem_at_scanf("AT+CGDCONT?", "+CGDCONT: 0,\"%*[^\"]\",\"%63[^\"]\"", applied_apn);
		if (err == 1) {
			if (strcmp(applied_apn, apn)) {
				LOG_ERR("Modem APN readback differs from saved APN");
				return -EIO;
			}
			LOG_INF("Modem APN configured: %s", applied_apn);
		} else LOG_WRN("Could not confirm modem APN (result %d)", err);
	} else LOG_INF("Using the network default APN");
	atomic_set(&lte_active, 1);
	err = lte_lc_func_mode_set(LTE_LC_FUNC_MODE_ACTIVATE_LTE);
	if (err) { atomic_clear(&lte_active); return err; }
	strcpy(active_apn, apn);
	return 0;
}

static bool webhook_ready(const struct device_config *config)
{
	return atomic_get(&registered) && cfg_valid_webhook_url(config->webhook_url);
}

static bool sample_and_send(const struct device_config *config,
			    const struct environmental_sample *sample)
{
	struct sensor_measurement measurements[4];
	size_t count = 0;
	int err = environmental_measurements(sample, measurements, ARRAY_SIZE(measurements), &count);
	if (err) LOG_ERR("Environmental measurement collection failed: %d", err);
	LOG_INF("Webhook: %s, APN %s",
		config->webhook_url[0] ? "set" : "(not set)",
		config->apn[0] ? config->apn : "(network default)");
	if (count && webhook_ready(config)) {
		err = webhook_telemetry_send_measurements(config, measurements, count);
		if (err) {
			LOG_WRN("Webhook uplink failed: %d", err);
			status_light_set(STATUS_ERROR);
		} else {
			status_light_clear_error();
		}
		return err == 0;
	} else if (!atomic_get(&registered)) LOG_INF("Webhook upload skipped: LTE not registered");
	else if (!count) LOG_WRN("Webhook upload skipped: no sensor readings");
	else LOG_WRN("Webhook upload skipped: webhook URL not set");
	return false;
}

static double location_distance_meters(const struct gnss_location *from,
				       const struct gnss_location *to)
{
	double latitude_1 = (double)from->latitude_e6 / 1000000.0;
	double latitude_2 = (double)to->latitude_e6 / 1000000.0;
	double delta_latitude = (latitude_2 - latitude_1) * PI / 180.0;
	double delta_longitude = ((double)to->longitude_e6 - from->longitude_e6) * PI / 180000000.0;
	double a = sin(delta_latitude / 2.0) * sin(delta_latitude / 2.0) +
		cos(latitude_1 * PI / 180.0) * cos(latitude_2 * PI / 180.0) *
		sin(delta_longitude / 2.0) * sin(delta_longitude / 2.0);
	return 2.0 * EARTH_RADIUS_METERS * asin(sqrt(a));
}

/* Button presses and GPS simulations always send. Everything else
 * follows the learned fence: the first fix anchors the fence, fixes
 * inside it only send for the daily heartbeat, and a fix outside the
 * fence is a breach that sends while armed and moves the fence centre
 * to the new position. Without a fence the tracker is treated as
 * inside one. The heartbeat also runs while disarmed and doubles as
 * the first send after boot while nothing has been delivered yet. */
static bool location_due(const char *forced_reason, bool armed, int64_t now,
			 const struct device_config *config,
			 struct gnss_location *fence_anchor,
			 bool *fence_have_anchor,
			 int64_t last_location_sent_ms,
			 const struct gnss_location *fix,
			 const char **reason)
{
	double fence_radius;

	if (forced_reason &&
	    (!strcmp(forced_reason, "button press") ||
	     !strcmp(forced_reason, "GPS simulation"))) {
		*reason = forced_reason;
		return true;
	}
	bool fence_set = cfg_parse_fence(config->fence, &fence_radius);
	if (fence_set && *fence_have_anchor) {
		double distance = location_distance_meters(fence_anchor, fix);

		if (distance <= fence_radius) {
			LOG_INF("Location inside the fence: %d m from the centre",
				(int)distance);
		} else {
			LOG_INF("Location outside the fence: %d m from the centre",
				(int)distance);
		}
	}
	/* Automatic sends wait out the spacing since the previous
	 * location; only manual requests skip the wait. Nothing has
	 * been delivered yet right after boot, so nothing waits. */
	if (last_location_sent_ms &&
	    now - last_location_sent_ms < LOCATION_SEND_COOLDOWN_MS) return false;
	if (fence_set) {
		if (!*fence_have_anchor) {
			/* The first fix anchors the learned fence. */
			*fence_anchor = *fix;
			*fence_have_anchor = true;
		} else if (location_distance_meters(fence_anchor, fix) >
			   fence_radius && armed) {
			/* A valid new position: report it and let the
			 * fence follow the tracker. */
			*fence_anchor = *fix;
			*reason = "location out of fence";
			return true;
		}
	}
	if (now - last_location_sent_ms >= LOCATION_HEARTBEAT_INTERVAL_MS) {
		*reason = last_location_sent_ms ?
			  "daily heartbeat" : "first location";
		return true;
	}
	return false;
}

static bool simulated_location_get(struct gnss_location *out)
{
	if (!atomic_get(&sim_active)) return false;
	out->latitude_e6 = (int32_t)atomic_get(&sim_latitude_e6);
	out->longitude_e6 = (int32_t)atomic_get(&sim_longitude_e6);
	return true;
}

void webhook_handle_gps_frame(const char *payload)
{
	char *end;
	const char *longitude_text;
	long latitude = strtol(payload, &end, 10);

	if (!payload[0]) {
		atomic_clear(&sim_active);
		LOG_INF("GPS simulation off; using GNSS");
		return;
	}
	if (end == payload || *end != '|') {
		LOG_WRN("Ignoring invalid GPS frame");
		return;
	}
	longitude_text = end + 1;
	long longitude = strtol(longitude_text, &end, 10);
	if (end == longitude_text || *end ||
	    latitude < -90000000 || latitude > 90000000 ||
	    longitude < -180000000 || longitude > 180000000) {
		LOG_WRN("Ignoring invalid GPS frame");
		return;
	}
	atomic_set(&sim_active, 1);
	atomic_set(&sim_latitude_e6, (atomic_val_t)latitude);
	atomic_set(&sim_longitude_e6, (atomic_val_t)longitude);
	atomic_set(&location_requested, 1);
	LOG_INF("GPS simulation set: latitude_e6 %ld, longitude_e6 %ld",
		latitude, longitude);
}

/* SENSITIVITY 1 (large movements and shocks) to 10 (little movements)
 * maps to a delta threshold of 3000 down to 200 milli-ms2 between
 * consecutive acceleration samples. */
static int64_t movement_threshold_milli_ms2(unsigned int sensitivity)
{
	if (sensitivity < 1U) sensitivity = 1U;
	if (sensitivity > 10U) sensitivity = 10U;
	return 3000 - (int64_t)(sensitivity - 1U) * 2800 / 9;
}

void webhook_handle_sensitivity_frame(const char *payload)
{
	char *end;
	long value = strtol(payload, &end, 10);

	if (end == payload || *end || value < 1 || value > 10) {
		LOG_WRN("Ignoring invalid sensitivity frame");
		return;
	}
	if (atomic_set(&movement_sensitivity, (atomic_val_t)value) == (atomic_val_t)value) return;
	LOG_INF("Movement sensitivity: %d (1 large shocks, 10 little movements)", (int)value);
}

static void webhook_thread(void)
{
	enum { MODEM_INIT, MODEM_SETUP, GNSS_START, GNSS_SEARCH, GNSS_END,
	       LTE_START, LTE_WAIT, LTE_END } phase = MODEM_INIT;
	struct device_config config;
	struct gnss_location latest = {0}, fix, fence_anchor = {0};
	struct environmental_sample environment = {0}, environment_sent = {0};
	struct sensor_vector_milli acceleration = {0}, acceleration_prev = {0};
	bool have_fix = false, environment_delivered = false, environment_valid = false;
	bool sample_pending = false, location_pending = false, location_forced = false;
	bool aborted = false;
	bool fence_have_anchor = false;
	bool session_environment = true, gnss_started = false, fix_this_cycle = false;
	bool environment_skip_warned = false, location_skip_warned = false;
	bool button_send_active = false;
	bool have_acceleration = false, movement_active = false, moved_latched = false;
	bool moved_pending = false, acceleration_warned = false, moved_skip_warned = false;
	const char *location_forced_reason = NULL;
	bool last_armed = true;
	int64_t deadline = 0, next_action = 0, next_cycle = 0, next_sample = 0;
	int64_t next_location_force = 0, last_environment_sent = 0, next_armed_retry = 0;
	int64_t next_lte_retry = 0, moved_cooldown_until = 0, last_movement_ms = 0;
	int64_t movement_fix_cooldown_until = 0, last_location_sent_ms = 0;
	int err;
	lte_lc_register_handler(lte_handler);
	while (true) {
		int64_t now = k_uptime_get();
		char pending_armed_state;
		bool armed_update_pending = now >= next_armed_retry &&
			armed_state_pending(&pending_armed_state);
		if (config_store_get(&config) != 0) { k_sleep(K_SECONDS(5)); continue; }
		bool armed = armed_state_is_armed();
		if (armed != last_armed) {
			last_armed = armed;
			/* An armed-state change re-checks the fence and takes
			 * a fresh sensor reading right away instead of
			 * waiting out the fifteen-minute sample interval. */
			next_cycle = 0;
			next_sample = 0;
		}
		/* The date is announced when the clock first syncs and when
		 * the day rolls over; every other entry shows the time only. */
		struct wall_clock_time clock_now;

		if (wall_clock_local(&clock_now) &&
		    clock_now.day_index != clock_announced_day) {
			clock_announced_day = clock_now.day_index;
			LOG_INF("LTE date/time: %04d-%02d-%02d %02d:%02d:%02d",
				clock_now.year, clock_now.month, clock_now.day,
				clock_now.hour, clock_now.minute, clock_now.second);
		}
		bool requested = atomic_set(&sample_requested, 0);
		if (requested) {
			button_send_active = true;
			status_light_visible(true);
			if (moved_latched && !moved_pending) {
				LOG_INF("LTE moved send: button press");
				moved_pending = true;
			}
		}
		if (atomic_set(&location_requested, 0)) {
			location_forced = true;
			location_forced_reason = atomic_get(&sim_active) ?
						 "GPS simulation" : "button press";
		}
		if (now >= next_location_force) {
			bool heartbeat_due =
				now - last_location_sent_ms >=
				LOCATION_HEARTBEAT_INTERVAL_MS;

			/* While armed the hourly refresh takes a fix so
			 * the fence check runs; while disarmed only the
			 * daily heartbeat still wakes the GNSS up. */
			if (armed || heartbeat_due) {
				if (!location_forced) {
					location_forced_reason =
						armed ? "hourly refresh"
						      : "daily heartbeat";
				}
				location_forced = true;
			} else if (!location_skip_warned) {
				LOG_WRN("Disarmed: LTE location transmission skipped");
				location_skip_warned = true;
			}
		} else {
			location_skip_warned = false;
		}
		if (requested || now >= next_sample) {
			struct environmental_sample reading = {0};
			err = environmental_read(&reading);
			next_sample = k_uptime_get() + ENVIRONMENT_SAMPLE_INTERVAL_MS;
			if (err) {
				LOG_WRN("BME680 read failed: %d", err);
			} else {
				environment = reading;
				environment_valid = true;
				const char *reason = NULL;
				if (requested) reason = "button press";
				else if (!environment_delivered) reason = "first reading";
				else if (environmental_changed(&reading, &environment_sent))
					reason = "environment out of bounds";
				else if (now - last_environment_sent >= ENVIRONMENT_FORCE_INTERVAL_MS)
					reason = "hourly refresh";
				else
					LOG_INF("Environment within limits");
				/* Disarmed sends only on a button press;
				 * timed triggers run while armed. */
				if (reason && !requested && !armed) {
					reason = NULL;
					if (!sample_pending && !environment_skip_warned) {
						LOG_WRN("Disarmed: LTE environment transmission skipped");
						environment_skip_warned = true;
					}
				}
				if (reason && !sample_pending) {
					LOG_INF("LTE environment send: %s", reason);
					sample_pending = true;
					environment_skip_warned = false;
				}
			}
		}
		/* Movement detection compares consecutive acceleration
		 * samples; a delta over the sensitivity threshold latches
		 * the moved flag until the acceleration goes quiet again. */
		err = accelerometer_read_milli_ms2(&acceleration);
		if (err) {
			if (!acceleration_warned) {
				LOG_WRN("Accelerometer read failed: %d", err);
				acceleration_warned = true;
			}
		} else if (have_acceleration) {
			int32_t delta_x = acceleration.x - acceleration_prev.x;
			int32_t delta_y = acceleration.y - acceleration_prev.y;
			int32_t delta_z = acceleration.z - acceleration_prev.z;
			int64_t threshold = movement_threshold_milli_ms2(
				(unsigned int)atomic_get(&movement_sensitivity));
			int64_t delta_squared = (int64_t)delta_x * delta_x +
						(int64_t)delta_y * delta_y +
						(int64_t)delta_z * delta_z;
			if (delta_squared > threshold * threshold && !movement_active) {
				movement_active = true;
				moved_latched = true;
				LOG_INF("Movement detected: %d milli-ms2 delta (threshold %d)",
					(int)sqrt((double)delta_squared), (int)threshold);
				if (armed || button_send_active) {
					/* Movement makes the position due right
					 * away: a fresh GNSS fix starts on the
					 * next pass instead of waiting out the
					 * five-minute cycle; the fence rules
					 * still decide whether the location is
					 * sent. Bursts within five minutes of
					 * the previous movement-triggered fix
					 * wait out the spacing instead of
					 * starting yet another attempt. */
					if (now >= movement_fix_cooldown_until) {
						movement_fix_cooldown_until =
							now + MOVEMENT_FIX_COOLDOWN_MS;
						if (!location_forced) {
							location_forced_reason = "movement";
							location_forced = true;
						}
						next_cycle = 0;
						next_action = 0;
					}
					/* Movements keep logging; the uplink
					 * waits out the cooldown since the
					 * previous moved send. */
					if (!moved_pending &&
					    now >= moved_cooldown_until) {
						LOG_INF("LTE moved send: movement detected");
						moved_pending = true;
					}
				} else if (!moved_skip_warned) {
					LOG_WRN("Disarmed: LTE moved transmission skipped");
					moved_skip_warned = true;
				}
			} else if (movement_active &&
				   delta_squared < (threshold / 2) * (threshold / 2)) {
				movement_active = false;
				moved_skip_warned = false;
			}
		}
		if (!err) {
			acceleration_prev = acceleration;
			have_acceleration = true;
		}
		/* Ongoing movement keeps the motion window open; the
		 * periodic GNSS check waits again once the movement has
		 * been quiet for the window. */
		if (!err && movement_active) last_movement_ms = now;
		/* The button press keeps the LED bright until both the
		 * environment and the location have been delivered. */
		if (button_send_active && !sample_pending && !location_pending &&
		    !location_forced) {
			button_send_active = false;
			status_light_visible(false);
		}
		if (now < next_action) goto sleep;
		switch (phase) {
		case MODEM_INIT:
			err = nrf_modem_lib_init();
			if (err) { LOG_ERR("Modem initialization failed: %d", err); next_action = now + 30000; break; }
			if (webhook_telemetry_prepare()) {
				LOG_ERR("Webhook certificate setup failed; HTTPS uplink will not work");
			}
			phase = MODEM_SETUP;
			break;
		case MODEM_SETUP:
			err = lte_lc_func_mode_set(LTE_LC_FUNC_MODE_OFFLINE);
			if (!err) err = lte_lc_system_mode_set(LTE_LC_SYSTEM_MODE_LTEM_NBIOT_GPS,
							      LTE_LC_SYSTEM_MODE_PREFER_AUTO);
			if (err) { LOG_ERR("Modem mode setup failed: %d", err); next_action = now + 30000; break; }
			phase = GNSS_START;
			break;
		case GNSS_START:
			fix_this_cycle = false;
			/* The environment upload goes first; the GNSS fix is
			 * attempted afterwards in its own session. Armed-state
			 * changes and movement alerts ride along with the
			 * environment session. */
			if ((sample_pending || armed_update_pending || moved_pending) &&
			    now >= next_lte_retry) {
				phase = LTE_START;
				break;
			}
			/* The GNSS fix is re-checked every cycle in both
			 * states while the movement detector has been active
			 * within the motion window, so the log stays
			 * independent of the armed state; while armed the fix
			 * also drives the fence check. */
			if (!location_forced && now < next_cycle) {
				next_action = next_cycle;
				if ((sample_pending || armed_update_pending ||
				     moved_pending) && next_lte_retry < next_action)
					next_action = next_lte_retry;
				if (next_action <= now) next_action = now + LOCATION_CHECK_INTERVAL_MS;
				break;
			}
			/* A simulated position replaces the search entirely
			 * but keeps the same cycle cadence and send rules. */
			if (simulated_location_get(&fix)) {
				latest = fix;
				have_fix = true;
				fix_this_cycle = true;
				const char *reason;
				if (!location_pending &&
				    location_due(location_forced_reason, armed, now,
						 &config, &fence_anchor,
						 &fence_have_anchor,
						 last_location_sent_ms,
						 &latest, &reason)) {
					LOG_INF("LTE location send: %s", reason);
					location_pending = true;
				}
				next_cycle = now + LOCATION_CHECK_INTERVAL_MS;
				phase = GNSS_END;
				break;
			}
			/* A parked tracker cannot change position without the
			 * accelerometer noticing, so with the movement detector
			 * quiet for the whole motion window the periodic search
			 * is skipped and re-armed for the next interval;
			 * movement, the button, the simulation, and the hourly
			 * refresh force a fix regardless. */
			if (!location_forced &&
			    now - last_movement_ms >= GNSS_MOTION_WINDOW_MS) {
				next_cycle = now + LOCATION_CHECK_INTERVAL_MS;
				next_action = next_cycle;
				if ((sample_pending || armed_update_pending ||
				     moved_pending) && next_lte_retry < next_action)
					next_action = next_lte_retry;
				break;
			}
			err = lte_lc_func_mode_set(LTE_LC_FUNC_MODE_ACTIVATE_GNSS);
			if (err) { LOG_WRN("GNSS activation failed: %d", err); next_action = now + 30000; break; }
			gnss_clear_fix();
			err = gnss_init();
			if (err) {
				LOG_WRN("GNSS initialization failed: %d", err);
				next_cycle = now + LOCATION_CHECK_INTERVAL_MS;
				gnss_started = false;
				phase = GNSS_END;
				break;
			}
			gnss_started = true;
			aborted = false;
			next_cycle = now + LOCATION_CHECK_INTERVAL_MS;
			deadline = now + 1000LL * (have_fix ? CONFIG_APP_GNSS_FIX_TIMEOUT : CONFIG_APP_GNSS_FIRST_FIX_TIMEOUT);
			phase = GNSS_SEARCH;
			break;
		case GNSS_SEARCH:
			/* A GPS frame during a real search abandons the
			 * search for the simulated position right away. */
			if (simulated_location_get(&fix)) {
				latest = fix;
				have_fix = true;
				fix_this_cycle = true;
				const char *reason;
				if (!location_pending &&
				    location_due(location_forced_reason, armed, now,
						 &config, &fence_anchor,
						 &fence_have_anchor,
						 last_location_sent_ms,
						 &latest, &reason)) {
					LOG_INF("LTE location send: %s", reason);
					location_pending = true;
				}
				phase = GNSS_END;
				break;
			}
			if (gnss_location_get(&fix)) {
				latest = fix;
				have_fix = true;
				fix_this_cycle = true;
				const char *reason;
				if (!location_pending &&
				    location_due(location_forced_reason, armed, now,
						 &config, &fence_anchor,
						 &fence_have_anchor,
						 last_location_sent_ms,
						 &latest, &reason)) {
					LOG_INF("LTE location send: %s", reason);
					location_pending = true;
				}
				phase = GNSS_END;
			} else if ((sample_pending || armed_update_pending || moved_pending) &&
				   now >= next_lte_retry) {
				/* A button press while searching must deliver
				 * the measurements right away; abort this
				 * attempt and search again after the uplink.
				 * The forced location request stays owed. */
				aborted = true;
				phase = GNSS_END;
			} else if (now >= deadline) {
				LOG_WRN("GNSS acquisition timed out");
				phase = GNSS_END;
			}
			break;
		case GNSS_END:
			if (gnss_started && (err = gnss_stop()) != 0) {
				LOG_WRN("GNSS stop failed: %d", err); next_action = now + 5000; break;
			}
			gnss_started = false;
			err = lte_lc_func_mode_set(LTE_LC_FUNC_MODE_DEACTIVATE_GNSS);
			if (err) { LOG_WRN("GNSS deactivation failed: %d", err); next_action = now + 5000; break; }
			if (location_forced && !aborted) {
				/* Without a fix this cycle, retry soon
				 * instead of waiting out the hour; a fix
				 * with nothing to send still completed the
				 * check and waits out the hour like a
				 * delivered one; an aborted search keeps
				 * the request owed for the restart
				 * afterwards. */
				next_location_force = now +
					(location_pending || fix_this_cycle ?
					LOCATION_FORCE_INTERVAL_MS :
					LOCATION_FORCE_RETRY_INTERVAL_MS);
				location_forced = false;
				location_forced_reason = NULL;
			}
			status_light_set(STATUS_IDLE);
			/* The LTE session runs only when something is due;
			 * sends backing off wait for their retry and a
			 * cycle with nothing to send stays off the network. */
			if (!location_pending && !armed_update_pending &&
			    !(sample_pending && now >= next_lte_retry) &&
			    !(moved_pending && now >= next_lte_retry)) {
				phase = GNSS_START;
				break;
			}
			phase = LTE_START;
			break;
		case LTE_START:
			/* Environment updates go first; the location follows in
			 * the same session when a fix is already in hand, or
			 * after its own GNSS attempt otherwise. When the
			 * environment upload is backing off, the session still
			 * carries the location. GNSS_END skips the session
			 * entirely when nothing is due. */
			session_environment = (sample_pending || armed_update_pending) &&
					      now >= next_lte_retry;
			clock_session_synced = false;
			/* CGDCONT changes require offline mode; GNSS is already stopped. */
			err = lte_lc_offline();
			if (!err) err = lte_activate(config.apn);
			if (err) {
				LOG_WRN("LTE activation failed: %d", err);
				next_lte_retry = now + LTE_RETRY_INTERVAL_MS;
				phase = LTE_END;
				break;
			}
			deadline = now + 120000;
			phase = LTE_WAIT;
			break;
		case LTE_WAIT:
			/* Network time arrives with registration; refresh
			 * the clock once per LTE session. */
			if (!clock_session_synced && atomic_get(&registered)) {
				clock_session_synced = true;
				lte_clock_sync();
			}
			if (active_apn[0] && strcmp(active_apn, config.apn)) { phase = LTE_END; break; }
			if (webhook_ready(&config)) {
				while (k_uptime_get() >= next_armed_retry &&
				       armed_state_pending(&pending_armed_state)) {
					LOG_INF("LTE armed state send: %s",
						pending_armed_state == 'F' ? "force armed" :
						pending_armed_state == 'A' ? "armed" :
									    "disarmed");
					err = webhook_telemetry_send_armed(&config,
						pending_armed_state);
					if (err) {
						LOG_WRN("Webhook armed state uplink failed: %d", err);
						next_armed_retry = k_uptime_get() + 30000;
						break;
					}
					armed_state_acknowledge();
				}
				if (moved_pending && k_uptime_get() >= next_lte_retry) {
					err = webhook_telemetry_send_moved(&config);
					if (err) {
						LOG_WRN("Webhook moved uplink failed: %d", err);
						next_lte_retry = k_uptime_get() + LTE_RETRY_INTERVAL_MS;
					} else {
						moved_pending = false;
						moved_latched = false;
						moved_cooldown_until = k_uptime_get() +
							MOVEMENT_SEND_COOLDOWN_MS;
					}
				}
				if (session_environment) {
					if (sample_pending && environment_valid &&
					    sample_and_send(&config, &environment)) {
						environment_sent = environment;
						environment_delivered = true;
						last_environment_sent = k_uptime_get();
						sample_pending = false;
					} else if (sample_pending && environment_valid) {
						next_lte_retry = k_uptime_get() + LTE_RETRY_INTERVAL_MS;
					}
				}
				/* The location rides in the same session when
				 * a fix is already in hand; otherwise it goes
				 * after the environment in its own session. */
				if (location_pending) {
					err = webhook_telemetry_send_location(&config,
							latest.latitude_e6, latest.longitude_e6);
					if (!err) {
						last_location_sent_ms = k_uptime_get();
						location_pending = false;
					} else {
						LOG_WRN("Webhook GNSS uplink failed: %d", err);
						next_lte_retry = k_uptime_get() + LTE_RETRY_INTERVAL_MS;
					}
				}
				phase = LTE_END;
			} else if (now >= deadline) {
				LOG_WRN("LTE registration or webhook URL unavailable; retrying later");
				next_lte_retry = now + LTE_RETRY_INTERVAL_MS;
				phase = LTE_END;
			}
			break;
		case LTE_END:
			atomic_clear(&lte_active);
			err = lte_lc_func_mode_set(LTE_LC_FUNC_MODE_DEACTIVATE_LTE);
			if (err) { LOG_WRN("LTE deactivation failed: %d", err); next_action = now + 5000; break; }
			atomic_set(&registered, 0);
			status_light_set(STATUS_IDLE);
			phase = GNSS_START;
			break;
		}
	 sleep:
		memset(&config, 0, sizeof(config));
		k_sleep(K_SECONDS(1));
	}
}
K_THREAD_DEFINE(webhook_thread_id, 6144, webhook_thread, NULL, NULL, NULL, K_PRIO_PREEMPT(8), 0, -1);
void webhook_start(void) { k_thread_start(webhook_thread_id); }
void webhook_request_update(void)
{
	atomic_set(&sample_requested, 1);
	atomic_set(&location_requested, 1);
}
