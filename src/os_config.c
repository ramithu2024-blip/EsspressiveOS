#include "os_config.h"
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include "nvs.h"
#include "nvs_flash.h"

#define CONFIG_NAMESPACE "essos"
#define DEFAULT_ASSETS_REPOSITORY "ramithu2024-blip/EsspressiveOS-assets"
#define DEFAULT_ASSETS_BRANCH "main"
#define DEFAULT_TIMEZONE "UTC0"

static bool valid_repo_ref(const char *text, bool repository)
{
    if (!text || !*text) return false;
    unsigned slashes = 0;
    for (const unsigned char *p = (const unsigned char *)text; *p; ++p) {
        if (*p == '/') { ++slashes; continue; }
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
              (*p >= '0' && *p <= '9') || *p == '-' || *p == '_' || *p == '.'))
            return false;
    }
    return repository ? slashes == 1 : slashes <= 4;
}

bool os_config_resolve_assets(os_config_t *cfg)
{
    if (!cfg || !valid_repo_ref(cfg->assets_repository, true) ||
        !valid_repo_ref(cfg->assets_branch, false)) return false;
    if (cfg->appearance_manifest_url[0] &&
        strcmp(cfg->appearance_manifest_url, OS_DEFAULT_MANIFEST_URL) != 0) return true;
    int n = snprintf(cfg->appearance_manifest_url,
                     sizeof(cfg->appearance_manifest_url),
                     "https://raw.githubusercontent.com/%s/%s/appearance.json",
                     cfg->assets_repository, cfg->assets_branch);
    if (n < 0 || (size_t)n >= sizeof(cfg->appearance_manifest_url))
        cfg->appearance_manifest_url[0] = 0;
    return cfg->appearance_manifest_url[0] != 0;
}

static bool valid_method(os_install_method_t method)
{
    return method == OS_INSTALL_PRECONFIGURED ||
           method == OS_INSTALL_WEBUI || method == OS_INSTALL_SERIAL;
}

esp_err_t os_config_load(os_config_t *cfg)
{
    if (!cfg) return ESP_ERR_INVALID_ARG;
    memset(cfg, 0, sizeof(*cfg));
    strlcpy(cfg->wallpaper_url, OS_DEFAULT_WALLPAPER_URL, sizeof(cfg->wallpaper_url));
    strlcpy(cfg->appearance_manifest_url, OS_DEFAULT_MANIFEST_URL,
            sizeof(cfg->appearance_manifest_url));
    strlcpy(cfg->assets_repository, DEFAULT_ASSETS_REPOSITORY,
            sizeof(cfg->assets_repository));
    strlcpy(cfg->assets_branch, DEFAULT_ASSETS_BRANCH, sizeof(cfg->assets_branch));
    strlcpy(cfg->timezone, DEFAULT_TIMEZONE, sizeof(cfg->timezone));
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(CONFIG_NAMESPACE, NVS_READONLY, &nvs);
    if (err == ESP_ERR_NVS_NOT_FOUND || err == ESP_ERR_NVS_INVALID_STATE)
        return ESP_OK;
    if (err != ESP_OK) return err;
    size_t n = sizeof(cfg->ssid);
    (void)nvs_get_str(nvs, "ssid", cfg->ssid, &n);
    n = sizeof(cfg->password);
    (void)nvs_get_str(nvs, "password", cfg->password, &n);
    n = sizeof(cfg->wallpaper_url);
    (void)nvs_get_str(nvs, "wallpaper", cfg->wallpaper_url, &n);
    n = sizeof(cfg->appearance_manifest_url);
    (void)nvs_get_str(nvs, "manifest", cfg->appearance_manifest_url, &n);
    n = sizeof(cfg->assets_repository);
    (void)nvs_get_str(nvs, "assets_repo", cfg->assets_repository, &n);
    n = sizeof(cfg->assets_branch);
    (void)nvs_get_str(nvs, "assets_branch", cfg->assets_branch, &n);
    n = sizeof(cfg->timezone);
    (void)nvs_get_str(nvs, "timezone", cfg->timezone, &n);
    uint8_t method = OS_INSTALL_PRECONFIGURED;
    if (nvs_get_u8(nvs, "install", &method) == ESP_OK && method <= OS_INSTALL_SERIAL)
        cfg->install_method = (os_install_method_t)method;
    nvs_close(nvs);
    // Keep existing installations on the new preconverted system asset while
    // preserving all genuinely custom wallpaper URLs.
    if (!strcmp(cfg->wallpaper_url, OS_LEGACY_WALLPAPER_URL))
        strlcpy(cfg->wallpaper_url, OS_DEFAULT_WALLPAPER_URL, sizeof(cfg->wallpaper_url));
    if (!os_config_resolve_assets(cfg)) return ESP_ERR_INVALID_SIZE;
    return ESP_OK;
}

esp_err_t os_config_save(const os_config_t *cfg)
{
    if (!cfg) return ESP_ERR_INVALID_ARG;
    os_config_t next = *cfg;
    if (!os_config_resolve_assets(&next)) return ESP_ERR_INVALID_ARG;
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(CONFIG_NAMESPACE, NVS_READWRITE, &nvs);
    if (err != ESP_OK) return err;
    err = nvs_set_str(nvs, "ssid", next.ssid);
    if (err == ESP_OK) err = nvs_set_str(nvs, "password", next.password);
    if (err == ESP_OK) err = nvs_set_str(nvs, "wallpaper", next.wallpaper_url);
    if (err == ESP_OK) err = nvs_set_str(nvs, "manifest", next.appearance_manifest_url);
    if (err == ESP_OK) err = nvs_set_str(nvs, "assets_repo", next.assets_repository);
    if (err == ESP_OK) err = nvs_set_str(nvs, "assets_branch", next.assets_branch);
    if (err == ESP_OK) err = nvs_set_str(nvs, "timezone", next.timezone);
    if (err == ESP_OK && valid_method(next.install_method))
        err = nvs_set_u8(nvs, "install", (uint8_t)next.install_method);
    if (err == ESP_OK) err = nvs_commit(nvs);
    nvs_close(nvs);
    return err;
}

esp_err_t os_config_set_install_method(os_config_t *cfg, os_install_method_t method)
{
    if (!cfg || !valid_method(method)) return ESP_ERR_INVALID_ARG;
    os_config_t next = *cfg;
    next.install_method = method;
    esp_err_t err = os_config_save(&next);
    if (err == ESP_OK) *cfg = next;
    return err;
}

// Optional one-shot /littlefs/essos.conf import. Only supplied, non-placeholder
// values override persisted NVS settings; missing/example values never clear them.
esp_err_t os_config_import_file(os_config_t *cfg)
{
    FILE *f = fopen("/littlefs/essos.conf", "r");
    if (!f) return ESP_ERR_NOT_FOUND;
    os_config_t next = *cfg;
    char prior_derived[OS_MANIFEST_URL_MAX];
    int prior_len = snprintf(prior_derived, sizeof(prior_derived),
        "https://raw.githubusercontent.com/%s/%s/appearance.json",
        cfg->assets_repository, cfg->assets_branch);
    bool manifest_was_derived = prior_len > 0 &&
        (size_t)prior_len < sizeof(prior_derived) &&
        !strcmp(cfg->appearance_manifest_url, prior_derived);
    bool manifest_override = false;
    char line[384];
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq++ = 0;
        eq[strcspn(eq, "\r\n")] = 0;
        if (!strcmp(line, "wifi_ssid") && eq[0] && strcmp(eq, "YOUR_WIFI_NAME"))
            strlcpy(next.ssid, eq, sizeof(next.ssid));
        else if (!strcmp(line, "wifi_password") && strcmp(eq, "YOUR_WIFI_PASSWORD"))
            strlcpy(next.password, eq, sizeof(next.password));
        else if (!strcmp(line, "wallpaper_url") && !strncmp(eq, "https://", 8))
            strlcpy(next.wallpaper_url, eq, sizeof(next.wallpaper_url));
        else if (!strcmp(line, "appearance_manifest_url") && !strncmp(eq, "https://", 8)) {
            strlcpy(next.appearance_manifest_url, eq, sizeof(next.appearance_manifest_url));
            manifest_override = true;
        }
        else if (!strcmp(line, "assets_repository") && eq[0])
            strlcpy(next.assets_repository, eq, sizeof(next.assets_repository));
        else if (!strcmp(line, "assets_branch") && eq[0])
            strlcpy(next.assets_branch, eq, sizeof(next.assets_branch));
        else if (!strcmp(line, "timezone") && eq[0])
            strlcpy(next.timezone, eq, sizeof(next.timezone));
        else if (!strcmp(line, "installation_method")) {
            if (!strcmp(eq, "preconfigured")) next.install_method = OS_INSTALL_PRECONFIGURED;
            else if (!strcmp(eq, "webui")) next.install_method = OS_INSTALL_WEBUI;
            else if (!strcmp(eq, "serial")) next.install_method = OS_INSTALL_SERIAL;
        }
    }
    fclose(f);
    if (!manifest_override && manifest_was_derived &&
        (strcmp(next.assets_repository, cfg->assets_repository) ||
         strcmp(next.assets_branch, cfg->assets_branch)))
        strlcpy(next.appearance_manifest_url, OS_DEFAULT_MANIFEST_URL,
                sizeof(next.appearance_manifest_url));
    if (!os_config_resolve_assets(&next)) return ESP_ERR_INVALID_SIZE;
    esp_err_t err = os_config_save(&next);
    if (err == ESP_OK) {
        *cfg = next;
        unlink("/littlefs/essos.conf");
    }
    return err;
}
