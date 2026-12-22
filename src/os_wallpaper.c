#include "os_wallpaper.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_crt_bundle.h"
#include "esp_littlefs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "os_display.h"
#include "os_font.h"
#include "os_appearance.h"
#include "os_network.h"
#include "os_asset_hash.h"
#include "jpeg/tjpgd.h"

#define FS "/littlefs"
#define JPEG_FILE FS "/wallpaper.jpg"
#define RGB_FILE FS "/wallpaper.rgb565"
#define SYSTEM_RGB_FILE FS "/system-wallpaper.rgb565be"
#define SYSTEM_RGB_TEMP SYSTEM_RGB_FILE ".tmp"
#define URL_FILE FS "/wallpaper.url"
#define HASH_FILE FS "/wallpaper.sha256"
#define MAX_JPEG_BYTES (1536 * 1024)
#define SYSTEM_RGB_BYTES (OS_LCD_W * OS_LCD_H * 2)
#define FALLBACK 0x18E5 /* Catppuccin Mocha #1e1e2e */

static const char *TAG = "wallpaper";
static volatile bool ready;
static volatile uint32_t wallpaper_generation;
static volatile bool task_running;
static volatile bool appearance_refresh_requested;
static os_config_t wall_config;
static const os_config_t *wall_cfg = &wall_config;
static FILE *rgb_out;
static int crop_x, crop_y, scaled_w, scaled_h;
static uint16_t tilebuf[OS_LCD_W * 16];
static int tilebuf_top, tilebuf_rows;
static bool cache_write_failed;
static int last_http_status;
static void render_cached(void);

static bool supported_http_error(int code)
{
    switch (code) {
    case 400: case 401: case 403: case 404:
    case 429: case 500: case 501: case 503: return true;
    default: return false;
    }
}

static void show_http_error_screen(int code)
{
    if (!supported_http_error(code)) return;
    char url[192];
    snprintf(url, sizeof(url),
        "https://raw.githubusercontent.com/ramithu2024-blip/EsspressiveOS-assets/main/error-screens/http-%d.rgb565be",
        code);
    esp_http_client_config_t cfg = {
        .url = url, .timeout_ms = 10000, .buffer_size = 1024,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return;
    esp_err_t err = esp_http_client_open(client, 0);
    int64_t length = err == ESP_OK ? esp_http_client_fetch_headers(client) : -1;
    int status = err == ESP_OK ? esp_http_client_get_status_code(client) : 0;
    if (err != ESP_OK || status != 200 || length != OS_LCD_W * OS_LCD_H * 2) {
        if (err != ESP_OK)
            ESP_LOGW(TAG, "official HTTP error screen unavailable: %s",
                     esp_err_to_name(err));
        else
            ESP_LOGW(TAG, "official HTTP error screen returned HTTP %d", status);
        esp_http_client_cleanup(client);
        return;
    }
    const char *path = "/littlefs/http-error-screen.tmp";
    FILE *f = fopen(path, "wb");
    if (!f) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return;
    }
    uint8_t row[OS_LCD_W * 2];
    size_t total = 0;
    while (total < OS_LCD_W * OS_LCD_H * 2) {
        int n = esp_http_client_read(client, (char *)row, sizeof(row));
        if (n <= 0 || (n & 1) || fwrite(row, 1, n, f) != (size_t)n) {
            err = ESP_FAIL;
            break;
        }
        total += (size_t)n;
    }
    if (fclose(f) != 0) err = ESP_FAIL;
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    if (err != ESP_OK || total != OS_LCD_W * OS_LCD_H * 2) {
        unlink(path);
        return;
    }
    f = fopen(path, "rb");
    if (!f) return;
    for (int y = 0; y < OS_LCD_H; ++y) {
        if (fread(row, 1, sizeof(row), f) != sizeof(row)) break;
        os_display_blit_rgb565_be(0, y, OS_LCD_W, 1, row);
    }
    fclose(f);
    unlink(path);
    ESP_LOGE(TAG, "asset request returned HTTP %d; displayed official error screen", code);
}

static bool is_rgb565_wallpaper(const char *url)
{
    size_t n = strlen(url);
    const char *suffix = "-rgb565be.bin";
    size_t suffix_len = strlen(suffix);
    return !strcmp(url, OS_DEFAULT_WALLPAPER_URL) ||
           (n >= suffix_len && !strcmp(url + n - suffix_len, suffix));
}

static bool remember_cache_url(void)
{
    char hash[65];
    const char *cache_path = is_rgb565_wallpaper(wall_cfg->wallpaper_url) ?
                             SYSTEM_RGB_FILE : RGB_FILE;
    if (!os_asset_content_id(cache_path, hash, sizeof(hash))) return false;
    FILE *f = fopen(URL_FILE, "wb");
    if (!f) return false;
    size_t len = strlen(wall_cfg->wallpaper_url);
    bool ok = fwrite(wall_cfg->wallpaper_url, 1, len, f) == len;
    if (fclose(f) != 0) ok = false;
    f = fopen(HASH_FILE ".tmp", "wb");
    if (!f) return false;
    ok = ok && fwrite(hash, 1, 64, f) == 64;
    if (fclose(f) != 0) ok = false;
    if (ok && rename(HASH_FILE ".tmp", HASH_FILE) != 0) ok = false;
    if (!ok) unlink(HASH_FILE ".tmp");
    return ok;
}

bool os_wallpaper_ready(void) { return ready; }
uint32_t os_wallpaper_generation(void) { return wallpaper_generation; }

bool os_wallpaper_read_region(int x, int y, int w, int h, uint16_t *pixels)
{
    if (!pixels || x < 0 || y < 0 || w <= 0 || h <= 0 ||
        x + w > OS_LCD_W || y + h > OS_LCD_H) return false;
    bool system_cache = is_rgb565_wallpaper(wall_cfg->wallpaper_url);
    const char *path = system_cache ? SYSTEM_RGB_FILE : RGB_FILE;
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    bool ok = true;
    for (int row = 0; row < h; ++row) {
        long offset = ((long)(y + row) * OS_LCD_W + x) * 2;
        uint16_t *dst = pixels + (size_t)row * w;
        if (fseek(f, offset, SEEK_SET) != 0) {
            ok = false;
            break;
        }
        if (system_cache) {
            uint8_t be[OS_LCD_W * 2];
            if (fread(be, 2, w, f) != (size_t)w) { ok = false; break; }
            for (int col = 0; col < w; ++col)
                dst[col] = ((uint16_t)be[col * 2] << 8) | be[col * 2 + 1];
        } else if (fread(dst, sizeof(*dst), w, f) != (size_t)w) {
            ok = false;
            break;
        }
    }
    fclose(f);
    return ok;
}

static bool cached_url_matches(void)
{
    char old[OS_URL_MAX] = {0};
    FILE *f = fopen(URL_FILE, "r");
    if (!f) return false;
    size_t n = fread(old, 1, sizeof(old)-1, f);
    fclose(f);
    if (n != strlen(wall_cfg->wallpaper_url) ||
        memcmp(old, wall_cfg->wallpaper_url, n) != 0) return false;
    // Legacy cache entries did not record content identities; keep them usable
    // and add a digest on the next successful refresh.
    f = fopen(HASH_FILE, "rb");
    if (!f) return true;
    char expected[65] = {0}, actual[65];
    bool read_ok = fread(expected, 1, 64, f) == 64 && fgetc(f) == EOF;
    fclose(f);
    const char *cache_path = is_rgb565_wallpaper(wall_cfg->wallpaper_url) ?
                             SYSTEM_RGB_FILE : RGB_FILE;
    return read_ok && os_asset_content_id(cache_path, actual, sizeof(actual)) &&
           !memcmp(expected, actual, 64);
}

static esp_err_t download_jpeg(void)
{
    last_http_status = 0;
    esp_http_client_config_t cfg = {
        .url = wall_cfg->wallpaper_url,
        .timeout_ms = 30000,
        .buffer_size = 1024,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .keep_alive_enable = true,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return ESP_ERR_NO_MEM;
    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) { esp_http_client_cleanup(client); return err; }
    int64_t length = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status < 200 || status >= 300 || length > MAX_JPEG_BYTES) {
        last_http_status = status;
        if (status < 200 || status >= 300)
            ESP_LOGE(TAG, "wallpaper request returned HTTP %d", status);
        esp_http_client_close(client); esp_http_client_cleanup(client);
        return ESP_ERR_INVALID_SIZE;
    }
    FILE *f = fopen(JPEG_FILE ".tmp", "wb");
    if (!f) { esp_http_client_close(client); esp_http_client_cleanup(client); return ESP_FAIL; }
    uint8_t block[1024];
    size_t total = 0;
    while (1) {
        int n = esp_http_client_read(client, (char *)block, sizeof(block));
        if (n < 0) { err = ESP_FAIL; break; }
        if (n == 0) break;
        if (total + n > MAX_JPEG_BYTES || fwrite(block, 1, n, f) != (size_t)n) {
            err = ESP_ERR_INVALID_SIZE; break;
        }
        total += n;
    }
    if (fclose(f) != 0 && err == ESP_OK) err = ESP_FAIL;
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    if (err == ESP_OK && total > 4 && rename(JPEG_FILE ".tmp", JPEG_FILE) == 0) {
        FILE *u = fopen(URL_FILE ".tmp", "wb");
        if (u) { fwrite(wall_cfg->wallpaper_url, 1, strlen(wall_cfg->wallpaper_url), u); fclose(u); rename(URL_FILE ".tmp", URL_FILE); }
        ESP_LOGI(TAG, "JPEG downloaded: %u bytes", (unsigned)total);
        return ESP_OK;
    }
    unlink(JPEG_FILE ".tmp");
    return err == ESP_OK ? ESP_ERR_INVALID_SIZE : err;
}

static void render_system_rgb(void)
{
    FILE *f = fopen(SYSTEM_RGB_FILE, "rb");
    if (!f) return;
    uint8_t row[OS_LCD_W * 2];
    for (int y = 0; y < OS_LCD_H; ++y) {
        if (fread(row, 1, sizeof(row), f) != sizeof(row)) break;
        os_display_blit_rgb565_be(0, y, OS_LCD_W, 1, row);
    }
    fclose(f);
    ++wallpaper_generation;
}

static esp_err_t download_system_rgb(void)
{
    last_http_status = 0;
    esp_http_client_config_t cfg = {
        .url = wall_cfg->wallpaper_url,
        .timeout_ms = 30000,
        .buffer_size = 1024,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return ESP_ERR_NO_MEM;
    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        esp_http_client_cleanup(client);
        return err;
    }
    int64_t length = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status < 200 || status >= 300 || length != SYSTEM_RGB_BYTES) {
        last_http_status = status;
        if (status < 200 || status >= 300)
            ESP_LOGE(TAG, "wallpaper request returned HTTP %d", status);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return ESP_ERR_INVALID_SIZE;
    }
    FILE *f = fopen(SYSTEM_RGB_TEMP, "wb");
    if (!f) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }

    uint8_t row[OS_LCD_W * 2];
    size_t have = 0, total = 0;
    int y = 0;
    while (total < SYSTEM_RGB_BYTES) {
        int want = sizeof(row) - have;
        int n = esp_http_client_read(client, (char *)row + have, want);
        if (n < 0) { err = ESP_FAIL; break; }
        if (n == 0) { err = ESP_ERR_INVALID_SIZE; break; }
        if (fwrite(row + have, 1, n, f) != (size_t)n) {
            err = ESP_FAIL;
            break;
        }
        have += (size_t)n;
        total += (size_t)n;
        if (have == sizeof(row)) {
            ++y;
            have = 0;
        }
    }
    if (fclose(f) != 0 && err == ESP_OK) err = ESP_FAIL;
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    if (err == ESP_OK && total == SYSTEM_RGB_BYTES && y == OS_LCD_H &&
        rename(SYSTEM_RGB_TEMP, SYSTEM_RGB_FILE) == 0) {
        if (!remember_cache_url())
            ESP_LOGW(TAG, "could not persist system wallpaper cache URL");
        ESP_LOGI(TAG, "RGB565 system wallpaper streamed: %u bytes", (unsigned)total);
        render_system_rgb();
        return ESP_OK;
    }
    unlink(SYSTEM_RGB_TEMP);
    return err == ESP_OK ? ESP_FAIL : err;
}

static size_t jpeg_input(JDEC *jd, uint8_t *buf, size_t len)
{
    FILE *f = (FILE *)jd->device;
    // TJpgDec passes a NULL buffer when it wants an unknown JPEG marker
    // segment skipped (typically a large EXIF/ICC APP segment).
    if (!buf) {
        if (fseek(f, (long)len, SEEK_CUR) == 0) return len;
        uint8_t discard[64];
        size_t skipped = 0;
        while (skipped < len) {
            size_t n = len - skipped;
            if (n > sizeof(discard)) n = sizeof(discard);
            n = fread(discard, 1, n, f);
            if (!n) break;
            skipped += n;
        }
        return skipped;
    }
    return fread(buf, 1, len, f);
}

static int jpeg_output(JDEC *jd, void *bitmap, JRECT *rect)
{
    (void)jd;
    uint16_t *src = bitmap;
    int rw = rect->right - rect->left + 1;
    int rh = rect->bottom - rect->top + 1;
    if (rh <= 0 || rh > 16) return 0;
    tilebuf_top = rect->top;
    tilebuf_rows = rh;
    int x0 = rect->left < crop_x ? crop_x : rect->left;
    int y0 = rect->top < crop_y ? crop_y : rect->top;
    int x1 = rect->right >= crop_x + OS_LCD_W ? crop_x + OS_LCD_W - 1 : rect->right;
    int y1 = rect->bottom >= crop_y + OS_LCD_H ? crop_y + OS_LCD_H - 1 : rect->bottom;
    if (x0 <= x1 && y0 <= y1) {
        int count = x1 - x0 + 1;
        int dx = x0 - crop_x;
        for (int y = y0; y <= y1; ++y) {
            int sx = x0 - rect->left, sy = y - rect->top;
            memcpy(tilebuf + sy * OS_LCD_W + dx,
                   src + sy * rw + sx, (size_t)count * sizeof(uint16_t));
        }
    }
    // TJpgDec visits MCUs left-to-right. Flush one complete cropped row band
    // at its last MCU, avoiding thousands of tiny flash writes and SPI calls.
    if (rect->right + 1 >= scaled_w && rgb_out) {
        int first = tilebuf_top < crop_y ? crop_y : tilebuf_top;
        int last = tilebuf_top + tilebuf_rows;
        if (last > crop_y + OS_LCD_H) last = crop_y + OS_LCD_H;
        if (first < last) {
            size_t rows = (size_t)(last - first);
            long offset = (long)(first - crop_y) * OS_LCD_W * sizeof(uint16_t);
            if (fseek(rgb_out, offset, SEEK_SET) != 0 ||
                fwrite(tilebuf + (first - tilebuf_top) * OS_LCD_W,
                       sizeof(uint16_t), rows * OS_LCD_W, rgb_out) != rows * OS_LCD_W) {
                cache_write_failed = true;
                return 0;
            }
        }
    }
    return 1;
}

static esp_err_t decode_and_cache(void)
{
    FILE *f = fopen(JPEG_FILE, "rb");
    if (!f) return ESP_ERR_NOT_FOUND;
    struct stat st;
    if (fstat(fileno(f), &st) || st.st_size < 4 || st.st_size > MAX_JPEG_BYTES) {
        fclose(f); return ESP_ERR_INVALID_SIZE;
    }
    size_t pool_sz = 8192;
    void *pool = heap_caps_malloc(pool_sz, MALLOC_CAP_8BIT);
    if (!pool) { fclose(f); return ESP_ERR_NO_MEM; }
    JDEC jd;
    JRESULT rc = jd_prepare(&jd, jpeg_input, pool, pool_sz, f);
    if (rc != JDR_OK) { free(pool); fclose(f); return ESP_ERR_INVALID_RESPONSE; }
    uint8_t scale = 0;
    int w = jd.width, h = jd.height;
    while (scale < 3 && w / 2 >= OS_LCD_W && h / 2 >= OS_LCD_H) { ++scale; w = (w+1)/2; h=(h+1)/2; }
    scaled_w = w; scaled_h = h;
    crop_x = (scaled_w - OS_LCD_W) > 0 ? (scaled_w - OS_LCD_W)/2 : 0;
    crop_y = (scaled_h - OS_LCD_H) > 0 ? (scaled_h - OS_LCD_H)/2 : 0;
    ESP_LOGI(TAG, "JPEG %ux%u scale 1:%u -> %dx%d", jd.width, jd.height, 1u << scale, w, h);
    // Invalidate the marker before replacing the image so an interrupted
    // decode can never make a partial cache look current after reboot.
    unlink(URL_FILE);
    unlink(RGB_FILE);
    rgb_out = fopen(RGB_FILE, "wb+");
    if (!rgb_out) { free(pool); fclose(f); return ESP_FAIL; }
    uint16_t bgline[OS_LCD_W];
    for (int x = 0; x < OS_LCD_W; ++x) bgline[x] = FALLBACK;
    for (int y = 0; y < OS_LCD_H; ++y)
        if (fwrite(bgline, sizeof(uint16_t), OS_LCD_W, rgb_out) != OS_LCD_W) {
            fclose(rgb_out); rgb_out = NULL; free(pool); fclose(f); unlink(RGB_FILE);
            return ESP_FAIL;
        }
    fflush(rgb_out);
    cache_write_failed = false;
    os_display_fill(FALLBACK);
    int64_t t0 = esp_timer_get_time();
    rc = jd_decomp(&jd, jpeg_output, scale);
    int64_t elapsed = esp_timer_get_time() - t0;
    bool close_failed = fclose(rgb_out) != 0;
    rgb_out = NULL;
    fclose(f); free(pool);
    if (rc != JDR_OK || cache_write_failed) {
        unlink(RGB_FILE);
        return cache_write_failed ? ESP_FAIL : ESP_ERR_INVALID_RESPONSE;
    }
    struct stat cache_stat;
    if (close_failed || stat(RGB_FILE, &cache_stat) != 0 ||
        cache_stat.st_size != OS_LCD_W * OS_LCD_H * (int)sizeof(uint16_t)) {
        unlink(RGB_FILE);
        return ESP_FAIL;
    }
    if (!remember_cache_url()) ESP_LOGW(TAG, "could not persist wallpaper cache URL");
    ESP_LOGI(TAG, "JPEG decode/crop %lld ms", elapsed / 1000);
    int64_t render_start = esp_timer_get_time();
    render_cached();
    ESP_LOGI(TAG, "cached wallpaper render %lld ms",
             (esp_timer_get_time() - render_start) / 1000);
    return ESP_OK;
}

static void render_cached(void)
{
    FILE *f = fopen(RGB_FILE, "rb");
    if (!f) return;
    uint16_t row[OS_LCD_W];
    for (int y = 0; y < OS_LCD_H; ++y) {
        if (fread(row, sizeof(uint16_t), OS_LCD_W, f) != OS_LCD_W) break;
        os_display_blit(0, y, OS_LCD_W, 1, row);
    }
    fclose(f);
    ++wallpaper_generation;
}

static void wallpaper_task(void *arg)
{
    wall_config = *(const os_config_t *)arg;
    ESP_LOGI(TAG, "stack high-water task=%s phase=asset-start min-free=%u bytes",
             pcTaskGetName(NULL), (unsigned)uxTaskGetStackHighWaterMark(NULL));
    os_appearance_t appearance;
    struct stat info;
    bool system = is_rgb565_wallpaper(wall_config.wallpaper_url);
    const char *cache_path = system ? SYSTEM_RGB_FILE : RGB_FILE;
    bool cached = stat(cache_path, &info) == 0 &&
        info.st_size == (system ? SYSTEM_RGB_BYTES :
                         OS_LCD_W * OS_LCD_H * (int)sizeof(uint16_t));
    if (cached) {
        if (system) render_system_rgb();
        else render_cached();
        ready = true;
        ESP_LOGI(TAG, "offline-capable cached wallpaper rendered");
    }
refresh_appearance:
    uint32_t wait_logged = 0;
    while (!os_network_connected()) {
        if (++wait_logged == 15)
            ESP_LOGW(TAG, "still waiting for Wi-Fi before appearance/font fetch");
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    ESP_LOGI(TAG, "Wi-Fi ready; checking appearance manifest");
    bool manifest_ok = os_appearance_refresh(&wall_config);
    ESP_LOGI(TAG, "appearance refresh: %s", manifest_ok ? "loaded" : "using current/default");
    ESP_LOGI(TAG, "stack high-water task=%s phase=manifest-finished min-free=%u bytes",
             pcTaskGetName(NULL), (unsigned)uxTaskGetStackHighWaterMark(NULL));
    os_appearance_get(&appearance);
    bool fonts_ok = os_font_prepare(&appearance);
    ESP_LOGI(TAG, "font batch preparation: %s", fonts_ok ? "complete" : "recovery font active");
    ESP_LOGI(TAG, "stack high-water task=%s phase=font-assets-finished min-free=%u bytes",
             pcTaskGetName(NULL), (unsigned)uxTaskGetStackHighWaterMark(NULL));
    if (appearance_refresh_requested) {
        appearance_refresh_requested = false;
        goto refresh_appearance;
    }
    esp_err_t err = ESP_OK;
    bool url_matches = cached_url_matches();
    if (is_rgb565_wallpaper(wall_cfg->wallpaper_url)) {
        struct stat system_info;
        bool system_cached = stat(SYSTEM_RGB_FILE, &system_info) == 0 &&
                             system_info.st_size == SYSTEM_RGB_BYTES;
        ESP_LOGI(TAG, "system RGB cache: URL match=%d file present=%d",
                 url_matches, system_cached);
        if (url_matches && system_cached) {
            if (!cached) render_system_rgb();
            ready = true; task_running = false; vTaskDelete(NULL); return;
        }
        int64_t dl0 = esp_timer_get_time();
        err = download_system_rgb();
        if (err != ESP_OK && last_http_status)
            show_http_error_screen(last_http_status);
        ESP_LOGI(TAG, "RGB565 wallpaper transfer %lld ms (%s)",
                 (esp_timer_get_time() - dl0) / 1000, esp_err_to_name(err));
        ready = err == ESP_OK;
        task_running = false;
        vTaskDelete(NULL);
        return;
    }
    struct stat cache_info;
    bool rgb_cached = stat(RGB_FILE, &cache_info) == 0 &&
        cache_info.st_size == OS_LCD_W * OS_LCD_H * (int)sizeof(uint16_t);
    ESP_LOGI(TAG, "cache check: URL match=%d RGB present=%d",
             url_matches, rgb_cached);
    if (url_matches && rgb_cached) {
        if (!cached) render_cached();
        ready = true; task_running = false; vTaskDelete(NULL); return;
    }
    int64_t dl0 = esp_timer_get_time();
    err = download_jpeg();
    if (err != ESP_OK && last_http_status)
        show_http_error_screen(last_http_status);
    ESP_LOGI(TAG, "download: %lld ms (%s)", (esp_timer_get_time()-dl0)/1000, esp_err_to_name(err));
    if (err == ESP_OK) err = decode_and_cache();
    ready = err == ESP_OK;
    task_running = false;
    vTaskDelete(NULL);
}

void os_wallpaper_start(const os_config_t *cfg)
{
    if (!cfg) return;
    wall_config = *cfg;
    if (task_running) return;
    task_running = true;
    if (xTaskCreate(wallpaper_task, "wallpaper", 12288, &wall_config, 4, NULL) != pdPASS)
        task_running = false;
}

void os_wallpaper_refresh_appearance(const os_config_t *cfg)
{
    if (!cfg) return;
    wall_config = *cfg;
    appearance_refresh_requested = true;
    if (!task_running) os_wallpaper_start(cfg);
}

esp_err_t os_wallpaper_storage_init(void)
{
    const esp_vfs_littlefs_conf_t fs = {
        .base_path = FS, .partition_label = "littlefs",
        // Never destroy user wallpaper/font/manifest caches as an automatic
        // side effect of a firmware update or a transient mount error.
        .format_if_mount_failed = false,
    };
    return esp_vfs_littlefs_register(&fs);
}
