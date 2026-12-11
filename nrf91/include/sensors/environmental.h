#ifndef ENVIRONMENTAL_H_
#define ENVIRONMENTAL_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include "sensors/measurement.h"

struct environmental_sample {
	int32_t temperature_centi_c;
#if CONFIG_APP_SENSOR_HUMIDITY
	int32_t humidity_milli_percent;
#endif
#if CONFIG_APP_SENSOR_AIR_PRESSURE
	int32_t pressure_milli_pa;
#endif
	int32_t battery_milli_v;
};

/** Read all enabled BME680 environmental channels from one sample. */
int environmental_read(struct environmental_sample *sample);

/** Collect enabled environmental readings for telemetry. */
int environmental_measurements(const struct environmental_sample *sample,
			       struct sensor_measurement *measurements,
			       size_t capacity, size_t *count);

bool environmental_changed(const struct environmental_sample *current,
			   const struct environmental_sample *previous);

#endif /* ENVIRONMENTAL_H_ */
