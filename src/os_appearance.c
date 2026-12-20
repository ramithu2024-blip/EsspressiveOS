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

#define MANIFEST_PATH "/littlefs/appearance.json"
#define MANIFEST_TEMP MANIFEST_PATH ".tmp"
#define MANIFEST_MAX_BYTES 4096
#define MANIFEST_MIN_CACHE (2 * 24 * 1024)
#define MANIFEST_MAX_CACHE (1536 * 1024)

static const char *TAG = "appearance";
static os_appearance_t current;
static char current_manifest_url[OS_MANIFEST_URL_MAX];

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

static bool parse_face(const char *begin, const char *end, os_appearance_face_t *face)
{
    uint32_t value;
    char color[8];
    memset(face, 0, sizeof(*face));
    if (!json_string(begin, end, "family", face->family, sizeof(face->family), false) ||
        !json_string(begin, end, "weight", face->weight, sizeof(face->weight), false) ||
        !json_string(begin, end, "batch_url", face->batch_url, sizeof(face->batch_url), false) ||
        !json_string(begin, end, "color", color, sizeof(color), false) ||
        strncmp(face->batch_url, "https://", 8) ||
        !parse_color(color, &face->color) ||
        !json_uint(begin, end, "size", 1, 64, &value)) return false;
    face->size = (uint8_t)value;
    if (!json_uint(begin, end, "center_x", 0, 239, &value)) return false;
    face->center_x = (uint8_t)value;
    if (!json_uint(begin, end, "baseline_y", 0, 239, &value)) return false;
    face->baseline_y = (uint8_t)value;
    return true;
}

static bool parse_manifest(const char *json, os_appearance_t *out)
{
    const char *root_end = json + strlen(json);
    uint32_t version, cache_limit;
    const char *clock_end, *date_end, *clock = object_for(json, "clock", &clock_end);
    const char *date = object_for(json, "date", &date_end);
    memset(out, 0, sizeof(*out));
    if (!clock || !date ||
        !json_uint(json, root_end, "schema", 1, 1, &version) ||
        !json_uint(json, root_end, "font_cache_limit_bytes",
                   MANIFEST_MIN_CACHE, MANIFEST_MAX_CACHE, &cache_limit) ||
        !json_string(json, root_end, "wallpaper_url", out->wallpaper_url,
                     sizeof(out->wallpaper_url), true) ||
        (out->wallpaper_url[0] && strncmp(out->wallpaper_url, "https://", 8)) ||
        !parse_face(clock, clock_end, &out->clock) ||
        !parse_face(date, date_end, &out->date)) return false;
    out->font_cache_limit_bytes = cache_limit;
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
    if (!read_manifest_file(MANIFEST_PATH, text, sizeof(text)) ||
        !parse_manifest(text, &parsed)) return false;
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
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return false;
    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) { esp_http_client_cleanup(client); return false; }
    int64_t length = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status < 200 || status >= 300 || length > MANIFEST_MAX_BYTES) {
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
    char data[MANIFEST_MAX_BYTES + 1];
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
    if (err != ESP_OK || (length >= 0 && total != (size_t)length) ||
        !parse_manifest(data, &parsed)) {
        unlink(MANIFEST_TEMP);
        ESP_LOGW(TAG, "manifest download failed validation; retaining last working config");
        return false;
    }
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

void os_appearance_init(os_config_t *config)
{
    if (!config) return;
    memset(&current, 0, sizeof(current));
    strlcpy(current.wallpaper_url, config->wallpaper_url, sizeof(current.wallpaper_url));
    current.font_cache_limit_bytes = 128 * 1024;
    if (load_cached_manifest(config->appearance_manifest_url) && current.wallpaper_url[0])
        strlcpy(config->wallpaper_url, current.wallpaper_url, sizeof(config->wallpaper_url));
}

bool os_appearance_refresh(os_config_t *config)
{
    if (!config || strncmp(config->appearance_manifest_url, "https://", 8)) return false;
    // A manifest-fetch task needs a larger stack than the wallpaper worker:
    // HTTP/TLS and JSON validation have nested stack use on ESP-IDF.
    TaskHandle_t self = xTaskGetCurrentTaskHandle();
    UBaseType_t previous = uxTaskPriorityGet(self);
    vTaskPrioritySet(self, 5);
    bool refreshed = download_manifest(config->appearance_manifest_url);
    vTaskPrioritySet(self, previous);
    if (!refreshed) refreshed = load_cached_manifest(config->appearance_manifest_url);
    if (refreshed && current.wallpaper_url[0])
        strlcpy(config->wallpaper_url, current.wallpaper_url, sizeof(config->wallpaper_url));
    return refreshed;
}

void os_appearance_get(os_appearance_t *appearance)
{
    if (appearance) *appearance = current;
}
