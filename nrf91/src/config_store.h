#ifndef CONFIG_STORE_H_
#define CONFIG_STORE_H_

#include "../../shared/config_wire.h"

int config_store_init(void);
/* Copies the saved settings, including the secret, for nRF91 application use. */
int config_store_get(struct device_config *value);
/* Called from the UART receive worker; the line is modified in place. */
bool config_store_handle_line(char *line);

#endif
