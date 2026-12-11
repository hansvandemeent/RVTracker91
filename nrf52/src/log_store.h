#ifndef LOG_STORE_H_
#define LOG_STORE_H_

#include <stddef.h>
#include <stdint.h>

/* Maximum stored line length including the terminating NUL. */
#define LOG_STORE_LINE_MAX 192

/* Persistent ring of log lines in the dedicated log flash partition. */
int log_store_init(void);
/* Assembles raw log stream bytes into lines and appends complete ones. */
void log_store_capture_byte(uint8_t byte);
/* Number of stored lines available for reading. */
size_t log_store_count(void);
/* Reads a stored line; index 0 is the oldest retained entry. */
int log_store_read(size_t index, char *buf, size_t capacity);
/* Erases all stored lines. */
int log_store_clear(void);

#endif
