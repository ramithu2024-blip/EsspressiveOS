#pragma once

#include <stddef.h>
#include "esp_err.h"

typedef void (*os_ota_progress_fn)(size_t received, size_t total, void *context);

esp_err_t os_ota_install(const char *manifest_url, os_ota_progress_fn progress,
                         void *context);
