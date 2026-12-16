#ifndef RVTRACER_FORCE_ARM_H_
#define RVTRACER_FORCE_ARM_H_

#include <stdbool.h>

/* Force-arm override: the tracker stays armed no matter what the presence
 * sources see, and the nRF52840 keeps its Bluetooth radio off while the
 * override is on. The choice is stored with the settings backend and
 * survives resets. */
bool force_arm_get(void);
/* Applies the override immediately: the nRF91 is told over the data UART
 * and Bluetooth switches off or comes back on. */
int force_arm_set(bool on);

#endif
