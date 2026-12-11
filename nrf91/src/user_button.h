#ifndef USER_BUTTON_H_
#define USER_BUTTON_H_

#include <zephyr/device.h>

int user_button_init(void);
void data_uart_send(const struct device *uart, const char *message);

#endif
