#ifndef DEBUG_LOG_H_
#define DEBUG_LOG_H_

#include <stdbool.h>

/* Terminal gate for delivered log lines: on delivers every line to the
 * USB terminal and the stored log, off only the LTE send reasons and the
 * skipped-send warnings. The choice survives resets. */
void debug_log_set(bool on);
bool debug_log_enabled(void);

#endif
