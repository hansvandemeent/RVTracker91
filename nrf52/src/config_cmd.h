#ifndef CONFIG_CMD_H_
#define CONFIG_CMD_H_

#include <stdbool.h>

/* Executes one terminal command line; replies over the USB console and are
 * mirrored to the BLE terminal. Serialized: one command at a time. */
void config_cmd_execute(char *line);
/* Returns true when the nRF91 line is a configuration reply (CFGA/CFGM/CFGERR). */
bool config_cmd_handle_nrf91_line(char *line);

#endif /* CONFIG_CMD_H_ */
