#include "os_appearance.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "esp_crt_bundle.h"
#include "os_asset_hash.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#define MANIFEST_PATH "/littlefs/appearance.json"
#define MANIFEST_TEMP MANIFEST_PATH ".tmp"
#define MANIFEST_MAX_BYTES 4096
#define MANIFEST_MIN_CACHE (2 * 24 * 1024)
#define MANIFEST_MAX_CACHE (1024 * 1024)

static const char *TAG = "appearance";
static os_appearance_t current;
static os_appearance_icon_t current_icons[OS_APPEARANCE_ICON_MAX];
static os_appearance_icon_t pending_icons[OS_APPEARANCE_ICON_MAX];
static size_t current_icon_count;
static size_t pending_icon_count;
static SemaphoreHandle_t icon_mutex;
static char current_manifest_url[OS_MANIFEST_URL_MAX];

static bool redirect_status(int status)
{
    return status == 301 || status == 302 || status == 303 ||
           status == 307 || status == 308;
}

static esp_err_t open_appearance_response(esp_http_client_handle_t client,
                                          int64_t *length, int *status)
{
    for (unsigned redirects = 0; redirects <= 5; ++redirects) {
        esp_err_t err = esp_http_client_open(client, 0);
        if (err != ESP_OK) return err;
        *length = esp_http_client_fetch_headers(client);
        if (*length < 0) return ESP_FAIL;
        *status = esp_http_client_get_status_code(client);
        if (!redirect_status(*status)) return ESP_OK;
        if (redirects == 5) return ESP_ERR_HTTP_MAX_REDIRECT;
        ESP_LOGI(TAG, "following HTTPS appearance redirect (%d)", *status);
        esp_http_client_close(client);
        err = esp_http_client_set_redirection(client);
        if (err != ESP_OK) return err;
    }
    return ESP_ERR_HTTP_MAX_REDIRECT;
}

static const char *skip_space(const char *p)
{
    while (*p && isspace((unsigned char)*p)) ++p;
    return p;
}

static const char *object_for(const char *json, const char *name, const char **end)
{
    char key[80];
    if (snprintf(key, sizeof(key), "\"%s\"", name) >= (int)sizeof(key)) return NULL;
    const char *p = strstr(json, key);
    if (!p) return NULL;
    p = strchr(p + strlen(key), ':');
    if (!p || !(p = strchr(p, '{'))) return NULL;
    const char *start = ++p;
    unsigned depth = 1;
    bool quoted = false, escaped = false;
    for (; *p; ++p) {
        if (quoted) {
            if (escaped) escaped = false;
            else if (*p == '\\') escaped = true;
            else if (*p == '"') quoted = false;
            continue;
        }
        if (*p == '"') quoted = true;
        else if (*p == '{') ++depth;
        else if (*p == '}' && --depth == 0) {
            *end = p;
            return start;
        }
    }
    return NULL;
}

static const char *value_for(const char *begin, const char *end, const char *name)
{
    char key[80];
    if (snprintf(key, sizeof(key), "\"%s\"", name) >= (int)sizeof(key)) return NULL;
    const char *p = begin;
    while ((p = strstr(p, key)) && p < end) {
        const char *colon = strchr(p + strlen(key), ':');
        if (!colon || colon >= end) return NULL;
        return skip_space(colon + 1);
    }
    return NULL;
}

static bool json_string(const char *begin, const char *end, const char *key,
                        char *out, size_t capacity, bool optional)
{
    const char *p = value_for(begin, end, key);
    if (!p) return optional;
    if (*p != '"') return false;
    ++p;
    size_t n = 0;
    while (p < end && *p && *p != '"') {
        if (*p == '\\' || (unsigned char)*p < 0x20 || n + 1 >= capacity) return false;
        out[n++] = *p++;
    }
    if (p >= end || *p != '"') return false;
    out[n] = 0;
    return true;
}

static bool json_uint(const char *begin, const char *end, const char *key,
                      uint32_t min, uint32_t max, uint32_t *out)
{
    const char *p = value_for(begin, end, key);
    if (!p || !isdigit((unsigned char)*p)) return false;
    char *tail;
    unsigned long n = strtoul(p, &tail, 10);
    if (tail > end || n < min || n > max) return false;
    *out = (uint32_t)n;
    return true;
}

static bool parse_icons(const char *json, const char *root_end)
{
    const char *end = NULL;
    const char *p = object_for(json, "icons", &end);
    pending_icon_count = 0;
    if (!p) return true;
    while (p < end) {
        p = skip_space(p);
        while (p < end && (*p == ',' || *p == ':')) p = skip_space(p + 1);
        if (p >= end || *p == '}') break;
        if (*p != '"') return false;
        char name[OS_APPEARANCE_ICON_NAME];
        size_t n = 0;
        for (++p; p < end && *p != '"'; ++p) {
            if (*p == '\\' || (unsigned char)*p < 0x21 ||
                n + 1 >= sizeof(name)) return false;
            name[n++] = *p;
        }
        if (p >= end || *p != '"') return false;
        name[n] = 0;
        p = skip_space(p + 1);
        if (*p++ != ':') return false;
        p = skip_space(p);
        if (*p++ != '{' || pending_icon_count >= OS_APPEARANCE_ICON_MAX)
            return false;
        const char *begin = p;
        unsigned depth = 1;
        bool quoted = false, escaped = false;
        for (; p < end && depth; ++p) {
            if (quoted) {
                if (escaped) escaped = false;
                else if (*p == '\\') escaped = true;
                else if (*p == '"') quoted = false;
            } else if (*p == '"') quoted = true;
            else if (*p == '{') ++depth;
            else if (*p == '}') --depth;
        }
        if (depth || p == begin) return false;
        const char *item_end = p - 1;
        os_appearance_icon_t *icon = &pending_icons[pending_icon_count];
        memset(icon, 0, sizeof(*icon));
        strlcpy(icon->name, name, sizeof(icon->name));
        uint32_t cp, size;
        if (!json_uint(begin, item_end, "codepoint", 0x20, 0x10ffff, &cp) ||
            (cp >= 0xd800 && cp <= 0xdfff) ||
            !json_uint(begin, item_end, "size", 1, 64, &size) ||
            !json_string(begin, item_end, "batch_url", icon->batch_url,
                         sizeof(icon->batch_url), false) ||
            strncmp(icon->batch_url, "https://", 8)) return false;
        const char *persistent = value_for(begin, item_end, "persistent");
        if (!persistent || (*persistent != 't' && *persistent != 'f')) return false;
        icon->persistent = *persistent == 't';
        bool required_persistent =
            !strcmp(name, "nf-md-wifi") ||
            !strcmp(name, "nf-md-wifi_lock") ||
            !strcmp(name, "nf-md-wifi_lock_open") ||
            !strcmp(name, "nf-md-wifi_sync") ||
            !strcmp(name, "nf-md-wifi_alert") ||
            !strcmp(name, "nf-md-wifi_cog") ||
            !strcmp(name, "nf-md-connection");
        if (icon->persistent != required_persistent) return false;
        icon->codepoint = cp;
        icon->size = (uint8_t)size;
        ++pending_icon_count;
    }
    (void)root_end;
    return true;
}

static bool parse_color(const char *text, uint16_t *color)
{
    if (strlen(text) != 7 || text[0] != '#') return false;
    char *tail;
    unsigned long rgb = strtoul(text + 1, &tail, 16);
    if (tail != text + 7) return false;
    unsigned r = (rgb >> 16) & 255, g = (rgb >> 8) & 255, b = rgb & 255;
    *color = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
    return true;
}

static bool parse_color_spec(const char *begin, const char *end, const char *key,
                             uint16_t *color, char *color_key, size_t key_cap)
{
    char text[16] = {0};
    if (!json_string(begin, end, key, text, sizeof(text), false)) return false;
    if (text[0] == '#') return parse_color(text, color);
    if (!color_key || !key_cap || !text[0]) return false;
    for (const char *p = text; *p; ++p)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_'))
            return false;
    strlcpy(color_key, text, key_cap);
    return true;
}

static bool parse_icon_style(const char *begin, const char *end,
                             os_appearance_icon_style_t *style)
{
    uint32_t value;
    if (!json_uint(begin, end, "size", 1, 64, &value)) return false;
    style->size = (uint8_t)value;
    if (!parse_color_spec(begin, end, "color", &style->color,
                          style->color_key, sizeof(style->color_key)) ||
        !json_uint(begin, end, "center_x", 0, 239, &value)) return false;
    style->center_x = (uint8_t)value;
    if (!json_uint(begin, end, "center_y", 0, 239, &value)) return false;
    style->center_y = (uint8_t)value;
    return true;
}

static bool parse_status_bar(const char *json, os_appearance_t *out)
{
    out->status_wifi = (os_appearance_icon_style_t){
        .size = 48, .color = 0xCEBE, .center_x = 120, .center_y = 32,
    };
    out->status_companion = (os_appearance_icon_style_t){
        .size = 48, .color = 0x8EFD, .center_x = 160, .center_y = 32,
    };
    const char *end = NULL;
    const char *bar = object_for(json, "status_bar", &end);
    if (!bar) return true;
    const char *wifi_end = NULL, *companion_end = NULL;
    const char *wifi = object_for(bar, "wifi", &wifi_end);
    const char *companion = object_for(bar, "companion", &companion_end);
    return wifi && companion &&
           parse_icon_style(wifi, wifi_end, &out->status_wifi) &&
           parse_icon_style(companion, companion_end, &out->status_companion);
}

static bool parse_face(const char *begin, const char *end, os_appearance_face_t *face)
{
    uint32_t value;
    memset(face, 0, sizeof(*face));
    if (!json_string(begin, end, "family", face->family, sizeof(face->family), false) ||
        !json_string(begin, end, "weight", face->weight, sizeof(face->weight), false) ||
        !json_string(begin, end, "batch_url", face->batch_url, sizeof(face->batch_url), false) ||
        !parse_color_spec(begin, end, "color", &face->color,
                          face->color_key, sizeof(face->color_key)) ||
        strncmp(face->batch_url, "https://", 8) ||
        !json_uint(begin, end, "size", 1, 64, &value)) return false;
    face->size = (uint8_t)value;
    if (!json_uint(begin, end, "center_x", 0, 239, &value)) return false;
    face->center_x = (uint8_t)value;
    if (!json_uint(begin, end, "baseline_y", 0, 239, &value)) return false;
    face->baseline_y = (uint8_t)value;
    if (face->color_key[0])
        face->color = !strcmp(face->color_key, "date") ? 0xAD79 : 0xCEBE;
    return true;
}

static bool parse_meridiem(const char *clock, const char *clock_end,
                           const os_appearance_face_t *face,
                           os_appearance_meridiem_t *meridiem)
{
    meridiem->size = face->size / 4;
    if (!meridiem->size) meridiem->size = 1;
    meridiem->spacing = 4;
    meridiem->color = face->color;
    strlcpy(meridiem->color_key, face->color_key, sizeof(meridiem->color_key));
    const char *end = NULL;
    const char *obj = object_for(clock, "meridiem", &end);
    if (!obj) return true;
    uint32_t value;
    if (!json_uint(obj, end, "size", 1, 64, &value)) return false;
    meridiem->size = (uint8_t)value;
    if (!json_uint(obj, end, "spacing", 0, 32, &value)) return false;
    meridiem->spacing = (uint8_t)value;
    if (!parse_color_spec(obj, end, "color", &meridiem->color,
                          meridiem->color_key, sizeof(meridiem->color_key)) ||
        !json_string(obj, end, "batch_url", meridiem->batch_url,
                     sizeof(meridiem->batch_url), false) ||
        strncmp(meridiem->batch_url, "https://", 8)) return false;
    return true;
}

static bool parse_manifest(const char *json, os_appearance_t *out,
                           const char **failure)
{
    const char *root_end = json + strlen(json);
    uint32_t version, cache_limit;
    const char *clock_end, *date_end, *clock = object_for(json, "clock", &clock_end);
    const char *date = object_for(json, "date", &date_end);
    memset(out, 0, sizeof(*out));
    *failure = "root must contain clock and date objects";
    if (!clock || !date) return false;
    *failure = "schema must be integer 1";
    if (!json_uint(json, root_end, "schema", 1, 1, &version)) return false;
    *failure = "font_cache_limit_bytes outside 49152..1048576";
    if (!json_uint(json, root_end, "font_cache_limit_bytes",
                   MANIFEST_MIN_CACHE, MANIFEST_MAX_CACHE, &cache_limit)) return false;
    *failure = "wallpaper_url is malformed, oversized, or not HTTPS";
    if (!json_string(json, root_end, "wallpaper_url", out->wallpaper_url,
                     sizeof(out->wallpaper_url), true) ||
        (out->wallpaper_url[0] && strncmp(out->wallpaper_url, "https://", 8)))
        return false;
    *failure = "palette_url is malformed, oversized, or not HTTPS";
    if (!json_string(json, root_end, "palette_url", out->palette_url,
                     sizeof(out->palette_url), true) ||
        (out->palette_url[0] && strncmp(out->palette_url, "https://", 8)))
        return false;
    *failure = "clock face fields are invalid";
    if (!parse_face(clock, clock_end, &out->clock)) return false;
    *failure = "clock meridiem size, colour, spacing, or batch URL is invalid";
    if (!parse_meridiem(clock, clock_end, &out->clock, &out->meridiem)) return false;
    *failure = "date face fields are invalid";
    if (!parse_face(date, date_end, &out->date)) return false;
    *failure = "status_bar wifi/companion schema is invalid";
    if (!parse_status_bar(json, out)) return false;
    *failure = "icons schema, URL, codepoint, size, or persistence flag is invalid";
    if (!parse_icons(json, root_end)) return false;
    if (icon_mutex) {
        xSemaphoreTake(icon_mutex, portMAX_DELAY);
        memcpy(current_icons, pending_icons,
               pending_icon_count * sizeof(current_icons[0]));
        current_icon_count = pending_icon_count;
        xSemaphoreGive(icon_mutex);
    } else {
        memcpy(current_icons, pending_icons,
               pending_icon_count * sizeof(current_icons[0]));
        current_icon_count = pending_icon_count;
    }
    out->font_cache_limit_bytes = cache_limit;
    return true;
}

static bool fetch_json(const char *url, char *text, size_t capacity)
{
    esp_http_client_config_t cfg = {
        .url = url, .timeout_ms = 12000, .buffer_size = 512,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .disable_auto_redirect = false,
        .max_redirection_count = 5,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return false;
    int64_t length = -1;
    int status = 0;
    esp_err_t err = open_appearance_response(client, &length, &status);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "HTTPS asset request failed (%s)", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        return false;
    }
    if (status < 200 || status >= 300 || length >= (int64_t)capacity) {
        ESP_LOGW(TAG, "HTTPS asset returned HTTP %d", status);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return false;
    }
    size_t used = 0;
    while (used + 1 < capacity) {
        int n = esp_http_client_read(client, text + used, capacity - used - 1);
        if (n < 0) { err = ESP_FAIL; break; }
        if (!n) break;
        used += (size_t)n;
    }
    text[used] = 0;
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return err == ESP_OK && used && (length < 0 || used == (size_t)length);
}

static bool load_palette(os_appearance_t *appearance)
{
    if (!appearance->palette_url[0]) return true;
    static char palette[1536], value_json[128];
    static char urls[4][OS_APPEARANCE_URL];
    memset(urls, 0, sizeof(urls));
    if (!fetch_json(appearance->palette_url, palette, sizeof(palette))) {
        ESP_LOGW(TAG, "palette download failed: %s", appearance->palette_url);
        return false;
    }
    const char *colors_end = NULL;
    const char *colors = object_for(palette, "colors", &colors_end);
    if (!colors) {
        ESP_LOGW(TAG, "palette validation failed: missing colors object");
        return false;
    }
    static const char *const needed[] = {"clock", "date", "wifi", "companion"};
    for (size_t i = 0; i < sizeof(needed) / sizeof(needed[0]); ++i) {
        const char *p = value_for(colors, colors_end, needed[i]);
        if (!p && i == 3) continue; /* palette schema 1 originally omitted companion */
        if (!p || *p != '"') {
            ESP_LOGW(TAG, "palette validation failed: colors.%s must be a URL",
                     needed[i]);
            return false;
        }
        ++p;
        size_t n = 0;
        while (*p && *p != '"' && n + 1 < sizeof(urls[i])) {
            if (*p == '\\' || (unsigned char)*p < 0x20) return false;
            urls[i][n++] = *p++;
        }
        urls[i][n] = 0;
        if (!urls[i][0] || strncmp(urls[i], "https://", 8)) {
            ESP_LOGW(TAG, "palette validation failed: colors.%s URL is invalid",
                     needed[i]);
            return false;
        }
    }
    os_appearance_face_t *faces[] = {&appearance->clock, &appearance->date};
    os_appearance_icon_style_t *styles[] = {
        &appearance->status_wifi, &appearance->status_companion
    };
    const char *keys[] = {"clock", "date", "wifi", "companion"};
    uint16_t *destinations[] = {
        &faces[0]->color, &faces[1]->color, &styles[0]->color,
        &styles[1]->color
    };
    char *references[] = {
        faces[0]->color_key, faces[1]->color_key, styles[0]->color_key,
        styles[1]->color_key
    };
    for (size_t i = 0; i < 4; ++i) {
        if (strcmp(references[i], keys[i])) continue;
        if (!fetch_json(urls[i], value_json, sizeof(value_json))) {
            ESP_LOGW(TAG, "palette value download failed: colors.%s (%s)",
                     keys[i], urls[i]);
            return false;
        }
        const char *end = value_json + strlen(value_json);
        char hex[8];
        uint32_t schema;
        if (!json_uint(value_json, end, "schema", 1, 1, &schema) ||
            !json_string(value_json, end, "value", hex, sizeof(hex), false) ||
            !parse_color(hex, destinations[i])) {
            ESP_LOGW(TAG, "palette value validation failed: colors.%s schema/value",
                     keys[i]);
            return false;
        }
    }
    ESP_LOGI(TAG, "active palette values loaded (clock, date, Wi-Fi)");
    return true;
}

static bool read_manifest_file(const char *path, char *buf, size_t capacity)
{
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    size_t n = fread(buf, 1, capacity - 1, f);
    bool too_large = fgetc(f) != EOF;
    fclose(f);
    if (too_large) return false;
    buf[n] = 0;
    return n != 0;
}

static bool load_cached_manifest(const char *url)
{
    static char text[MANIFEST_MAX_BYTES + 1];
    char expected[65] = {0}, actual[65];
    FILE *digest = fopen(MANIFEST_PATH ".sha256", "rb");
    if (digest) {
        bool digest_ok = fread(expected, 1, 64, digest) == 64 && fgetc(digest) == EOF;
        fclose(digest);
        if (!digest_ok || !os_asset_content_id(MANIFEST_PATH, actual, sizeof(actual)) ||
            memcmp(expected, actual, 64)) return false;
    }
    os_appearance_t parsed;
    const char *failure = "cached manifest unreadable or too large";
    if (!read_manifest_file(MANIFEST_PATH, text, sizeof(text))) return false;
    if (!parse_manifest(text, &parsed, &failure)) {
        ESP_LOGW(TAG, "cached manifest validation failed: %s", failure);
        return false;
    }
    current = parsed;
    strlcpy(current_manifest_url, url, sizeof(current_manifest_url));
    ESP_LOGI(TAG, "using cached appearance manifest");
    return true;
}

static bool download_manifest(const char *url)
{
    esp_http_client_config_t cfg = {
        .url = url, .timeout_ms = 15000, .buffer_size = 512,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .disable_auto_redirect = false,
        .max_redirection_count = 5,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return false;
    int64_t length = -1;
    int status = 0;
    esp_err_t err = open_appearance_response(client, &length, &status);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "manifest HTTPS request failed: %s", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        return false;
    }
    if (status < 200 || status >= 300 || length > MANIFEST_MAX_BYTES) {
        ESP_LOGW(TAG, "manifest response rejected: HTTP %d, content-length=%lld",
                 status, (long long)length);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return false;
    }
    FILE *f = fopen(MANIFEST_TEMP, "wb");
    if (!f) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return false;
    }
    char *data = malloc(MANIFEST_MAX_BYTES + 1);
    if (!data) {
        fclose(f);
        unlink(MANIFEST_TEMP);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        ESP_LOGW(TAG, "manifest download failed: not enough heap for bounded buffer");
        return false;
    }
    size_t total = 0;
    while (total < MANIFEST_MAX_BYTES) {
        int n = esp_http_client_read(client, data + total,
                                     MANIFEST_MAX_BYTES - total);
        if (n < 0) { err = ESP_FAIL; break; }
        if (n == 0) break;
        if (fwrite(data + total, 1, n, f) != (size_t)n) { err = ESP_FAIL; break; }
        total += (size_t)n;
    }
    if (total == MANIFEST_MAX_BYTES) err = ESP_ERR_INVALID_SIZE;
    data[total] = 0;
    if (fclose(f) != 0) err = ESP_FAIL;
    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    os_appearance_t parsed;
    const char *failure = "unknown validation error";
    bool parsed_ok = err == ESP_OK &&
        (length < 0 || total == (size_t)length) &&
        parse_manifest(data, &parsed, &failure);
    free(data);
    if (!parsed_ok) {
        unlink(MANIFEST_TEMP);
        if (err != ESP_OK)
            ESP_LOGW(TAG, "manifest download failed: %s (%u bytes)",
                     esp_err_to_name(err), (unsigned)total);
        else if (length >= 0 && total != (size_t)length)
            ESP_LOGW(TAG, "manifest download truncated: got %u of %lld bytes",
                     (unsigned)total, (long long)length);
        else
            ESP_LOGW(TAG, "manifest validation failed: %s", failure);
        return false;
    }
    if (!load_palette(&parsed))
        ESP_LOGW(TAG, "palette unavailable; retaining safe built-in contrast colours");
    else if (!strcmp(parsed.meridiem.color_key, "clock"))
        parsed.meridiem.color = parsed.clock.color;
    else if (!strcmp(parsed.meridiem.color_key, "date"))
        parsed.meridiem.color = parsed.date.color;
    if (rename(MANIFEST_TEMP, MANIFEST_PATH) != 0) {
        unlink(MANIFEST_TEMP);
        return false;
    }
    char digest[65];
    if (os_asset_content_id(MANIFEST_PATH, digest, sizeof(digest))) {
        FILE *hash = fopen(MANIFEST_PATH ".sha256.tmp", "wb");
        if (hash) {
            bool saved = fwrite(digest, 1, 64, hash) == 64;
            if (fclose(hash) != 0) saved = false;
            if (saved) (void)rename(MANIFEST_PATH ".sha256.tmp",
                                    MANIFEST_PATH ".sha256");
            else unlink(MANIFEST_PATH ".sha256.tmp");
        }
    }
    current = parsed;
    strlcpy(current_manifest_url, url, sizeof(current_manifest_url));
    ESP_LOGI(TAG, "appearance manifest loaded");
    return true;
}

void os_appearance_init(const os_config_t *config)
{
    if (!config) return;
    if (!icon_mutex) icon_mutex = xSemaphoreCreateMutex();
    memset(&current, 0, sizeof(current));
    current.font_cache_limit_bytes = 128 * 1024;
    (void)load_cached_manifest(config->appearance_manifest_url);
}

bool os_appearance_refresh(const os_config_t *config)
{
    if (!config || strncmp(config->appearance_manifest_url, "https://", 8)) return false;
    // A manifest-fetch task needs a larger stack than the wallpaper worker:
    // HTTP/TLS and JSON validation have nested stack use on ESP-IDF.
    TaskHandle_t self = xTaskGetCurrentTaskHandle();
    UBaseType_t previous = uxTaskPriorityGet(self);
    vTaskPrioritySet(self, 5);
    bool refreshed = download_manifest(config->appearance_manifest_url);
    vTaskPrioritySet(self, previous);
    return refreshed;
}

void os_appearance_get(os_appearance_t *appearance)
{
    if (appearance) *appearance = current;
}

size_t os_appearance_icon_count(void)
{
    if (icon_mutex) xSemaphoreTake(icon_mutex, portMAX_DELAY);
    size_t count = current_icon_count;
    if (icon_mutex) xSemaphoreGive(icon_mutex);
    return count;
}

bool os_appearance_icon_at(size_t index, os_appearance_icon_t *icon)
{
    if (!icon) return false;
    if (icon_mutex) xSemaphoreTake(icon_mutex, portMAX_DELAY);
    bool found = index < current_icon_count;
    if (found) *icon = current_icons[index];
    if (icon_mutex) xSemaphoreGive(icon_mutex);
    return found;
}

bool os_appearance_icon_find(const char *name, os_appearance_icon_t *icon)
{
    if (!name || !icon) return false;
    if (icon_mutex) xSemaphoreTake(icon_mutex, portMAX_DELAY);
    bool found = false;
    for (size_t i = 0; i < current_icon_count; ++i)
        if (!strcmp(current_icons[i].name, name)) {
            *icon = current_icons[i];
            found = true;
            break;
        }
    if (icon_mutex) xSemaphoreGive(icon_mutex);
    return found;
}
