#ifndef SENSOR_MEASUREMENT_H_
#define SENSOR_MEASUREMENT_H_

#include <stdint.h>

struct sensor_measurement {
	const char *name;
	const char *unit;
	int32_t value_milli;
	uint8_t decimals;
};

#endif /* SENSOR_MEASUREMENT_H_ */
