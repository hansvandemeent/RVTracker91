#ifndef GNSS_H_
#define GNSS_H_

#include <stdbool.h>
#include <stdint.h>

struct gnss_location {
	int32_t latitude_e6;
	int32_t longitude_e6;
};

/* Must be called after nrf_modem_lib_init(). */
int gnss_init(void);
int gnss_stop(void);
void gnss_clear_fix(void);
bool gnss_location_get(struct gnss_location *location);

#endif /* GNSS_H_ */
