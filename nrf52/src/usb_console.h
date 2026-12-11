#ifndef USB_CONSOLE_H_
#define USB_CONSOLE_H_

#include <stddef.h>
#include <stdint.h>

/* Initializes the CDC ACM console: enables USB, starts reading command lines,
 * and provides serialized output shared with the log forwarder. */
int usb_console_init(void);
/* Thread-safe single byte output to the USB CDC serial port. */
void usb_console_putc(uint8_t byte);
/* Thread-safe string output to the USB CDC serial port. Command replies and
 * echoes are also mirrored to the BLE terminal. */
void usb_console_write(const char *text);
/* Feeds one input byte from a second terminal transport (BLE); the byte
 * joins the USB input ring and is executed by the same command thread. */
void usb_console_input_byte(uint8_t byte);
/* Best-effort bulk output: never blocks and drops bytes when the host is not
 * draining or a command response is mid-write; used by the log forwarder. */
void usb_console_try_write_bytes(const uint8_t *data, size_t length);

#endif /* USB_CONSOLE_H_ */
