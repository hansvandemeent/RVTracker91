#ifndef ARMED_STATE_H_
#define ARMED_STATE_H_

#include <stdbool.h>

/* The device starts armed until an authenticated presence source says otherwise. */
void armed_state_init(void);
void armed_state_set(bool armed);
bool armed_state_is_armed(void);
/* "[A]" while armed, "[D]" when disarmed; tags each log line after the
 * timestamp via the shared log formatter. */
const char *log_armed_marker(void);
/* Peek and acknowledge state changes in order after a successful upload. */
bool armed_state_pending(bool *value);
void armed_state_acknowledge(void);

#endif
