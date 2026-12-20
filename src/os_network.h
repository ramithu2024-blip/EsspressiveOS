#pragma once
#include <stdbool.h>
#include "esp_err.h"
#include "os_config.h"

esp_err_t os_network_start(os_config_t *config);
bool os_network_connected(void);
esp_err_t os_network_apply(const os_config_t *cfg);
esp_err_t os_network_update(os_config_t *current, const os_config_t *candidate,
                            const char *edit_password);
