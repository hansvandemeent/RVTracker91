#ifndef WEBHOOK_CONNECTION_H_
#define WEBHOOK_CONNECTION_H_

/* Requests an immediate environment and location update. */
void webhook_request_update(void);

/* Handles a "GPS|" frame payload from the nRF52 terminal: an empty payload
 * returns to real GNSS search, "<lat_e6>|<lon_e6>" simulates the position. */
void webhook_handle_gps_frame(const char *payload);

/* Handles a "SENS|" frame payload from the nRF52 terminal: the movement
 * sensitivity 1 (large movements and shocks) to 10 (little movements). */
void webhook_handle_sensitivity_frame(const char *payload);

#endif
