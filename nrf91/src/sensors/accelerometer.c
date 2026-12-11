#include <errno.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/sensor.h>
#include "sensors/accelerometer.h"

#if IS_ENABLED(CONFIG_APP_SENSOR_ACCELEROMETER)
int accelerometer_read_milli_ms2(struct sensor_vector_milli *result)
{
	struct sensor_value value[3];
	const struct device *sensor = DEVICE_DT_GET(DT_NODELABEL(adxl362));
	if (result == NULL || !device_is_ready(sensor)) return -ENODEV;
	/* The ADXL362 driver only fetches all channels at once. */
	int err = sensor_sample_fetch(sensor);
	if (err == 0) err = sensor_channel_get(sensor, SENSOR_CHAN_ACCEL_XYZ, value);
	if (err == 0) { result->x = value[0].val1 * 1000 + value[0].val2 / 1000; result->y = value[1].val1 * 1000 + value[1].val2 / 1000; result->z = value[2].val1 * 1000 + value[2].val2 / 1000; }
	return err;
}
#else
int accelerometer_read_milli_ms2(struct sensor_vector_milli *result)
{
	ARG_UNUSED(result);
	return -ENOTSUP;
}
#endif
