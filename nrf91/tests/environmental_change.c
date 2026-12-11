#include <assert.h>
#include "sensors/environmental.h"

int main(void)
{
	const struct environmental_sample baseline = { 2000, 50000, 100000000 };
	struct environmental_sample sample = baseline;

	assert(!environmental_changed(&sample, &baseline));
	sample.temperature_centi_c += 49;
	assert(!environmental_changed(&sample, &baseline));
	sample.temperature_centi_c++;
	assert(environmental_changed(&sample, &baseline));
	sample = baseline;
	sample.temperature_centi_c -= 50;
	assert(environmental_changed(&sample, &baseline));
	sample = baseline;
	sample.humidity_milli_percent += 4999;
	assert(!environmental_changed(&sample, &baseline));
	sample.humidity_milli_percent++;
	assert(environmental_changed(&sample, &baseline));
	sample = baseline;
	sample.humidity_milli_percent -= 5000;
	assert(environmental_changed(&sample, &baseline));
	sample = baseline;
	sample.pressure_milli_pa += 1999999;
	assert(!environmental_changed(&sample, &baseline));
	sample.pressure_milli_pa++;
	assert(environmental_changed(&sample, &baseline));
	sample = baseline;
	sample.pressure_milli_pa -= 2000000;
	assert(environmental_changed(&sample, &baseline));
	return 0;
}
