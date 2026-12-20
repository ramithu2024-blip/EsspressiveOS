#include "os_font.h"

#include <stdio.h>
#include <limits.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "os_display.h"
#include "os_asset_hash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define FONT_MAX_BATCH_BYTES (24 * 1024)
#define FONT_HEADER_BYTES 12
#define FONT_RECORD_BYTES 11
#define FONT_GLYPHS 12
#define FONT_MAX_CACHE_BYTES (1536 * 1024)

static const char *TAG = "font";
static const char *font_paths[2] = {"/littlefs/font-clock.bmf", "/littlefs/font-date.bmf"};
static uint8_t font_blob[FONT_MAX_BATCH_BYTES];
static SemaphoreHandle_t font_mutex;
static unsigned active_face = 2;
static uint32_t cache_limit = 128 * 1024;
static uint32_t access_clock;
static uint32_t last_access[2];
static bool face_ready[2];
static uint8_t active_size;
static char active_url[OS_APPEARANCE_URL];

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)p[0] | (uint16_t)p[1] << 8;
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint32_t crc32(const uint8_t *p, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    while (len--) {
        crc ^= *p++;
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static int glyph_index(uint16_t codepoint)
{
    static const char glyphs[FONT_GLYPHS + 1] = "0123456789:-";
    for (int i = 0; i < FONT_GLYPHS; ++i)
        if ((uint8_t)glyphs[i] == codepoint) return i;
    return -1;
}

static uint32_t crc32_update(uint32_t crc, const uint8_t *p, size_t len)
{
    while (len--) {
        crc ^= *p++;
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return crc;
}

static bool valid_batch(const uint8_t *data, size_t len, uint8_t size)
{
    if (len < FONT_HEADER_BYTES + FONT_GLYPHS * FONT_RECORD_BYTES ||
        len > FONT_MAX_BATCH_BYTES || memcmp(data, "BMF1", 4) ||
        data[4] != 1 || data[5] != FONT_GLYPHS || le16(data + 6) != size ||
        le32(data + 8) != crc32(data + FONT_HEADER_BYTES, len - FONT_HEADER_BYTES))
        return false;
    const size_t table_end = FONT_HEADER_BYTES + FONT_GLYPHS * FONT_RECORD_BYTES;
    uint16_t seen = 0;
    for (size_t i = 0; i < FONT_GLYPHS; ++i) {
        const uint8_t *r = data + FONT_HEADER_BYTES + i * FONT_RECORD_BYTES;
        size_t offset = le16(r + 7), bytes = le16(r + 9);
        size_t pixels = (size_t)r[2] * r[3];
        int index = glyph_index(le16(r));
        if (!r[2] || !r[3] || offset < table_end || offset > len ||
            bytes > len - offset || bytes != (pixels + 1) / 2 ||
            index < 0 || (seen & (1u << index)))
            return false;
        seen |= 1u << index;
    }
    return seen == ((1u << FONT_GLYPHS) - 1);
}

static bool read_cache_url(unsigned id, const char *url)
{
    char path[48], old[OS_APPEARANCE_URL] = {0};
    snprintf(path, sizeof(path), "%s.url", font_paths[id]);
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    size_t n = fread(old, 1, sizeof(old) - 1, f);
    fclose(f);
    if (n != strlen(url) || memcmp(old, url, n)) return false;
    char hash_path[56], expected[65] = {0}, actual[65];
    snprintf(hash_path, sizeof(hash_path), "%s.sha256", font_paths[id]);
    f = fopen(hash_path, "rb");
    if (!f) return true; /* retain pre-digest cache entries */
    bool valid = fread(expected, 1, 64, f) == 64 && fgetc(f) == EOF;
    fclose(f);
    return valid && os_asset_content_id(font_paths[id], actual, sizeof(actual)) &&
           !memcmp(expected, actual, 64);
}

static bool load_batch_locked(unsigned id, const os_appearance_face_t *face)
{
    if (active_face == id && active_size == face->size &&
        !strcmp(active_url, face->batch_url)) {
        last_access[id] = ++access_clock;
        return true;
    }
    FILE *f = fopen(font_paths[id], "rb");
    if (!f) return false;
    size_t n = fread(font_blob, 1, sizeof(font_blob), f);
    bool too_large = fgetc(f) != EOF;
    fclose(f);
    if (too_large || !valid_batch(font_blob, n, face->size)) return false;
    active_face = id;
    active_size = face->size;
    strlcpy(active_url, face->batch_url, sizeof(active_url));
    last_access[id] = ++access_clock;
    return true;
}

static bool load_batch(unsigned id, const os_appearance_face_t *face)
{
    if (!font_mutex) return false;
    xSemaphoreTake(font_mutex, portMAX_DELAY);
    bool ok = load_batch_locked(id, face);
    xSemaphoreGive(font_mutex);
    return ok;
}

bool os_font_is_ready(unsigned face_id) { return face_id < 2 && face_ready[face_id]; }

static size_t cache_usage(void)
{
    size_t total = 0;
    for (unsigned i = 0; i < 2; ++i) {
        struct stat st;
        if (stat(font_paths[i], &st) == 0 && st.st_size > 0)
            total += (size_t)st.st_size;
    }
    return total;
}

static void evict_lru(unsigned except)
{
    unsigned victim = last_access[0] <= last_access[1] ? 0 : 1;
    if (victim == except) victim = 1 - victim;
    if (active_face == victim) active_face = 2;
    unlink(font_paths[victim]);
    char path[48];
    snprintf(path, sizeof(path), "%s.url", font_paths[victim]);
    unlink(path);
    ESP_LOGI(TAG, "evicted %s font batch to respect LittleFS cache limit",
             victim == 0 ? "clock" : "date");
}

static bool validate_batch_file(const char *path, uint8_t size, size_t len)
{
    if (len < FONT_HEADER_BYTES + FONT_GLYPHS * FONT_RECORD_BYTES ||
        len > FONT_MAX_BATCH_BYTES) return false;
    uint8_t table[FONT_HEADER_BYTES + FONT_GLYPHS * FONT_RECORD_BYTES];
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    bool ok = fread(table, 1, sizeof(table), f) == sizeof(table);
    fclose(f);
    if (!ok || memcmp(table, "BMF1", 4) || table[4] != 1 ||
        table[5] != FONT_GLYPHS || le16(table + 6) != size) return false;
    uint16_t seen = 0;
    for (size_t i = 0; i < FONT_GLYPHS; ++i) {
        const uint8_t *r = table + FONT_HEADER_BYTES + i * FONT_RECORD_BYTES;
        size_t offset = le16(r + 7), bytes = le16(r + 9);
        size_t pixels = (size_t)r[2] * r[3];
        int index = glyph_index(le16(r));
        if (!r[2] || !r[3] || offset < sizeof(table) || offset > len ||
            bytes > len - offset || bytes != (pixels + 1) / 2 ||
            index < 0 || (seen & (1u << index))) return false;
        seen |= 1u << index;
    }
    if (seen != ((1u << FONT_GLYPHS) - 1)) return false;
    uint32_t crc = 0xFFFFFFFFu;
    uint8_t block[512];
    f = fopen(path, "rb");
    if (!f) return false;
    if (fseek(f, FONT_HEADER_BYTES, SEEK_SET) != 0) { fclose(f); return false; }
    size_t left = len - FONT_HEADER_BYTES;
    while (left) {
        size_t n = left > sizeof(block) ? sizeof(block) : left;
        if (fread(block, 1, n, f) != n) { fclose(f); return false; }
        crc = crc32_update(crc, block, n);
        left -= n;
    }
    fclose(f);
    return ~crc == le32(table + 8);
}

static bool fetch_batch(unsigned id, const os_appearance_face_t *face)
{
    esp_http_client_config_t cfg = {
        .url = face->batch_url,
        .timeout_ms = 20000,
        .buffer_size = 512,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return false;
    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        esp_http_client_cleanup(client);
        return false;
    }
    int64_t length = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status < 200 || status >= 300 || length <= 0 ||
        length > FONT_MAX_BATCH_BYTES || (size_t)length > cache_limit) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return false;
    }

    const char *temp = id == 0 ? "/littlefs/font-clock.bmf.tmp" :
                                 "/littlefs/font-date.bmf.tmp";
    FILE *f = fopen(temp, "wb");
    if (!f) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return false;
    }
    size_t total = 0;
    while (total < FONT_MAX_BATCH_BYTES) {
        uint8_t block[512];
        int n = esp_http_client_read(client, (char *)block, sizeof(block));
        if (n < 0) { err = ESP_FAIL; break; }
        if (!n) break;
        if (total + (size_t)n > (size_t)length ||
            total + (size_t)n > FONT_MAX_BATCH_BYTES ||
            fwrite(block, 1, n, f) != (size_t)n) {
            err = ESP_ERR_INVALID_SIZE;
            break;
        }
        total += (size_t)n;
    }
    if (fclose(f) != 0) err = ESP_FAIL;
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    if (err != ESP_OK || total != (size_t)length ||
        !validate_batch_file(temp, face->size, total)) {
        unlink(temp);
        ESP_LOGW(TAG, "font batch %u failed validation; keeping cached/recovery font", id);
        return false;
    }

    size_t used = cache_usage();
    struct stat old_target;
    if (stat(font_paths[id], &old_target) == 0 && old_target.st_size > 0)
        used -= (size_t)old_target.st_size;
    if (used + total > cache_limit) {
        evict_lru(id);
        used = cache_usage();
        if (stat(font_paths[id], &old_target) == 0 && old_target.st_size > 0)
            used -= (size_t)old_target.st_size;
    }
    if (used + total > cache_limit) {
        unlink(temp);
        ESP_LOGW(TAG, "font cache limit %u cannot fit required batch", (unsigned)cache_limit);
        return false;
    }

    char url_path[48];
    snprintf(url_path, sizeof(url_path), "%s.url", font_paths[id]);
    char url_temp[52];
    snprintf(url_temp, sizeof(url_temp), "%s.tmp", url_path);
    FILE *u = fopen(url_temp, "wb");
    bool ok = u && fwrite(face->batch_url, 1, strlen(face->batch_url), u) ==
                         strlen(face->batch_url);
    if (u && fclose(u) != 0) ok = false;
    if (!ok || rename(temp, font_paths[id]) != 0 ||
        rename(url_temp, url_path) != 0) {
        unlink(temp);
        unlink(url_temp);
        return false;
    }
    char digest[65], digest_path[56], digest_temp[60];
    snprintf(digest_path, sizeof(digest_path), "%s.sha256", font_paths[id]);
    snprintf(digest_temp, sizeof(digest_temp), "%s.tmp", digest_path);
    FILE *digest_file = NULL;
    if (!os_asset_content_id(font_paths[id], digest, sizeof(digest)) ||
        !(digest_file = fopen(digest_temp, "wb")) ||
        fwrite(digest, 1, 64, digest_file) != 64) {
        if (digest_file) fclose(digest_file);
        unlink(digest_temp);
        return false;
    }
    if (fclose(digest_file) != 0 || rename(digest_temp, digest_path) != 0) {
        unlink(digest_temp);
        return false;
    }
    active_face = 2;
    ESP_LOGI(TAG, "cached %s font batch (%u bytes)",
             id == 0 ? "clock" : "date", (unsigned)total);
    return true;
}

static bool ensure_batch(unsigned id, const os_appearance_face_t *face)
{
    if (read_cache_url(id, face->batch_url)) {
        if (load_batch(id, face)) return true;
        unlink(font_paths[id]);
        char url_path[48];
        snprintf(url_path, sizeof(url_path), "%s.url", font_paths[id]);
        unlink(url_path);
    }
    bool fetched = fetch_batch(id, face);
    if (!fetched)
        ESP_LOGW(TAG, "%s batch fetch failed", id == 0 ? "clock" : "date");
    return fetched && load_batch(id, face);
}

void os_font_init(void)
{
    active_face = 2;
    face_ready[0] = face_ready[1] = false;
    if (!font_mutex) font_mutex = xSemaphoreCreateMutex();
}

void os_font_load_cached(const os_appearance_t *appearance)
{
    if (!appearance) return;
    cache_limit = appearance->font_cache_limit_bytes;
    const os_appearance_face_t *faces[2] = {&appearance->clock, &appearance->date};
    for (unsigned i = 0; i < 2; ++i)
        if (read_cache_url(i, faces[i]->batch_url) && load_batch(i, faces[i]))
            face_ready[i] = true;
}

bool os_font_prepare(const os_appearance_t *appearance)
{
    if (!appearance) return false;
    cache_limit = appearance->font_cache_limit_bytes;
    if (cache_limit > FONT_MAX_CACHE_BYTES) cache_limit = FONT_MAX_CACHE_BYTES;
    bool clock_ok = ensure_batch(0, &appearance->clock);
    face_ready[0] = clock_ok;
    bool date_ok = ensure_batch(1, &appearance->date);
    face_ready[1] = date_ok;
    ESP_LOGI(TAG, "font batches available: clock=%d date=%d cache=%u/%u",
             clock_ok, date_ok, (unsigned)cache_usage(), (unsigned)cache_limit);
    return clock_ok && date_ok;
}

static uint8_t glyph_codepoint(const uint8_t *r)
{
    return (uint8_t)(le16(r) & 0xff);
}

static const uint8_t *find_codepoint(uint8_t codepoint)
{
    const uint8_t *records = font_blob + FONT_HEADER_BYTES;
    for (size_t i = 0; i < FONT_GLYPHS; ++i) {
        const uint8_t *r = records + i * FONT_RECORD_BYTES;
        if (glyph_codepoint(r) == codepoint) return r;
    }
    return NULL;
}

static bool text_extents(const os_appearance_face_t *face, const char *text,
                         os_font_rect_t *bounds)
{
    if (!text || !*text || !bounds) return false;
    int advance = 0;
    int left = INT32_MAX, right = INT32_MIN, top = INT32_MAX, bottom = INT32_MIN;
    for (const unsigned char *p = (const unsigned char *)text; *p; ++p) {
        const uint8_t *r = find_codepoint(*p);
        if (!r) return false;
        int gx = advance + (int8_t)r[4];
        int gy = (int8_t)r[5];
        int gr = gx + r[2], gb = gy + r[3];
        if (gx < left) left = gx;
        if (gr > right) right = gr;
        if (gy < top) top = gy;
        if (gb > bottom) bottom = gb;
        advance += r[6];
    }
    bounds->x = face->center_x - advance / 2 + left;
    bounds->y = face->baseline_y + top;
    bounds->w = right - left;
    bounds->h = bottom - top;
    return bounds->w > 0 && bounds->h > 0;
}

bool os_font_measure(unsigned face_id, const os_appearance_face_t *face,
                     const char *text, os_font_rect_t *bounds)
{
    if (face_id > 1 || !face || !font_mutex) return false;
    xSemaphoreTake(font_mutex, portMAX_DELAY);
    bool ok = load_batch_locked(face_id, face) && text_extents(face, text, bounds);
    xSemaphoreGive(font_mutex);
    return ok;
}

static uint8_t alpha_at(const uint8_t *bitmap, size_t index)
{
    uint8_t byte = bitmap[index >> 1];
    return (index & 1) ? (byte & 0x0f) : (byte >> 4);
}

static uint16_t blend_rgb565(uint16_t background, uint16_t foreground, uint8_t alpha)
{
    if (alpha >= 15) return foreground;
    unsigned br = (background >> 11) & 31, bg = (background >> 5) & 63, bb = background & 31;
    unsigned fr = (foreground >> 11) & 31, fg = (foreground >> 5) & 63, fb = foreground & 31;
    unsigned inv = 15 - alpha;
    unsigned r = (fr * alpha + br * inv + 7) / 15;
    unsigned g = (fg * alpha + bg * inv + 7) / 15;
    unsigned b = (fb * alpha + bb * inv + 7) / 15;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

bool os_font_draw_buffer(unsigned face_id, const os_appearance_face_t *face,
                         const char *text, uint16_t *pixels,
                         const os_font_rect_t *bounds)
{
    if (!face || !pixels || !bounds || face_id > 1 || !font_mutex) return false;
    xSemaphoreTake(font_mutex, portMAX_DELAY);
    if (!load_batch_locked(face_id, face)) {
        xSemaphoreGive(font_mutex);
        return false;
    }
    os_font_rect_t measured;
    if (!text_extents(face, text, &measured)) {
        xSemaphoreGive(font_mutex);
        return false;
    }
    int total_advance = 0;
    for (const unsigned char *p = (const unsigned char *)text; *p; ++p)
        total_advance += find_codepoint(*p)[6];
    int pen_x = face->center_x - total_advance / 2;
    for (const unsigned char *p = (const unsigned char *)text; *p; ++p) {
        const uint8_t *r = find_codepoint(*p);
        int gx = pen_x + (int8_t)r[4], gy = face->baseline_y + (int8_t)r[5];
        size_t bitmap_offset = le16(r + 7);
        const uint8_t *bitmap = font_blob + bitmap_offset;
        for (unsigned y = 0; y < r[3]; ++y) {
            for (unsigned x = 0; x < r[2]; ++x) {
                uint8_t alpha = alpha_at(bitmap, (size_t)y * r[2] + x);
                int px = gx + x, py = gy + y;
                if (!alpha || px < bounds->x || px >= bounds->x + bounds->w ||
                    py < bounds->y || py >= bounds->y + bounds->h) continue;
                size_t index = (size_t)(py - bounds->y) * bounds->w + px - bounds->x;
                pixels[index] = blend_rgb565(pixels[index], face->color, alpha);
            }
        }
        pen_x += r[6];
    }
    xSemaphoreGive(font_mutex);
    return true;
}
