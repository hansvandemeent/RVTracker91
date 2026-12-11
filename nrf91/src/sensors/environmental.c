#include <errno.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/logging/log.h>
#include <nrf_modem_at.h>
#include <nrf_modem.h>

#include "sensors/environmental.h"

LOG_MODULE_REGISTER(environmental, LOG_LEVEL_INF);

/* Battery voltage comes from the modem; 0 marks an unknown reading. */
static void read_battery(struct environmental_sample *sample)
{
	int32_t milli_v = 0;
	int err;

	if (!nrf_modem_is_initialized()) {
		sample->battery_milli_v = 0;
		return;
	}
	err = nrf_modem_at_scanf("AT%XVBAT", "%%XVBAT: %d", &milli_v);
	if (err != 1 || milli_v <= 0) {
		LOG_WRN("Battery voltage read failed: %d", err);
		sample->battery_milli_v = 0;
		return;
	}
	sample->battery_milli_v = milli_v;
	LOG_INF("Battery voltage: %d mV", sample->battery_milli_v);
}

#if IS_ENABLED(CONFIG_BME680)
#define BME680_NODE DT_NODELABEL(bme680)

static const struct device *const environmental_sensor = DEVICE_DT_GET(BME680_NODE);

static int value_to_milli(const struct sensor_value *value, int32_t *result)
{
	int64_t converted = (int64_t)value->val1 * 1000 + value->val2 / 1000;
	if (converted < INT32_MIN || converted > INT32_MAX) return -ERANGE;
	*result = (int32_t)converted;
	return 0;
}
int environmental_read(struct environmental_sample *sample)
{
	struct sensor_value value;
	int err;

	if (sample == NULL) return -ENODEV;
	read_battery(sample);
	if (!device_is_ready(environmental_sensor)) {
		return -ENODEV;
	}

	err = sensor_sample_fetch(environmental_sensor);
	if (err) return err;
	err = sensor_channel_get(environmental_sensor, SENSOR_CHAN_AMBIENT_TEMP, &value);
	if (err) return err;
	sample->temperature_centi_c = value.val1 * 100 + value.val2 / 10000;
	LOG_INF("BME680 temperature: %d centi-degrees C", sample->temperature_centi_c);

#if CONFIG_APP_SENSOR_HUMIDITY
	err = sensor_channel_get(environmental_sensor, SENSOR_CHAN_HUMIDITY, &value);
	if (err) return err;
	err = value_to_milli(&value, &sample->humidity_milli_percent);
	if (err) return err;
	LOG_INF("BME680 humidity: %d milli-percent RH", sample->humidity_milli_percent);
#endif
#if CONFIG_APP_SENSOR_AIR_PRESSURE
	err = sensor_channel_get(environmental_sensor, SENSOR_CHAN_PRESS, &value);
	if (err) return err;
	int64_t pressure = (int64_t)value.val1 * 1000000 + value.val2;
	if (pressure < INT32_MIN || pressure > INT32_MAX) return -ERANGE;
	sample->pressure_milli_pa = (int32_t)pressure;
	LOG_INF("BME680 pressure: %d milli-Pa", sample->pressure_milli_pa);
#endif
	return 0;
}

static int append_measurement(struct sensor_measurement *measurements, size_t capacity,
			      size_t *count, const char *name, const char *unit,
			      int32_t value, uint8_t decimals)
{
	if (*count >= capacity) return -ENOSPC;
	measurements[(*count)++] = (struct sensor_measurement){name, unit, value, decimals};
	return 0;
}

int environmental_measurements(const struct environmental_sample *sample,
			       struct sensor_measurement *measurements,
			       size_t capacity, size_t *count)
{
	size_t produced = 0;
	int err;

	if (sample == NULL || measurements == NULL || count == NULL) return -EINVAL;
	*count = 0;

	/* Short JSON keys: {"t":..,"h":..,"p":..,"b":..}.
	 * t carries tenths of a degree, h whole percent, p whole pascals. */
	err = append_measurement(measurements, capacity, &produced, "t", "Cel",
				 (sample->temperature_centi_c + (sample->temperature_centi_c < 0 ? -5 : 5)) / 10, 1);
	if (err) return err;

#if CONFIG_APP_SENSOR_HUMIDITY
	err = append_measurement(measurements, capacity, &produced, "h", "%RH",
				 (sample->humidity_milli_percent + 500) / 1000, 0);
	if (err) return err;
#endif
#if CONFIG_APP_SENSOR_AIR_PRESSURE
	err = append_measurement(measurements, capacity, &produced, "p", "Pa",
				 (sample->pressure_milli_pa + 500) / 1000, 0);
	if (err) return err;
#endif
	if (sample->battery_milli_v > 0) {
		err = append_measurement(measurements, capacity, &produced, "b", "V",
					 sample->battery_milli_v, 3);
		if (err) return err;
	}
	*count = produced;
	return 0;
}
#else
int environmental_read(struct environmental_sample *sample)
{
	ARG_UNUSED(sample);
	return -ENOTSUP;
}

int environmental_measurements(const struct environmental_sample *sample,
			       struct sensor_measurement *measurements,
			       size_t capacity, size_t *count)
{
	ARG_UNUSED(sample);
	ARG_UNUSED(measurements);
	ARG_UNUSED(capacity);
	if (count == NULL) return -EINVAL;
	*count = 0;
	return 0;
}
#endif
