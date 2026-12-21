#pragma once

#include <stdbool.h>
#include "esp_err.h"

#define OS_WIFI_SSID_MAX 33
#define OS_WIFI_PASS_MAX 65
#define OS_URL_MAX 256
#define OS_MANIFEST_URL_MAX 256
#define OS_ASSETS_REPO_MAX 96
#define OS_ASSETS_BRANCH_MAX 64
#define OS_TIMEZONE_MAX 64
#define OS_DATE_FORMAT_MAX 24
#define OS_EDIT_PASSWORD_MAX 128
#define OS_DEFAULT_WALLPAPER_URL "https://raw.githubusercontent.com/ramithu2024-blip/EsspressiveOS-assets/main/storm-240x240-rgb565be.bin"
#define OS_DEFAULT_MANIFEST_URL "https://raw.githubusercontent.com/ramithu2024-blip/EsspressiveOS-assets/main/appearance.json"
#define OS_LEGACY_WALLPAPER_URL "https://raw.githubusercontent.com/orangci/walls-catppuccin-mocha/master/storm.jpg"

typedef enum {
    OS_INSTALL_PRECONFIGURED = 0,
    OS_INSTALL_WEBUI = 1,
    OS_INSTALL_SERIAL = 2,
} os_install_method_t;

typedef struct {
    char ssid[OS_WIFI_SSID_MAX];
    char password[OS_WIFI_PASS_MAX];
    char wallpaper_url[OS_URL_MAX];
    char appearance_manifest_url[OS_MANIFEST_URL_MAX];
    char assets_repository[OS_ASSETS_REPO_MAX];
    char assets_branch[OS_ASSETS_BRANCH_MAX];
    char timezone[OS_TIMEZONE_MAX];
    char date_format[OS_DATE_FORMAT_MAX];
    bool clock_24_hour;
    char edit_password[OS_EDIT_PASSWORD_MAX]; /* transient; never persisted */
    os_install_method_t install_method;
} os_config_t;

esp_err_t os_config_load(os_config_t *cfg);
esp_err_t os_config_save(const os_config_t *cfg);
esp_err_t os_config_import_file(os_config_t *cfg);
esp_err_t os_config_set_install_method(os_config_t *cfg, os_install_method_t method);
bool os_config_resolve_assets(os_config_t *cfg);
bool os_config_valid(const os_config_t *cfg);
bool os_config_edit_password_required(void);
bool os_config_edit_password_matches(const char *password);
esp_err_t os_config_set_edit_password(const char *password);
esp_err_t os_config_clear_edit_password(void);
