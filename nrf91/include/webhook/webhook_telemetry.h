#ifndef WEBHOOK_TELEMETRY_H_
#define WEBHOOK_TELEMETRY_H_

#include <stdbool.h>
#include <stddef.h>
#include "../../src/config_store.h"
#include "sensors/measurement.h"

/* Provision the webhook CA certificates into the modem; call once after modem
 * initialization while the LTE link is down. */
int webhook_telemetry_prepare(void);

/** Post measurements as {"type":"environment","<name>":<value>,...}. */
int webhook_telemetry_send_measurements(const struct device_config *config,
					const struct sensor_measurement *measurements,
					size_t count);

/** Post {"a":"A"} armed, {"a":"D"} disarmed, {"a":"F"} force armed. */
int webhook_telemetry_send_armed(const struct device_config *config, char state);

/** Post {"type":"location","lat":<deg>,"lon":<deg>}. */
int webhook_telemetry_send_location(const struct device_config *config,
				    int32_t latitude_e6, int32_t longitude_e6);

/** Post {"type":"moved","m":1}. */
int webhook_telemetry_send_moved(const struct device_config *config);

#endif /* WEBHOOK_TELEMETRY_H_ */
