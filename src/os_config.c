#include "os_config.h"
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_random.h"
#include "psa/crypto.h"
#include "os_timezone.h"

#define CONFIG_NAMESPACE "essos"
#define DEFAULT_ASSETS_REPOSITORY "ramithu2024-blip/EsspressiveOS-assets"
#define DEFAULT_ASSETS_BRANCH "main"
#define DEFAULT_TIMEZONE "Etc/UTC"
#define PASSWORD_SALT_BYTES 16
#define PASSWORD_HASH_BYTES 32
#define PASSWORD_ITERATIONS 12000

bool os_config_wallpaper_url_allowed(const char *url, bool allow_http)
{
    if (!url) return false;
    const char *host;
    if (!strncasecmp(url, "https://", 8)) host = url + 8;
    else if (allow_http && !strncasecmp(url, "http://", 7)) host = url + 7;
    else return false;
    size_t host_len = strcspn(host, "/?#");
    if (!host_len || memchr(host, '@', host_len)) return false;
    for (const unsigned char *p = (const unsigned char *)url; *p; ++p)
        if (*p <= 0x20 || *p == 0x7f || *p == '\\') return false;
    return true;
}

static bool valid_date_format(const char *format)
{
    static const char *const allowed[] = {"%Y-%m-%d", "%d/%m/%Y", "%m/%d/%Y",
        "%d.%m.%Y", "%b %d, %Y", "%d %b %Y", "%A, %B %d", "%a %d %b"};
    for (size_t i = 0; i < sizeof(allowed) / sizeof(allowed[0]); ++i)
        if (!strcmp(format, allowed[i])) return true;
    return false;
}

static bool read_password_record(uint8_t salt[PASSWORD_SALT_BYTES],
                                 uint8_t digest[PASSWORD_HASH_BYTES])
{
    nvs_handle_t nvs;
    if (nvs_open(CONFIG_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) return false;
    size_t salt_len = PASSWORD_SALT_BYTES, digest_len = PASSWORD_HASH_BYTES;
    esp_err_t a = nvs_get_blob(nvs, "edit_salt", salt, &salt_len);
    esp_err_t b = nvs_get_blob(nvs, "edit_hash", digest, &digest_len);
    nvs_close(nvs);
    return a == ESP_OK && b == ESP_OK && salt_len == PASSWORD_SALT_BYTES &&
           digest_len == PASSWORD_HASH_BYTES;
}

static bool derive_password(const char *password, const uint8_t salt[PASSWORD_SALT_BYTES],
                            uint8_t digest[PASSWORD_HASH_BYTES])
{
    psa_key_derivation_operation_t op = PSA_KEY_DERIVATION_OPERATION_INIT;
    psa_status_t st = psa_crypto_init();
    if (st != PSA_SUCCESS) return false;
    st = psa_key_derivation_setup(&op, PSA_ALG_PBKDF2_HMAC(PSA_ALG_SHA_256));
    if (st == PSA_SUCCESS)
        st = psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_SALT,
                                             salt, PASSWORD_SALT_BYTES);
    if (st == PSA_SUCCESS)
        st = psa_key_derivation_input_integer(&op, PSA_KEY_DERIVATION_INPUT_COST,
                                               PASSWORD_ITERATIONS);
    if (st == PSA_SUCCESS)
        st = psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_PASSWORD,
                                             (const uint8_t *)password, strlen(password));
    if (st == PSA_SUCCESS)
        st = psa_key_derivation_output_bytes(&op, digest, PASSWORD_HASH_BYTES);
    psa_key_derivation_abort(&op);
    return st == PSA_SUCCESS;
}

bool os_config_edit_password_required(void)
{
    nvs_handle_t nvs;
    if (nvs_open(CONFIG_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) return false;
    size_t salt_len = 0, digest_len = 0;
    esp_err_t salt = nvs_get_blob(nvs, "edit_salt", NULL, &salt_len);
    esp_err_t digest = nvs_get_blob(nvs, "edit_hash", NULL, &digest_len);
    nvs_close(nvs);
    return salt == ESP_OK && digest == ESP_OK &&
           salt_len == PASSWORD_SALT_BYTES && digest_len == PASSWORD_HASH_BYTES;
}

bool os_config_edit_password_matches(const char *password)
{
    uint8_t salt[PASSWORD_SALT_BYTES], expected[PASSWORD_HASH_BYTES], actual[PASSWORD_HASH_BYTES];
    if (!password || !read_password_record(salt, expected) ||
        !derive_password(password, salt, actual)) return false;
    uint8_t diff = 0;
    for (size_t i = 0; i < sizeof(actual); ++i) diff |= actual[i] ^ expected[i];
    return diff == 0;
}

esp_err_t os_config_set_edit_password(const char *password)
{
    if (!password || strlen(password) < 8 || strlen(password) >= OS_EDIT_PASSWORD_MAX)
        return ESP_ERR_INVALID_ARG;
    uint8_t salt[PASSWORD_SALT_BYTES], digest[PASSWORD_HASH_BYTES];
    esp_fill_random(salt, sizeof(salt));
    if (!derive_password(password, salt, digest)) return ESP_FAIL;
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(CONFIG_NAMESPACE, NVS_READWRITE, &nvs);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(nvs, "edit_salt", salt, sizeof(salt));
    if (err == ESP_OK) err = nvs_set_blob(nvs, "edit_hash", digest, sizeof(digest));
    if (err == ESP_OK) err = nvs_commit(nvs);
    nvs_close(nvs);
    return err;
}

esp_err_t os_config_clear_edit_password(void)
{
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(CONFIG_NAMESPACE, NVS_READWRITE, &nvs);
    if (err != ESP_OK) return err;
    err = nvs_erase_key(nvs, "edit_salt");
    if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
    if (err == ESP_OK) {
        esp_err_t hash_err = nvs_erase_key(nvs, "edit_hash");
        if (hash_err != ESP_OK && hash_err != ESP_ERR_NVS_NOT_FOUND)
            err = hash_err;
    }
    if (err == ESP_OK) err = nvs_commit(nvs);
    nvs_close(nvs);
    return err;
}

bool os_config_valid(const os_config_t *cfg)
{
    if (!cfg || strlen(cfg->ssid) >= sizeof(cfg->ssid) ||
        strlen(cfg->password) >= sizeof(cfg->password) ||
        strlen(cfg->appearance_manifest_url) >= sizeof(cfg->appearance_manifest_url) ||
        strlen(cfg->timezone) >= sizeof(cfg->timezone) ||
        !valid_date_format(cfg->date_format) ||
        !os_timezone_find(cfg->timezone) ||
        (cfg->appearance_manifest_url[0] &&
         (strncmp(cfg->appearance_manifest_url, "https://", 8) ||
          !os_config_wallpaper_url_allowed(cfg->appearance_manifest_url, false)))) return false;
    os_config_t copy = *cfg;
    return os_config_resolve_assets(&copy);
}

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
    strlcpy(cfg->appearance_manifest_url, OS_DEFAULT_MANIFEST_URL,
            sizeof(cfg->appearance_manifest_url));
    strlcpy(cfg->assets_repository, DEFAULT_ASSETS_REPOSITORY,
            sizeof(cfg->assets_repository));
    strlcpy(cfg->assets_branch, DEFAULT_ASSETS_BRANCH, sizeof(cfg->assets_branch));
    strlcpy(cfg->timezone, DEFAULT_TIMEZONE, sizeof(cfg->timezone));
    strlcpy(cfg->date_format, "%Y-%m-%d", sizeof(cfg->date_format));
    cfg->clock_24_hour = true;
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(CONFIG_NAMESPACE, NVS_READONLY, &nvs);
    if (err == ESP_ERR_NVS_NOT_FOUND || err == ESP_ERR_NVS_INVALID_STATE)
        return ESP_OK;
    if (err != ESP_OK) return err;
    size_t n = sizeof(cfg->ssid);
    (void)nvs_get_str(nvs, "ssid", cfg->ssid, &n);
    n = sizeof(cfg->password);
    (void)nvs_get_str(nvs, "password", cfg->password, &n);
    size_t legacy_wallpaper_size = 0;
    bool legacy_wallpaper = nvs_get_str(nvs, "wallpaper", NULL, &legacy_wallpaper_size) == ESP_OK;
    uint8_t allow_http = 0;
    if (nvs_get_u8(nvs, "wallpaper_http", &allow_http) == ESP_OK)
        cfg->allow_insecure_wallpapers = allow_http == 1;
    n = sizeof(cfg->appearance_manifest_url);
    (void)nvs_get_str(nvs, "manifest", cfg->appearance_manifest_url, &n);
    n = sizeof(cfg->assets_repository);
    (void)nvs_get_str(nvs, "assets_repo", cfg->assets_repository, &n);
    n = sizeof(cfg->assets_branch);
    (void)nvs_get_str(nvs, "assets_branch", cfg->assets_branch, &n);
    n = sizeof(cfg->timezone);
    (void)nvs_get_str(nvs, "timezone", cfg->timezone, &n);
    n = sizeof(cfg->date_format);
    (void)nvs_get_str(nvs, "date_format", cfg->date_format, &n);
    uint8_t clock_24_hour = cfg->clock_24_hour ? 1 : 0;
    if (nvs_get_u8(nvs, "clock_24h", &clock_24_hour) == ESP_OK)
        cfg->clock_24_hour = clock_24_hour != 0;
    if (!valid_date_format(cfg->date_format))
        strlcpy(cfg->date_format, "%Y-%m-%d", sizeof(cfg->date_format));
    if (!strcmp(cfg->timezone, "UTC0") || !os_timezone_find(cfg->timezone))
        strlcpy(cfg->timezone, DEFAULT_TIMEZONE, sizeof(cfg->timezone));
    uint8_t method = OS_INSTALL_PRECONFIGURED;
    if (nvs_get_u8(nvs, "install", &method) == ESP_OK && method <= OS_INSTALL_SERIAL)
        cfg->install_method = (os_install_method_t)method;
    nvs_close(nvs);
    if (legacy_wallpaper && nvs_open(CONFIG_NAMESPACE, NVS_READWRITE, &nvs) == ESP_OK) {
        if (nvs_erase_key(nvs, "wallpaper") == ESP_OK) (void)nvs_commit(nvs);
        nvs_close(nvs);
    }
    if (!os_config_resolve_assets(cfg)) return ESP_ERR_INVALID_SIZE;
    return ESP_OK;
}

esp_err_t os_config_save(const os_config_t *cfg)
{
    if (!cfg || !os_config_valid(cfg)) return ESP_ERR_INVALID_ARG;
    os_config_t next = *cfg;
    if (!os_config_resolve_assets(&next)) return ESP_ERR_INVALID_ARG;
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(CONFIG_NAMESPACE, NVS_READWRITE, &nvs);
    if (err != ESP_OK) return err;
    err = nvs_set_str(nvs, "ssid", next.ssid);
    if (err == ESP_OK) err = nvs_set_str(nvs, "password", next.password);
    if (err == ESP_OK) err = nvs_set_u8(nvs, "wallpaper_http", next.allow_insecure_wallpapers);
    if (err == ESP_OK) err = nvs_set_str(nvs, "manifest", next.appearance_manifest_url);
    if (err == ESP_OK) err = nvs_set_str(nvs, "assets_repo", next.assets_repository);
    if (err == ESP_OK) err = nvs_set_str(nvs, "assets_branch", next.assets_branch);
    if (err == ESP_OK) err = nvs_set_str(nvs, "timezone", next.timezone);
    if (err == ESP_OK) err = nvs_set_str(nvs, "date_format", next.date_format);
    if (err == ESP_OK) err = nvs_set_u8(nvs, "clock_24h", next.clock_24_hour ? 1 : 0);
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
        else if (!strcmp(line, "allow_insecure_wallpapers")) {
            if (strcmp(eq, "true") && strcmp(eq, "false")) {
                fclose(f);
                return ESP_ERR_INVALID_ARG;
            }
            next.allow_insecure_wallpapers = !strcmp(eq, "true");
        }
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
        else if (!strcmp(line, "clock_format")) {
            if (!strcmp(eq, "12h") || !strcmp(eq, "24h"))
                next.clock_24_hour = !strcmp(eq, "24h");
        }
        else if (!strcmp(line, "date_format") && valid_date_format(eq))
            strlcpy(next.date_format, eq, sizeof(next.date_format));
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
