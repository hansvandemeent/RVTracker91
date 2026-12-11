#ifndef SENSITIVITY_H_
#define SENSITIVITY_H_

#include <stddef.h>

/* Terminal setting for the movement threshold: 1 large movements and
 * shocks, 10 little movements. The choice survives resets and is
 * forwarded to the nRF91, which detects the movement. */
int sensitivity_set(unsigned int value);
unsigned int sensitivity_get(void);

#endif
