#ifndef ACCELEROMETER_H_
#define ACCELEROMETER_H_

#include <stdint.h>
struct sensor_vector_milli { int32_t x; int32_t y; int32_t z; };
int accelerometer_read_milli_ms2(struct sensor_vector_milli *acceleration);
#endif
