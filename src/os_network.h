#pragma once
#include <stdbool.h>
#include "esp_err.h"
#include "os_config.h"

typedef enum {
    OS_NETWORK_UNCONFIGURED = 0,
    OS_NETWORK_CONNECTING,
    OS_NETWORK_CONNECTED,
    OS_NETWORK_DISCONNECTED,
} os_network_status_t;

typedef enum {
    OS_NETWORK_SECURITY_UNKNOWN = 0,
    OS_NETWORK_SECURITY_OPEN,
    OS_NETWORK_SECURITY_SECURED,
} os_network_security_t;

esp_err_t os_network_start(os_config_t *config);
bool os_network_connected(void);
os_network_status_t os_network_status(void);
os_network_security_t os_network_security(void);
#ifdef ESSOS_DEV_DIAGNOSTICS
bool os_network_test_disconnect(void);
#endif
esp_err_t os_network_apply(const os_config_t *cfg);
esp_err_t os_network_update(os_config_t *current, const os_config_t *candidate,
                            const char *edit_password);
