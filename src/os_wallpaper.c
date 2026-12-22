#include "os_wallpaper.h"
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <stdatomic.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_littlefs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "os_display.h"
#include "os_font.h"
#include "os_appearance.h"
#include "os_network.h"
#include "jpeg/tjpgd.h"

#define FS "/littlefs"
#define FACTORY_FILE FS "/factory-wallpaper.rgb565be"
#define PACK_FILE FS "/pack-wallpaper"
#define STAGE_FILE FS "/wallpaper-stage.tmp"
#define SESSION_A FS "/wallpaper-session-a.tmp"
#define SESSION_B FS "/wallpaper-session-b.tmp"
#define MAX_JPEG_BYTES (1536 * 1024)
#define SYSTEM_RGB_BYTES (OS_LCD_W * OS_LCD_H * 2)
#define WALLPAPER_ATTEMPTS 3
#define WALLPAPER_REDIRECTS 5
#define WALLPAPER_URL_CAPACITY 512
#define WALLPAPER_TIMEOUT_MS 10000
#define WALLPAPER_ATTEMPT_US (90LL * 1000000)
#define JPEG_POOL_BYTES 8192u

static const char *TAG = "wallpaper";
static portMUX_TYPE wallpaper_lock = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t asset_fetch_mutex;
static SemaphoreHandle_t pixels_mutex;
static volatile bool ready;
static volatile uint32_t wallpaper_generation;
static const char *active_path;
static size_t active_pixel_offset;
static bool active_big_endian;
static volatile bool active_session;
static volatile bool active_insecure;
static volatile bool session_insecure;
static volatile bool task_running;
static volatile bool wallpaper_refresh_requested;
static volatile bool appearance_task_running;
static volatile bool appearance_refresh_requested;
typedef struct {
    char url[OS_URL_MAX];
    uint8_t big_endian;
} pack_header_t;
static char transfer_url[OS_URL_MAX];
static char pending_session_url[OS_URL_MAX];
static bool transfer_session;
static os_config_t appearance_config;
static FILE *rgb_out;
static uint16_t source_x[OS_LCD_W], source_y[OS_LCD_H];
static int decoded_width, output_x, output_y;
static uint16_t tilebuf[OS_LCD_W * 16];
static bool cache_write_failed;
static atomic_uint allocation_failures, last_failed_size;
static void start_pending_appearance(void);

static void record_allocation_failure(size_t size, uint32_t caps, const char *function)
{
    (void)caps;
    (void)function;
    atomic_store_explicit(&last_failed_size, size, memory_order_relaxed);
    atomic_fetch_add_explicit(&allocation_failures, 1, memory_order_relaxed);
}

static bool redirect_status(int status)
{
    return status == 301 || status == 302 || status == 303 ||
           status == 307 || status == 308;
}

static esp_err_t capture_location(esp_http_client_event_t *event)
{
    if (event->event_id == HTTP_EVENT_ON_HEADER &&
        !strcasecmp(event->header_key, "Location")) {
        char *location = event->user_data;
        if (strlen(event->header_value) >= WALLPAPER_URL_CAPACITY) location[0] = 0;
        else strlcpy(location, event->header_value, WALLPAPER_URL_CAPACITY);
    }
    return ESP_OK;
}

static bool follow_location(char *url, const char *location)
{
    bool allow_http = transfer_session && !strncasecmp(url, "http://", 7);
    if (location[0] == '/' && location[1] != '/') {
        char *authority = strstr(url, "://") + 3;
        size_t prefix = authority - url + strcspn(authority, "/?#");
        if (prefix + strlen(location) >= WALLPAPER_URL_CAPACITY) return false;
        strcpy(url + prefix, location);
    } else {
        strlcpy(url, location, WALLPAPER_URL_CAPACITY);
    }
    return os_config_wallpaper_url_allowed(url, allow_http);
}

static bool is_rgb565_wallpaper(const char *url)
{
    size_t n = strcspn(url, "?#");
    const char *const suffixes[] = {"-rgb565be.bin", ".rgb565be"};
    for (size_t i = 0; i < sizeof(suffixes) / sizeof(suffixes[0]); ++i) {
        size_t length = strlen(suffixes[i]);
        if (n >= length && !memcmp(url + n - length, suffixes[i], length)) return true;
    }
    return false;
}

static FILE *open_staging(bool big_endian)
{
    FILE *f = fopen(STAGE_FILE, "wb");
    if (f && !transfer_session) {
        pack_header_t header = {.big_endian = big_endian};
        strlcpy(header.url, transfer_url, sizeof(header.url));
        if (fwrite(&header, sizeof(header), 1, f) != 1) {
            fclose(f);
            return NULL;
        }
    }
    return f;
}

bool os_wallpaper_ready(void) { return ready; }
uint32_t os_wallpaper_generation(void) { return wallpaper_generation; }
bool os_wallpaper_session_active(void) { return active_session; }

static bool read_pixels(FILE *f, int x, int y, int w, int h, uint16_t *pixels)
{
    if (!f) return false;
    for (int row = 0; row < h; ++row) {
        long offset = active_pixel_offset + ((long)(y + row) * OS_LCD_W + x) * 2;
        uint16_t *dst = pixels + (size_t)row * w;
        if (fseek(f, offset, SEEK_SET) != 0 ||
            fread(dst, sizeof(*dst), w, f) != (size_t)w) return false;
        if (active_big_endian)
            for (int col = 0; col < w; ++col)
                dst[col] = __builtin_bswap16(dst[col]);
    }
    return true;
}

bool os_wallpaper_read_region(int x, int y, int w, int h, uint16_t *pixels)
{
    if (!pixels_mutex || !pixels || x < 0 || y < 0 || w <= 0 || h <= 0 ||
        w > OS_LCD_W - x || h > OS_LCD_H - y) return false;
    xSemaphoreTake(pixels_mutex, portMAX_DELAY);
    FILE *f = active_path ? fopen(active_path, "rb") : NULL;
    bool ok = f && read_pixels(f, x, y, w, h, pixels);
    if (f) fclose(f);
    xSemaphoreGive(pixels_mutex);
    return ok;
}

bool os_wallpaper_draw_background(void)
{
    if (!pixels_mutex) return false;
    xSemaphoreTake(pixels_mutex, portMAX_DELAY);
    FILE *f = ready && active_path ? fopen(active_path, "rb") : NULL;
    bool ok = f != NULL;
    uint16_t row[OS_LCD_W];
    if (ok) {
        for (int y = 0; y < OS_LCD_H; ++y) {
            if (!read_pixels(f, 0, y, OS_LCD_W, 1, row) ||
                os_display_blit(0, y, OS_LCD_W, 1, row) != ESP_OK) {
                ok = false;
                break;
            }
        }
    }
    if (f) fclose(f);
    if (!ok) os_display_fill(0x18e5);
    xSemaphoreGive(pixels_mutex);
    return ok;
}

static bool superseded(void)
{
    return transfer_session && wallpaper_refresh_requested;
}

static bool log_transport_error(esp_http_client_handle_t client, const char *phase,
                                size_t received, int64_t expected, esp_err_t err)
{
    int tls_error = 0, verify_flags = 0;
    int socket_error = esp_http_client_get_errno(client);
    esp_err_t tls_status = esp_http_client_get_and_clear_last_tls_error(
        client, &tls_error, &verify_flags);
    ESP_LOGW(TAG, "wallpaper %s failed: %s, bytes=%u expected=%lld errno=%d "
             "TLS status=0x%x code=%d verify=0x%x heap=%u largest=%u",
             phase, esp_err_to_name(err), (unsigned)received, (long long)expected,
             socket_error, (unsigned)tls_status, tls_error, (unsigned)verify_flags,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    return verify_flags == 0;
}

typedef struct {
    esp_http_client_handle_t client;
    int64_t length;
    int64_t deadline;
    size_t limit;
    size_t received;
    size_t next_progress;
    uint16_t tail;
    esp_err_t error;
    bool retry;
    bool require_eoi;
} wallpaper_stream_t;

static int stream_read(wallpaper_stream_t *stream, void *buffer, size_t size)
{
    if (stream->error != ESP_OK) return 0;
    if (superseded()) {
        stream->error = ESP_ERR_INVALID_STATE;
        return 0;
    }
    if (esp_timer_get_time() >= stream->deadline) {
        stream->error = ESP_ERR_TIMEOUT;
        stream->retry = true;
        return 0;
    }
    if (stream->length > 0 && stream->received == (size_t)stream->length) return 0;
    int n = esp_http_client_read(stream->client, buffer, size);
    if (n < 0 || (n == 0 && !esp_http_client_is_complete_data_received(stream->client))) {
        stream->error = n == -ESP_ERR_HTTP_EAGAIN ? ESP_ERR_TIMEOUT : ESP_ERR_INVALID_RESPONSE;
        stream->retry = true;
        return 0;
    }
    stream->received += n;
    const uint8_t *bytes = buffer;
    if (n == 1) stream->tail = (stream->tail << 8) | bytes[0];
    else if (n >= 2) stream->tail = (bytes[n - 2] << 8) | bytes[n - 1];
    if (stream->received > stream->limit) {
        ESP_LOGE(TAG, "wallpaper exceeded download limit (%u bytes)", (unsigned)stream->limit);
        stream->error = ESP_ERR_INVALID_SIZE;
        return 0;
    }
    if (stream->received >= stream->next_progress) {
        ESP_LOGI(TAG, "wallpaper download progress: %u bytes received", (unsigned)stream->received);
        stream->next_progress = stream->received + 64 * 1024;
    }
    return n;
}

static esp_err_t decode_jpeg(wallpaper_stream_t *stream, void *pool);

static esp_err_t download_rgb(wallpaper_stream_t *stream)
{
    FILE *f = open_staging(true);
    if (!f) {
        ESP_LOGE(TAG, "wallpaper temporary file open failed (errno=%d)", errno);
        return ESP_FAIL;
    }
    uint8_t block[1024];
    int n;
    esp_err_t err = ESP_OK;
    while ((n = stream_read(stream, block, sizeof(block))) > 0) {
        if (fwrite(block, 1, n, f) != (size_t)n) {
            ESP_LOGE(TAG, "wallpaper temporary file write failed (errno=%d)", errno);
            err = ESP_FAIL;
            break;
        }
    }
    if (fclose(f) != 0 && err == ESP_OK) err = ESP_FAIL;
    if (err == ESP_OK && stream->received != SYSTEM_RGB_BYTES) err = ESP_ERR_INVALID_SIZE;
    return err;
}

static esp_err_t download_attempt(bool system, void *pool, bool *retry)
{
    char url[WALLPAPER_URL_CAPACITY], location[WALLPAPER_URL_CAPACITY];
    strlcpy(url, transfer_url, sizeof(url));
    if (!os_config_wallpaper_url_allowed(url, transfer_session)) {
        ESP_LOGW(TAG, "wallpaper URL rejected by transport policy");
        return ESP_ERR_INVALID_ARG;
    }
    size_t limit = system ? SYSTEM_RGB_BYTES : MAX_JPEG_BYTES;
    int64_t deadline = esp_timer_get_time() + WALLPAPER_ATTEMPT_US;
    for (unsigned redirects = 0; !superseded(); ++redirects) {
        location[0] = 0;
        esp_http_client_config_t cfg = {
            .url = url,
            .timeout_ms = WALLPAPER_TIMEOUT_MS,
            .buffer_size = 1024,
            .crt_bundle_attach = esp_crt_bundle_attach,
            .disable_auto_redirect = true,
            .event_handler = capture_location,
            .user_data = location,
        };
        esp_http_client_handle_t client = esp_http_client_init(&cfg);
        if (!client) return ESP_ERR_NO_MEM;
        esp_err_t err = esp_http_client_open(client, 0);
        int64_t length = err == ESP_OK ? esp_http_client_fetch_headers(client) : -1;
        if (length < 0) {
            if (err == ESP_OK)
                err = length == -ESP_ERR_HTTP_EAGAIN ? ESP_ERR_TIMEOUT : ESP_ERR_INVALID_RESPONSE;
            *retry = log_transport_error(client, "connection or headers", 0, -1, err);
            esp_http_client_cleanup(client);
            return err;
        }

        int status = esp_http_client_get_status_code(client);
        if (redirect_status(status)) {
            esp_http_client_cleanup(client);
            if (redirects == WALLPAPER_REDIRECTS) {
                ESP_LOGW(TAG, "wallpaper redirect limit reached");
                return ESP_ERR_HTTP_MAX_REDIRECT;
            }
            if (!follow_location(url, location)) {
                ESP_LOGW(TAG, "wallpaper redirect rejected by transport policy or invalid Location");
                return ESP_ERR_INVALID_RESPONSE;
            }
            ESP_LOGI(TAG, "following wallpaper redirect %u (HTTP %d)", redirects + 1, status);
            continue;
        }
        if (status != 200) {
            ESP_LOGW(TAG, "wallpaper request returned HTTP %d", status);
            *retry = status == 408 || status == 429 ||
                     (status >= 500 && status <= 599 && status != 501);
            err = ESP_ERR_INVALID_RESPONSE;
        } else if (length > (int64_t)limit || (system && length > 0 && length != (int64_t)limit)) {
            ESP_LOGW(TAG, "wallpaper response size rejected: content-length=%lld limit=%u",
                     (long long)length, (unsigned)limit);
            err = ESP_ERR_INVALID_SIZE;
        } else {
            wallpaper_stream_t stream = {
                .client = client, .length = length, .limit = limit,
                .deadline = deadline, .next_progress = 64 * 1024,
            };
            ESP_LOGI(TAG, "wallpaper download started; content-length=%lld", (long long)length);
            esp_err_t output = system ? download_rgb(&stream) : decode_jpeg(&stream, pool);
            if (output == ESP_ERR_NOT_SUPPORTED) {
                esp_http_client_cleanup(client);
                return output;
            }
            // The decoder can finish before the HTTP body ends, particularly
            // when rendering the DC scan of a progressive JPEG.
            if (output == ESP_OK) {
                uint8_t block[1024];
                while (stream_read(&stream, block, sizeof(block)) > 0) {}
                if (stream.error == ESP_OK && stream.require_eoi && stream.tail != 0xffd9) {
                    ESP_LOGW(TAG, "progressive wallpaper does not end with a JPEG EOI marker");
                    output = ESP_ERR_INVALID_RESPONSE;
                } else if (stream.error == ESP_OK) {
                    ESP_LOGI(TAG, "wallpaper download complete: %u bytes", (unsigned)stream.received);
                }
            }
            if (stream.error != ESP_OK) {
                bool retryable = log_transport_error(client, "body transfer", stream.received,
                                                     length, stream.error);
                *retry = stream.retry && retryable;
            }
            err = stream.error == ESP_OK ? output : stream.error;
        }
        esp_http_client_cleanup(client);
        return err;
    }
    return ESP_ERR_INVALID_STATE;
}

static esp_err_t download_wallpaper(bool system)
{
    for (unsigned attempt = 1; attempt <= WALLPAPER_ATTEMPTS; ++attempt) {
        if (unlink(STAGE_FILE) != 0 && errno != ENOENT) {
            ESP_LOGE(TAG, "cannot clear incomplete wallpaper download (errno=%d)", errno);
            return ESP_FAIL;
        }
        ESP_LOGI(TAG, "wallpaper %s transfer attempt %u/%u",
                 strncasecmp(transfer_url, "http://", 7) ? "HTTPS" : "HTTP",
                 attempt, WALLPAPER_ATTEMPTS);
        bool retry = false;
        size_t capacity = 0, used = 0;
        if (esp_littlefs_info("littlefs", &capacity, &used) == ESP_OK)
            ESP_LOGI(TAG, "wallpaper LittleFS: free=%u used=%u capacity=%u; staging RGB565=%u",
                     (unsigned)(capacity - used), (unsigned)used, (unsigned)capacity,
                     (unsigned)SYSTEM_RGB_BYTES);
        unsigned failures_before = atomic_load_explicit(&allocation_failures, memory_order_relaxed);
        // Reserve the contiguous decoder pool before the TLS handshake
        // fragments the heap. RGB565 downloads do not need a decoder.
        void *pool = system ? NULL : heap_caps_malloc(JPEG_POOL_BYTES, MALLOC_CAP_8BIT);
        esp_err_t err;
        if (!system && !pool) {
            ESP_LOGW(TAG, "cannot reserve %u-byte JPEG decode pool", JPEG_POOL_BYTES);
            err = ESP_ERR_NO_MEM;
            retry = true;
        } else {
            err = download_attempt(system, pool, &retry);
        }
        free(pool);
        unsigned failures = atomic_load_explicit(&allocation_failures, memory_order_relaxed)
                          - failures_before;
        ESP_LOG_LEVEL(err == ESP_OK ? ESP_LOG_INFO : ESP_LOG_WARN, TAG,
                      "wallpaper attempt %u: %s, free heap=%u largest=%u "
                      "allocation failures=%u last request=%u",
                      attempt, esp_err_to_name(err),
                      (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
                      (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
                      failures, failures ?
                          atomic_load_explicit(&last_failed_size, memory_order_relaxed) : 0);
        if (err == ESP_OK) return ESP_OK;
        if (unlink(STAGE_FILE) != 0 && errno != ENOENT) {
            ESP_LOGE(TAG, "cannot remove incomplete wallpaper download (errno=%d)", errno);
            return err;
        }
        if (!retry || superseded() || attempt == WALLPAPER_ATTEMPTS)
            return err;
        unsigned delay_ms = 500u << (attempt - 1);
        ESP_LOGW(TAG, "wallpaper retry in %u ms after %s", delay_ms, esp_err_to_name(err));
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
    }
    return ESP_FAIL;
}

static size_t jpeg_input(JDEC *jd, uint8_t *buf, size_t len)
{
    wallpaper_stream_t *stream = jd->device;
    uint8_t discard[256];
    size_t received = 0;
    while (received < len) {
        size_t want = len - received;
        if (!buf && want > sizeof(discard)) want = sizeof(discard);
        int n = stream_read(stream, buf ? buf + received : discard, want);
        if (!n) break;
        received += n;
    }
    return received;
}

static void cover_samples(uint16_t *samples, unsigned count, unsigned extent,
                          unsigned crop, unsigned scale)
{
    unsigned step = 1u << scale;
    unsigned last = (extent >> scale) - 1;
    for (unsigned i = 0; i < count; ++i) {
        // Sample destination pixel centers in original image coordinates.
        // Center the crop before quantizing to the decoder's sample grid.
        unsigned sample = ((extent - crop) * count + (2 * i + 1) * crop) /
                          (2 * count * step);
        samples[i] = sample > last ? last : sample;
    }
}

static int jpeg_output(JDEC *jd, void *bitmap, JRECT *rect)
{
    (void)jd;
    if (output_y == OS_LCD_H || source_y[output_y] > rect->bottom) return 1;
    if (source_y[output_y] < rect->top) return 0;

    const uint16_t *pixels = bitmap;
    int width = rect->right - rect->left + 1;
    int rows = rect->bottom - rect->top + 1;
    if (rows > 16) return 0;
    if (rect->left == 0) output_x = 0;
    while (output_x < OS_LCD_W && source_x[output_x] <= rect->right) {
        int column = source_x[output_x] - rect->left;
        if (column < 0) return 0;
        for (int row = 0; row < rows; ++row)
            tilebuf[row * OS_LCD_W + output_x] = pixels[row * width + column];
        ++output_x;
    }
    // A band holds at most 16 decoded rows, even when upscaling repeats them.
    // TJpgDec floors the scaled width and skips a zero-width trailing MCU.
    if (rect->right + 1 == decoded_width) {
        if (output_x != OS_LCD_W) return 0;
        while (output_y < OS_LCD_H && source_y[output_y] <= rect->bottom) {
            int row = source_y[output_y] - rect->top;
            if (fwrite(tilebuf + row * OS_LCD_W, sizeof(uint16_t), OS_LCD_W,
                       rgb_out) != OS_LCD_W) {
                cache_write_failed = true;
                return 0;
            }
            ++output_y;
        }
    }
    return 1;
}

static esp_err_t decode_jpeg(wallpaper_stream_t *stream, void *pool)
{
    size_t heap_before = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    bool heap_monitoring =
        heap_caps_monitor_local_minimum_free_size_start() == ESP_OK;
    JDEC jd;
    JRESULT rc = jd_prepare(&jd, jpeg_input, pool, JPEG_POOL_BYTES, stream);
    if (rc != JDR_OK) {
        if (heap_monitoring) heap_caps_monitor_local_minimum_free_size_stop();
        if (rc == JDR_PROGRESSIVE) {
            ESP_LOGW(TAG, "unsupported progressive JPEG scan layout; in EspOS Tether, "
                     "choose the image and use Save baseline JPEG");
            return ESP_ERR_NOT_SUPPORTED;
        }
        if (rc == JDR_FMT3) {
            ESP_LOGW(TAG, "unsupported wallpaper image format; in EspOS Tether, "
                     "choose the image and use Save baseline JPEG");
            return ESP_ERR_NOT_SUPPORTED;
        }
        ESP_LOGE(TAG, "JPEG validation failed: decoder prepare code=%d", (int)rc);
        return ESP_ERR_INVALID_RESPONSE;
    }
    uint8_t scale = 0;
    unsigned crop = jd.width < jd.height ? jd.width : jd.height;
    while (scale < 3 && (crop >> (scale + 1)) >= OS_LCD_W) ++scale;
    if (jd.dc_only && scale != 3) {
        if (heap_monitoring) heap_caps_monitor_local_minimum_free_size_stop();
        ESP_LOGW(TAG, "progressive JPEG is too small for 1:8 decoding; in EspOS Tether, "
                 "choose the image and use Save baseline JPEG");
        return ESP_ERR_NOT_SUPPORTED;
    }
    stream->require_eoi = jd.dc_only;
    decoded_width = jd.width >> scale;
    cover_samples(source_x, OS_LCD_W, jd.width, crop, scale);
    cover_samples(source_y, OS_LCD_H, jd.height, crop, scale);
    output_y = 0;
    ESP_LOGI(TAG, "%s JPEG %ux%u scale 1:%u, center crop %ux%u -> %dx%d",
             jd.dc_only ? "Progressive DC" : "Baseline",
             jd.width, jd.height, 1u << scale, crop, crop, OS_LCD_W, OS_LCD_H);
    // Decode into a temporary framebuffer; only publish it after all checks.
    rgb_out = open_staging(false);
    if (!rgb_out) {
        ESP_LOGE(TAG, "wallpaper framebuffer open failed (errno=%d)", errno);
        if (heap_monitoring) heap_caps_monitor_local_minimum_free_size_stop();
        return ESP_FAIL;
    }
    cache_write_failed = false;
    int64_t t0 = esp_timer_get_time();
    rc = jd_decomp(&jd, jpeg_output, scale);
    int64_t elapsed = esp_timer_get_time() - t0;
    bool close_failed = fclose(rgb_out) != 0;
    rgb_out = NULL;
    size_t heap_minimum = heap_monitoring ?
        heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT) : 0;
    size_t heap_after = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    size_t largest_after = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    if (heap_monitoring) heap_caps_monitor_local_minimum_free_size_stop();
    ESP_LOGI(TAG,
             "JPEG heap usage: free-before=%u free-after=%u phase-min=%u "
             "additional-estimated-peak=%u largest-after=%u reserved-pool=%u tile-buffer=%u "
             "framebuffer-file=%u",
             (unsigned)heap_before, (unsigned)heap_after,
             (unsigned)heap_minimum,
             (unsigned)(heap_before > heap_minimum ? heap_before - heap_minimum : 0),
             (unsigned)largest_after, JPEG_POOL_BYTES,
             (unsigned)sizeof(tilebuf), (unsigned)(OS_LCD_W * OS_LCD_H * 2));
    if (rc != JDR_OK || cache_write_failed || output_y != OS_LCD_H) {
        ESP_LOGE(TAG, "JPEG decode failed: decoder code=%d rows=%d cache-write-failed=%d",
                 (int)rc, output_y, cache_write_failed);
        return cache_write_failed ? ESP_FAIL : ESP_ERR_INVALID_RESPONSE;
    }
    if (close_failed) {
        ESP_LOGE(TAG, "wallpaper framebuffer incomplete or close failed");
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "JPEG stream decode/crop %lld ms", elapsed / 1000);
    return ESP_OK;
}

static void show_wallpaper(FILE *file, const char *path, size_t offset,
                           bool big_endian, bool session, bool draw_now)
{
    const char *previous_session = active_session ? active_path : NULL;
    active_path = file ? path : NULL;
    active_pixel_offset = offset;
    active_big_endian = big_endian;
    active_session = session;
    active_insecure = session && !strncasecmp(transfer_url, "http://", 7);
    uint16_t row[OS_LCD_W];
    ready = file != NULL;
    if (ready) {
        for (int y = 0; y < OS_LCD_H; ++y) {
            if (!read_pixels(file, 0, y, OS_LCD_W, 1, row)) {
                ready = false;
                break;
            }
            if (draw_now) os_display_blit(0, y, OS_LCD_W, 1, row);
        }
    }
    if (file) fclose(file);
    if (previous_session && (!active_path || strcmp(previous_session, active_path)))
        unlink(previous_session);
    if (!ready && draw_now) os_display_fill(0x18e5);
    ++wallpaper_generation;
}

static FILE *open_wallpaper(const char *path, pack_header_t *header)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    struct stat info;
    size_t offset = header ? sizeof(*header) : 0;
    if (fstat(fileno(f), &info) == 0 && info.st_size == (off_t)(offset + SYSTEM_RGB_BYTES) &&
        (!header || (fread(header, sizeof(*header), 1, f) == 1 &&
         memchr(header->url, 0, sizeof(header->url)) && header->big_endian <= 1)))
        return f;
    fclose(f);
    return NULL;
}

void os_wallpaper_start(void)
{
    if (!pixels_mutex) return;
    xSemaphoreTake(pixels_mutex, portMAX_DELAY);
    pack_header_t header;
    FILE *f = open_wallpaper(PACK_FILE, &header);
    if (f) {
        show_wallpaper(f, PACK_FILE, sizeof(header), header.big_endian, false, true);
        ESP_LOGI(TAG, "restored asset pack wallpaper from LittleFS");
    } else {
        f = open_wallpaper(FACTORY_FILE, NULL);
        show_wallpaper(f, FACTORY_FILE, 0, true, false, true);
        if (f) ESP_LOGI(TAG, "restored factory wallpaper from LittleFS");
    }
    xSemaphoreGive(pixels_mutex);
}

static esp_err_t activate_wallpaper(void)
{
    bool big_endian = is_rgb565_wallpaper(transfer_url);
    pack_header_t header;
    size_t offset = transfer_session ? 0 : sizeof(header);
    esp_err_t err = download_wallpaper(big_endian);
    if (err != ESP_OK) return err;
    FILE *f = open_wallpaper(STAGE_FILE, transfer_session ? NULL : &header);
    bool valid = f != NULL;
    int close_result = f ? fclose(f) : 0;
    if (!valid || close_result != 0)
        ESP_LOGW(TAG, "stage validation valid=%d close=%d errno=%d",
                 (int)valid, close_result, errno);
    xSemaphoreTake(pixels_mutex, portMAX_DELAY);
    // The VFS disallows unlinking open files. Alternate two scratch paths so
    // the previous session stays readable during a replacement. Neither
    // scratch file contains a URL, and both are removed at boot.
    const char *destination = !transfer_session ? PACK_FILE :
        (active_session && !strcmp(active_path, SESSION_A) ? SESSION_B : SESSION_A);
    if (!valid || superseded() || rename(STAGE_FILE, destination) != 0) {
        xSemaphoreGive(pixels_mutex);
        unlink(STAGE_FILE);
        return ESP_FAIL;
    }
    if (transfer_session || !active_session) {
        f = fopen(destination, "rb");
        // Defer permanent asset-pack repaint to render_home so the wallpaper
        // and its clock/date overlays are refreshed as one ordered redraw.
        show_wallpaper(f, destination, offset, big_endian, transfer_session,
                       transfer_session);
        if (!ready) {
            xSemaphoreGive(pixels_mutex);
            os_wallpaper_start();
            return ESP_FAIL;
        }
    }
    xSemaphoreGive(pixels_mutex);
    ESP_LOGI(TAG, "%s wallpaper activated", transfer_session ? "session" : "asset pack");
    return ESP_OK;
}

static void activate_pack(const char *url)
{
    if (!url[0]) return;
    pack_header_t header;
    FILE *f = open_wallpaper(PACK_FILE, &header);
    bool already_active = f && !strcmp(header.url, url);
    if (f) fclose(f);
    if (!already_active) {
        transfer_session = false;
        strlcpy(transfer_url, url, sizeof(transfer_url));
        esp_err_t err = activate_wallpaper();
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "asset pack wallpaper was not activated: %s", esp_err_to_name(err));
            return;
        }
    }
    if (unlink(FACTORY_FILE) == 0)
        ESP_LOGI(TAG, "factory wallpaper removed after asset pack activation");
    else if (errno != ENOENT)
        ESP_LOGW(TAG, "could not remove factory wallpaper (errno=%d)", errno);
}

static void wallpaper_task(void *arg)
{
    (void)arg;
    for (;;) {
        taskENTER_CRITICAL(&wallpaper_lock);
        if (!wallpaper_refresh_requested) {
            task_running = false;
            taskEXIT_CRITICAL(&wallpaper_lock);
            break;
        }
        char url[OS_URL_MAX];
        strlcpy(url, pending_session_url, sizeof(url));
        session_insecure = !strncasecmp(url, "http://", 7);
        wallpaper_refresh_requested = false;
        taskEXIT_CRITICAL(&wallpaper_lock);
        while (url[0] && !os_network_connected() && !wallpaper_refresh_requested)
            vTaskDelay(pdMS_TO_TICKS(250));
        xSemaphoreTake(asset_fetch_mutex, portMAX_DELAY);
        if (!wallpaper_refresh_requested) {
            if (!url[0]) {
                os_wallpaper_start();
            } else {
                transfer_session = true;
                strlcpy(transfer_url, url, sizeof(transfer_url));
                esp_err_t err = activate_wallpaper();
                ESP_LOGI(TAG, "session wallpaper result: %s", esp_err_to_name(err));
                transfer_url[0] = 0;
            }
        }
        xSemaphoreGive(asset_fetch_mutex);
        session_insecure = false;
    }
    start_pending_appearance();
    vTaskDelete(NULL);
}

static void appearance_task(void *arg)
{
    (void)arg;
    for (;;) {
        taskENTER_CRITICAL(&wallpaper_lock);
        appearance_refresh_requested = false;
        os_config_t config = appearance_config;
        taskEXIT_CRITICAL(&wallpaper_lock);
        while (!os_network_connected())
            vTaskDelay(pdMS_TO_TICKS(1000));
        ESP_LOGI(TAG, "checking appearance manifest independently of wallpaper");
        xSemaphoreTake(asset_fetch_mutex, portMAX_DELAY);
        bool refreshed = os_appearance_refresh(&config);
        ESP_LOGI(TAG, "appearance refresh: %s",
                 refreshed ? "loaded" : "retaining last working appearance");
        os_appearance_t appearance;
        os_appearance_get(&appearance);
        bool fonts_ok = os_font_prepare(&appearance);
        if (refreshed && fonts_ok) activate_pack(appearance.wallpaper_url);
        xSemaphoreGive(asset_fetch_mutex);
        ESP_LOGI(TAG, "font batch preparation: %s",
                 fonts_ok ? "complete" : "recovery font active");
        ESP_LOGI(TAG, "stack high-water task=%s phase=appearance-finished min-free=%u bytes",
                 pcTaskGetName(NULL), (unsigned)uxTaskGetStackHighWaterMark(NULL));
        taskENTER_CRITICAL(&wallpaper_lock);
        bool again = appearance_refresh_requested;
        if (!again) appearance_task_running = false;
        taskEXIT_CRITICAL(&wallpaper_lock);
        if (!again) break;
    }
    vTaskDelete(NULL);
}

static void start_pending_appearance(void)
{
    // Avoid reserving both worker stacks during the initial wallpaper fetch.
    taskENTER_CRITICAL(&wallpaper_lock);
    bool start = !task_running && !appearance_task_running && appearance_refresh_requested;
    if (start) appearance_task_running = true;
    taskEXIT_CRITICAL(&wallpaper_lock);
    if (start && xTaskCreate(appearance_task, "appearance", 12288, NULL, 4, NULL) != pdPASS) {
        taskENTER_CRITICAL(&wallpaper_lock);
        appearance_task_running = false;
        taskEXIT_CRITICAL(&wallpaper_lock);
        ESP_LOGW(TAG, "could not start appearance refresh task");
    }
}

bool os_wallpaper_set_session(const char *url, bool allow_http)
{
    if (!asset_fetch_mutex || (url && (strlen(url) >= OS_URL_MAX ||
        !os_config_wallpaper_url_allowed(url, allow_http)))) return false;
    taskENTER_CRITICAL(&wallpaper_lock);
    bool running = task_running;
    strlcpy(pending_session_url, url ? url : "", sizeof(pending_session_url));
    wallpaper_refresh_requested = true;
    task_running = true;
    taskEXIT_CRITICAL(&wallpaper_lock);
    if (!running &&
        xTaskCreate(wallpaper_task, "wallpaper", 12288, NULL, 4, NULL) != pdPASS) {
        taskENTER_CRITICAL(&wallpaper_lock);
        task_running = false;
        taskEXIT_CRITICAL(&wallpaper_lock);
        return false;
    }
    return true;
}

void os_wallpaper_disable_session_http(void)
{
    if (active_insecure || session_insecure ||
        (wallpaper_refresh_requested && !strncasecmp(pending_session_url, "http://", 7)))
        (void)os_wallpaper_set_session(NULL, false);
}

void os_wallpaper_refresh_appearance(const os_config_t *cfg)
{
    if (!cfg) return;
    taskENTER_CRITICAL(&wallpaper_lock);
    appearance_config = *cfg;
    appearance_refresh_requested = true;
    taskEXIT_CRITICAL(&wallpaper_lock);
    start_pending_appearance();
}

esp_err_t os_wallpaper_storage_init(void)
{
    if (!asset_fetch_mutex) {
        asset_fetch_mutex = xSemaphoreCreateMutex();
        if (!asset_fetch_mutex) return ESP_ERR_NO_MEM;
    }
    if (!pixels_mutex) {
        pixels_mutex = xSemaphoreCreateMutex();
        if (!pixels_mutex) return ESP_ERR_NO_MEM;
    }
    const esp_vfs_littlefs_conf_t fs = {
        .base_path = FS, .partition_label = "littlefs",
        // Never destroy user wallpaper/font/manifest caches as an automatic
        // side effect of a firmware update or a transient mount error.
        .format_if_mount_failed = false,
    };
    esp_err_t err = esp_vfs_littlefs_register(&fs);
    if (err == ESP_OK) {
        if (heap_caps_register_failed_alloc_callback(record_allocation_failure) != ESP_OK)
            ESP_LOGW(TAG, "wallpaper allocation failure counter unavailable");
        const char *const staging[] = {
            STAGE_FILE, SESSION_A, SESSION_B, FS "/wallpaper.jpg", FS "/wallpaper.jpg.tmp",
            FS "/wallpaper.rgb565", FS "/wallpaper.rgb565.tmp",
            FS "/system-wallpaper.rgb565be", FS "/system-wallpaper.rgb565be.tmp",
            FS "/wallpaper.url", FS "/wallpaper.url.tmp", FS "/wallpaper.sha256",
            FS "/wallpaper.sha256.tmp", FS "/wallpaper-cover.sha256", FS "/wallpaper-cover.sha256.tmp",
        };
        for (size_t i = 0; i < sizeof(staging) / sizeof(staging[0]); ++i) {
            if (unlink(staging[i]) != 0 && errno != ENOENT)
                ESP_LOGW(TAG, "cannot clear wallpaper staging file %s (errno=%d)", staging[i], errno);
        }
    }
    return err;
}
