#ifndef ARMED_STATE_H_
#define ARMED_STATE_H_

#include <stdbool.h>

/* The device starts armed until an authenticated presence source says otherwise. */
void armed_state_init(void);
void armed_state_set(bool armed);
/* The force override keeps the tracker armed and the companion's Bluetooth
 * off until it clears, ignoring the presence reports. */
void armed_state_force(bool on);
bool armed_state_is_armed(void);
bool armed_state_is_forced(void);
/* "[A]" while armed, "[D]" when disarmed, "[F]" while force arm is on;
 * tags each log line after the timestamp via the shared log formatter. */
const char *log_armed_marker(void);
/* Peek and acknowledge state changes in order after a successful upload.
 * The queued state is 'A' armed, 'D' disarmed or 'F' force armed. */
bool armed_state_pending(char *state);
void armed_state_acknowledge(void);

#endif
