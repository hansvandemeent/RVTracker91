#include "sensors/environmental.h"

static int64_t absolute_difference(int32_t a, int32_t b)
{
	int64_t difference = (int64_t)a - b;
	return difference < 0 ? -difference : difference;
}

bool environmental_changed(const struct environmental_sample *current,
			   const struct environmental_sample *previous)
{
	if (absolute_difference(current->temperature_centi_c, previous->temperature_centi_c) >= 50)
		return true;
#if CONFIG_APP_SENSOR_HUMIDITY
	if (absolute_difference(current->humidity_milli_percent, previous->humidity_milli_percent) >= 5000)
		return true;
#endif
#if CONFIG_APP_SENSOR_AIR_PRESSURE
	if (previous->pressure_milli_pa > 0 &&
	    absolute_difference(current->pressure_milli_pa, previous->pressure_milli_pa) * 50 >=
		previous->pressure_milli_pa) return true;
#endif
	return false;
}
