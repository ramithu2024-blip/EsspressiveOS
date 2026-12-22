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
#include "os_wallpaper.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define FONT_MAX_BATCH_BYTES (24 * 1024)
#define FONT_HEADER_BYTES 12
#define FONT_RECORD_BYTES 11
#define FONT_GLYPHS 12
#define FONT_MAX_GLYPHS 255
#define FONT_MAX_CACHE_BYTES (1024 * 1024)

static const char *TAG = "font";
static const char *font_paths[3] = {
    "/littlefs/font-clock.bmf", "/littlefs/font-date.bmf",
    "/littlefs/font-meridiem.bmf",
};
static uint8_t font_blob[FONT_MAX_BATCH_BYTES];
static SemaphoreHandle_t font_mutex;
static unsigned active_face = 3;
static uint32_t cache_limit = 128 * 1024;
static uint32_t access_clock;
static uint32_t last_access[3];
static bool face_ready[3];
static uint8_t active_size;
static char active_url[OS_APPEARANCE_URL];
#define ICON_RAM_MAX_BYTES 4096
static uint8_t transient_icon[ICON_RAM_MAX_BYTES];
static size_t transient_icon_len;
static char transient_icon_name[OS_APPEARANCE_ICON_NAME];
static char transient_icon_url[OS_APPEARANCE_URL];
static uint16_t icon_pixels[64 * 64];
static bool valid_batch(const uint8_t *data, size_t len, uint8_t size);
static uint8_t alpha_at(const uint8_t *bitmap, size_t index);
static uint16_t blend_rgb565(uint16_t background, uint16_t foreground,
                             uint8_t alpha);
static size_t cache_usage(void);

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)p[0] | (uint16_t)p[1] << 8;
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static size_t batch_record_size(const uint8_t *data)
{
    return data[4] == 1 ? 11 : data[4] == 2 ? 13 : 0;
}

static uint32_t record_codepoint(const uint8_t *r, uint8_t version)
{
    return version == 1 ? le16(r) : le32(r);
}

static size_t record_field_base(uint8_t version)
{
    return version == 1 ? 2 : 4;
}

static size_t record_offset(const uint8_t *r, uint8_t version)
{
    return le16(r + record_field_base(version) + 5);
}

static size_t record_bytes(const uint8_t *r, uint8_t version)
{
    return le16(r + record_field_base(version) + 7);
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

static bool persistent_icon_name(const char *name)
{
    return name && (!strcmp(name, "nf-md-wifi_sync") ||
                    !strcmp(name, "nf-md-wifi") ||
                    !strcmp(name, "nf-md-wifi_lock") ||
                    !strcmp(name, "nf-md-wifi_lock_open") ||
                    !strcmp(name, "nf-md-wifi_alert") ||
                    !strcmp(name, "nf-md-wifi_cog") ||
                    !strcmp(name, "nf-md-connection"));
}

static bool icon_path(const os_appearance_icon_t *icon, char *path, size_t cap)
{
    if (!icon || !persistent_icon_name(icon->name)) return false;
    int n = snprintf(path, cap, "/littlefs/icon-%s.bmf",
                     icon->name + (strncmp(icon->name, "nf-md-", 6) ? 0 : 6));
    return n > 0 && (size_t)n < cap;
}

static bool fetch_icon(const os_appearance_icon_t *icon, uint8_t *dst,
                       size_t capacity, size_t *received)
{
    esp_http_client_config_t cfg = {
        .url = icon->batch_url,
        .timeout_ms = 20000,
        .buffer_size = 512,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return false;
    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "icon download %s failed to connect (%s)",
                 icon->name, esp_err_to_name(err));
        esp_http_client_cleanup(client);
        return false;
    }
    int64_t length = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status < 200 || status >= 300 || length <= 0 ||
        (uint64_t)length > capacity) {
        ESP_LOGW(TAG, "icon download %s rejected HTTP %d length=%lld",
                 icon->name, status, (long long)length);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return false;
    }
    size_t total = 0;
    while (total < (size_t)length) {
        int n = esp_http_client_read(client, (char *)dst + total,
                                     (int)((size_t)length - total));
        if (n <= 0) {
            err = ESP_FAIL;
            break;
        }
        total += (size_t)n;
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    if (err != ESP_OK || total != (size_t)length ||
        !valid_batch(dst, total, icon->size) || dst[5] != 1 ||
        record_codepoint(dst + FONT_HEADER_BYTES, dst[4]) != icon->codepoint) {
        ESP_LOGW(TAG, "icon download %s has invalid BMF data (bytes=%u expected U+%05lX)",
                 icon->name, (unsigned)total, (unsigned long)icon->codepoint);
        return false;
    }
    const uint8_t *record = dst + FONT_HEADER_BYTES;
    size_t base = record_field_base(dst[4]);
    size_t bitmap_offset = record_offset(record, dst[4]);
    size_t bitmap_bytes = record_bytes(record, dst[4]);
    bool visible = false;
    for (size_t i = 0; i < bitmap_bytes; ++i)
        if (dst[bitmap_offset + i]) { visible = true; break; }
    if (!visible) {
        ESP_LOGW(TAG, "icon download %s is a blank glyph (U+%05lX)",
                 icon->name, (unsigned long)icon->codepoint);
        return false;
    }
    ESP_LOGI(TAG, "downloaded icon glyph %s U+%05lX (%u bytes, %ux%u)",
             icon->name, (unsigned long)icon->codepoint, (unsigned)total,
             record[base], record[base + 1]);
    *received = total;
    return true;
}

static bool cached_icon_matches(const os_appearance_icon_t *icon,
                                const char *path)
{
    char url_path[64], old[OS_APPEARANCE_URL] = {0};
    if (snprintf(url_path, sizeof(url_path), "%s.url", path) >= (int)sizeof(url_path))
        return false;
    FILE *f = fopen(url_path, "rb");
    if (!f) return false;
    size_t n = fread(old, 1, sizeof(old) - 1, f);
    fclose(f);
    if (n != strlen(icon->batch_url) || memcmp(old, icon->batch_url, n)) return false;
    f = fopen(path, "rb");
    if (!f) return false;
    size_t got = fread(font_blob, 1, sizeof(font_blob), f);
    bool too_large = fgetc(f) != EOF;
    fclose(f);
    if (too_large || !valid_batch(font_blob, got, icon->size) ||
        font_blob[5] != 1 ||
        record_codepoint(font_blob + FONT_HEADER_BYTES, font_blob[4]) !=
            icon->codepoint) return false;
    const uint8_t *record = font_blob + FONT_HEADER_BYTES;
    size_t bytes = record_bytes(record, font_blob[4]);
    size_t offset = record_offset(record, font_blob[4]);
    for (size_t i = 0; i < bytes; ++i)
        if (font_blob[offset + i]) return true;
    return false;
}

static bool prepare_persistent_icon(const os_appearance_icon_t *icon)
{
    char path[64], temp[72], url_path[72], url_temp[80];
    if (!icon_path(icon, path, sizeof(path))) return false;
    if (cached_icon_matches(icon, path)) {
        ESP_LOGI(TAG, "verified cached icon glyph %s U+%05lX",
                 icon->name, (unsigned long)icon->codepoint);
        return true;
    }
    if (snprintf(temp, sizeof(temp), "%s.tmp", path) >= (int)sizeof(temp) ||
        snprintf(url_path, sizeof(url_path), "%s.url", path) >= (int)sizeof(url_path) ||
        snprintf(url_temp, sizeof(url_temp), "%s.tmp", url_path) >= (int)sizeof(url_temp))
        return false;
    size_t bytes = 0;
    if (!fetch_icon(icon, font_blob, sizeof(font_blob), &bytes)) return false;
    struct stat old;
    size_t used = cache_usage();
    if (stat(path, &old) == 0 && old.st_size > 0) used -= (size_t)old.st_size;
    if (used + bytes > cache_limit) {
        ESP_LOGW(TAG, "cache limit prevents persistent icon %s", icon->name);
        return false;
    }
    FILE *f = fopen(temp, "wb");
    if (!f) return false;
    bool ok = fwrite(font_blob, 1, bytes, f) == bytes;
    if (fclose(f) != 0) ok = false;
    if (!ok) {
        unlink(temp);
        return false;
    }
    f = fopen(url_temp, "wb");
    ok = f && fwrite(icon->batch_url, 1, strlen(icon->batch_url), f) ==
              strlen(icon->batch_url);
    if (f && fclose(f) != 0) ok = false;
    if (!ok || rename(temp, path) != 0 || rename(url_temp, url_path) != 0) {
        unlink(temp);
        unlink(url_temp);
        return false;
    }
    ESP_LOGI(TAG, "persisted essential icon glyph %s (%u bytes)",
             icon->name, (unsigned)bytes);
    return true;
}

static bool valid_batch(const uint8_t *data, size_t len, uint8_t size)
{
    if (len < FONT_HEADER_BYTES + FONT_RECORD_BYTES ||
        len > FONT_MAX_BATCH_BYTES ||
        (data[4] == 1 ? memcmp(data, "BMF1", 4) :
         data[4] == 2 ? memcmp(data, "BMF2", 4) : true) ||
        (data[4] != 1 && data[4] != 2) || !data[5] || le16(data + 6) != size ||
        le32(data + 8) != crc32(data + FONT_HEADER_BYTES, len - FONT_HEADER_BYTES))
        return false;
    const size_t count = data[5];
    const size_t record_size = batch_record_size(data);
    const size_t table_end = FONT_HEADER_BYTES + count * record_size;
    if (table_end > len) return false;
    uint32_t seen[FONT_MAX_GLYPHS];
    for (size_t i = 0; i < count; ++i) {
        const uint8_t *r = data + FONT_HEADER_BYTES + i * record_size;
        size_t base = record_field_base(data[4]);
        size_t offset = record_offset(r, data[4]), bytes = record_bytes(r, data[4]);
        size_t pixels = (size_t)r[base] * r[base + 1];
        uint32_t codepoint = record_codepoint(r, data[4]);
        if (codepoint > 0x10ffff ||
            (codepoint >= 0xd800 && codepoint <= 0xdfff) ||
            !r[base] || !r[base + 1] || offset < table_end || offset > len ||
            bytes > len - offset || bytes != (pixels + 1) / 2)
            return false;
        for (size_t j = 0; j < i; ++j)
            if (seen[j] == codepoint) return false;
        seen[i] = codepoint;
    }
    return true;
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

bool os_font_is_ready(unsigned face_id) { return face_id < 3 && face_ready[face_id]; }
bool os_font_meridiem_ready(void) { return face_ready[2]; }

static size_t cache_usage(void)
{
    size_t total = 0;
    for (unsigned i = 0; i < 3; ++i) {
        struct stat st;
        if (stat(font_paths[i], &st) == 0 && st.st_size > 0)
            total += (size_t)st.st_size;
    }
    static const char *icons[] = {
        "/littlefs/icon-wifi.bmf",
        "/littlefs/icon-wifi_lock.bmf",
        "/littlefs/icon-wifi_lock_open.bmf",
        "/littlefs/icon-wifi_sync.bmf",
        "/littlefs/icon-wifi_alert.bmf",
        "/littlefs/icon-wifi_cog.bmf",
        "/littlefs/icon-connection.bmf",
    };
    for (size_t i = 0; i < sizeof(icons) / sizeof(icons[0]); ++i) {
        struct stat st;
        if (stat(icons[i], &st) == 0 && st.st_size > 0)
            total += (size_t)st.st_size;
    }
    return total;
}

static void evict_lru(unsigned except)
{
    unsigned victim = 0;
    for (unsigned i = 1; i < 3; ++i)
        if (i != except && last_access[i] < last_access[victim]) victim = i;
    if (victim == except) victim = (except + 1) % 3;
    if (active_face == victim) active_face = 3;
    unlink(font_paths[victim]);
    char path[48];
    snprintf(path, sizeof(path), "%s.url", font_paths[victim]);
    unlink(path);
    ESP_LOGI(TAG, "evicted %s font batch to respect LittleFS cache limit",
             victim == 0 ? "clock" : victim == 1 ? "date" : "meridiem");
}

static bool validate_batch_file(const char *path, uint8_t size, size_t len)
{
    if (len < FONT_HEADER_BYTES + FONT_RECORD_BYTES ||
        len > FONT_MAX_BATCH_BYTES) return false;
    uint8_t table[FONT_HEADER_BYTES + FONT_MAX_GLYPHS * 13];
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    bool ok = fread(table, 1, FONT_HEADER_BYTES, f) == FONT_HEADER_BYTES;
    if (!ok || (memcmp(table, "BMF1", 4) && memcmp(table, "BMF2", 4)) ||
        !batch_record_size(table) || table[4] != (table[3] == '2' ? 2 : 1) ||
        !table[5] || le16(table + 6) != size) {
        fclose(f);
        return false;
    }
    size_t rec_size = batch_record_size(table);
    size_t count = table[5];
    size_t table_bytes = FONT_HEADER_BYTES + count * rec_size;
    if (table_bytes > len ||
        fread(table + FONT_HEADER_BYTES, 1, table_bytes - FONT_HEADER_BYTES, f) !=
        table_bytes - FONT_HEADER_BYTES) {
        fclose(f);
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        const uint8_t *r = table + FONT_HEADER_BYTES + i * rec_size;
        size_t base = record_field_base(table[4]);
        size_t offset = record_offset(r, table[4]);
        size_t bytes = record_bytes(r, table[4]);
        size_t pixels = (size_t)r[base] * r[base + 1];
        uint32_t cp = record_codepoint(r, table[4]);
        if (!r[base] || !r[base + 1] || offset < table_bytes ||
            offset > len || bytes > len - offset ||
            bytes != (pixels + 1) / 2) {
            fclose(f);
            return false;
        }
        for (size_t j = 0; j < i; ++j) {
            const uint8_t *previous = table + FONT_HEADER_BYTES + j * rec_size;
            if (record_codepoint(previous, table[4]) == cp) {
                fclose(f);
                return false;
            }
        }
    }
    if (fseek(f, FONT_HEADER_BYTES, SEEK_SET) != 0) {
        fclose(f);
        return false;
    }
    uint32_t crc = 0xffffffffu;
    uint8_t block[512];
    size_t left = len - FONT_HEADER_BYTES;
    while (left) {
        size_t n = left > sizeof(block) ? sizeof(block) : left;
        if (fread(block, 1, n, f) != n) {
            fclose(f);
            return false;
        }
        for (size_t i = 0; i < n; ++i) {
            crc ^= block[i];
            for (int bit = 0; bit < 8; ++bit)
                crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
        }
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

    char temp[48];
    snprintf(temp, sizeof(temp), "%s.tmp", font_paths[id]);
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
    active_face = 3;
    ESP_LOGI(TAG, "cached %s font batch (%u bytes)",
             id == 0 ? "clock" : id == 1 ? "date" : "meridiem", (unsigned)total);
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
        ESP_LOGW(TAG, "%s batch fetch failed",
                 id == 0 ? "clock" : id == 1 ? "date" : "meridiem");
    return fetched && load_batch(id, face);
}

void os_font_init(void)
{
    active_face = 3;
    memset(face_ready, 0, sizeof(face_ready));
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
    os_appearance_face_t meridiem = appearance->clock;
    meridiem.size = appearance->meridiem.size;
    strlcpy(meridiem.batch_url, appearance->meridiem.batch_url,
            sizeof(meridiem.batch_url));
    if (meridiem.batch_url[0] &&
        read_cache_url(2, meridiem.batch_url) && load_batch(2, &meridiem))
        face_ready[2] = true;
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
    os_appearance_face_t meridiem = appearance->clock;
    meridiem.size = appearance->meridiem.size;
    strlcpy(meridiem.batch_url, appearance->meridiem.batch_url,
            sizeof(meridiem.batch_url));
    bool meridiem_ok = !meridiem.batch_url[0] || ensure_batch(2, &meridiem);
    face_ready[2] = meridiem_ok && meridiem.batch_url[0];
    for (size_t i = 0; i < os_appearance_icon_count(); ++i) {
        os_appearance_icon_t icon;
        if (os_appearance_icon_at(i, &icon) &&
            persistent_icon_name(icon.name)) {
            xSemaphoreTake(font_mutex, portMAX_DELAY);
            bool icon_ok = prepare_persistent_icon(&icon);
            xSemaphoreGive(font_mutex);
            if (!icon_ok)
                ESP_LOGW(TAG, "essential icon %s unavailable; retaining embedded indicator",
                         icon.name);
        }
    }
    ESP_LOGI(TAG, "font batches available: clock=%d date=%d cache=%u/%u",
             clock_ok, date_ok, (unsigned)cache_usage(), (unsigned)cache_limit);
    return clock_ok && date_ok && meridiem_ok;
}

bool os_font_icon_prepare(const os_appearance_icon_t *icon)
{
    if (!icon || !font_mutex) return false;
    xSemaphoreTake(font_mutex, portMAX_DELAY);
    bool ok;
    if (persistent_icon_name(icon->name)) {
        ok = prepare_persistent_icon(icon);
    } else if (!strcmp(transient_icon_name, icon->name) &&
               !strcmp(transient_icon_url, icon->batch_url) &&
               transient_icon_len) {
        ok = true;
    } else {
        size_t bytes = 0;
        ok = fetch_icon(icon, transient_icon, sizeof(transient_icon), &bytes);
        if (ok) {
            transient_icon_len = bytes;
            strlcpy(transient_icon_name, icon->name, sizeof(transient_icon_name));
            strlcpy(transient_icon_url, icon->batch_url, sizeof(transient_icon_url));
        }
    }
    xSemaphoreGive(font_mutex);
    return ok;
}

void os_font_icon_release(const os_appearance_icon_t *icon)
{
    if (!icon || persistent_icon_name(icon->name)) return;
    if (!font_mutex) return;
    xSemaphoreTake(font_mutex, portMAX_DELAY);
    if (!strcmp(transient_icon_name, icon->name)) {
        memset(transient_icon, 0, transient_icon_len);
        transient_icon_len = 0;
        transient_icon_name[0] = transient_icon_url[0] = 0;
    }
    xSemaphoreGive(font_mutex);
}

bool os_font_icon_draw(const os_appearance_icon_t *icon, int center_x,
                       int center_y, uint16_t color)
{
    if (!icon || !font_mutex) return false;
    xSemaphoreTake(font_mutex, portMAX_DELAY);
    size_t length = 0;
    bool ok = false;
    if (persistent_icon_name(icon->name)) {
        char path[64];
        FILE *f = icon_path(icon, path, sizeof(path)) &&
                  cached_icon_matches(icon, path) ? fopen(path, "rb") : NULL;
        if (f) {
            length = fread(font_blob, 1, sizeof(font_blob), f);
            bool too_large = fgetc(f) != EOF;
            fclose(f);
            ok = !too_large && valid_batch(font_blob, length, icon->size) &&
                 font_blob[5] == 1 &&
                 record_codepoint(font_blob + FONT_HEADER_BYTES,
                                  font_blob[4]) == icon->codepoint;
        }
    } else if (!strcmp(transient_icon_name, icon->name) &&
               !strcmp(transient_icon_url, icon->batch_url) && transient_icon_len) {
        memcpy(font_blob, transient_icon, transient_icon_len);
        length = transient_icon_len;
        ok = valid_batch(font_blob, length, icon->size) &&
             font_blob[5] == 1 &&
             record_codepoint(font_blob + FONT_HEADER_BYTES,
                              font_blob[4]) == icon->codepoint;
    }
    const uint8_t *r = ok ? font_blob + FONT_HEADER_BYTES : NULL;
    if (!r) {
        xSemaphoreGive(font_mutex);
        return false;
    }
    size_t base = r ? record_field_base(font_blob[4]) : 0;
    int width = r ? r[base] : 0, height = r ? r[base + 1] : 0;
    // Icon API coordinates are bitmap centers, not font baselines. Bearings
    // are retained in BMF for diagnostics but must not shift the visible box.
    int gx = center_x - width / 2;
    int gy = center_y - height / 2;
    if (record_codepoint(r, font_blob[4]) != icon->codepoint ||
        width > 64 || height > 64 ||
        gx < 0 || gy < 0 || gx + width > OS_LCD_W || gy + height > OS_LCD_H) {
        xSemaphoreGive(font_mutex);
        return false;
    }
    ESP_LOGI(TAG, "icon draw %s U+%05lX bitmap=%dx%d bearing=(%d,%d) "
             "rect=(%d,%d)-(%d,%d)",
             icon->name, (unsigned long)icon->codepoint, width, height,
             (int8_t)r[base + 2], (int8_t)r[base + 3],
             gx, gy, gx + width - 1, gy + height - 1);
    if (!os_wallpaper_ready() ||
        !os_wallpaper_read_region(gx, gy, width, height, icon_pixels))
        for (int i = 0; i < width * height; ++i) icon_pixels[i] = 0x18E5;
    const uint8_t *bitmap = font_blob + record_offset(r, font_blob[4]);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            uint8_t alpha = alpha_at(bitmap, (size_t)y * width + x);
            if (alpha)
                icon_pixels[y * width + x] =
                    blend_rgb565(icon_pixels[y * width + x], color, alpha);
        }
    esp_err_t draw_err = os_display_blit(gx, gy, width, height, icon_pixels);
    xSemaphoreGive(font_mutex);
    if (draw_err != ESP_OK)
        ESP_LOGW(TAG, "icon draw %s U+%05lX SPI transfer failed (%s)",
                 icon->name, (unsigned long)icon->codepoint,
                 esp_err_to_name(draw_err));
    return draw_err == ESP_OK;
}

#ifdef ESSOS_DEV_DIAGNOSTICS
bool os_font_icon_draw_probe(const os_appearance_icon_t *icon, int pixel_height,
                             uint16_t color, uint16_t background)
{
    if (!icon || !font_mutex || pixel_height <= 0 || pixel_height > 64)
        return false;
    xSemaphoreTake(font_mutex, portMAX_DELAY);
    char path[64];
    FILE *f = persistent_icon_name(icon->name) &&
              icon_path(icon, path, sizeof(path)) &&
              cached_icon_matches(icon, path) ? fopen(path, "rb") : NULL;
    size_t length = 0;
    bool ok = false;
    if (f) {
        length = fread(font_blob, 1, sizeof(font_blob), f);
        bool too_large = fgetc(f) != EOF;
        fclose(f);
        ok = !too_large && valid_batch(font_blob, length, icon->size) &&
             font_blob[5] == 1 &&
             record_codepoint(font_blob + FONT_HEADER_BYTES, font_blob[4]) ==
                 icon->codepoint;
    } else if (!persistent_icon_name(icon->name) &&
               !strcmp(transient_icon_name, icon->name) &&
               !strcmp(transient_icon_url, icon->batch_url) &&
               transient_icon_len) {
        memcpy(font_blob, transient_icon, transient_icon_len);
        length = transient_icon_len;
        ok = valid_batch(font_blob, length, icon->size) &&
             font_blob[5] == 1 &&
             record_codepoint(font_blob + FONT_HEADER_BYTES, font_blob[4]) ==
                 icon->codepoint;
    }
    const uint8_t *r = ok ? font_blob + FONT_HEADER_BYTES : NULL;
    if (!r) {
        xSemaphoreGive(font_mutex);
        return false;
    }
    size_t base = record_field_base(font_blob[4]);
    int source_w = r[base], source_h = r[base + 1];
    if (source_w <= 0 || source_h <= 0) {
        xSemaphoreGive(font_mutex);
        return false;
    }
    int width = (source_w * pixel_height + source_h / 2) / source_h;
    if (width <= 0 || width > 64) {
        xSemaphoreGive(font_mutex);
        return false;
    }
    const uint8_t *bitmap = font_blob + record_offset(r, font_blob[4]);
    for (int y = 0; y < pixel_height; ++y) {
        int sy = y * source_h / pixel_height;
        for (int x = 0; x < width; ++x) {
            int sx = x * source_w / width;
            uint8_t alpha = alpha_at(bitmap, (size_t)sy * source_w + sx);
            icon_pixels[y * width + x] = blend_rgb565(background, color, alpha);
        }
    }
    FILE *ppm = fopen("/littlefs/icon-probe.ppm", "wb");
    if (ppm) {
        bool saved = fprintf(ppm, "P6\n%d %d\n255\n", width, pixel_height) > 0;
        for (int i = 0; saved && i < width * pixel_height; ++i) {
            uint16_t px = icon_pixels[i];
            uint8_t rgb[3] = {
                (uint8_t)((((px >> 11) & 31) * 255 + 15) / 31),
                (uint8_t)((((px >> 5) & 63) * 255 + 31) / 63),
                (uint8_t)(((px & 31) * 255 + 15) / 31),
            };
            saved = fwrite(rgb, 1, sizeof(rgb), ppm) == sizeof(rgb);
        }
        if (fclose(ppm) != 0) saved = false;
        ESP_LOGI(TAG, "icon probe composited buffer export %s",
                 saved ? "/littlefs/icon-probe.ppm" : "failed");
    } else {
        ESP_LOGW(TAG, "icon probe composited buffer export unavailable");
    }
    int gx = (OS_LCD_W - width) / 2;
    int gy = (OS_LCD_H - pixel_height) / 2;
    ESP_LOGI(TAG, "icon probe %s U+%05lX source=%dx%d bearing=(%d,%d) "
             "render=%dx%d at=(%d,%d), alpha=4-bit RGB565",
             icon->name, (unsigned long)icon->codepoint, source_w, source_h,
             (int8_t)r[base + 2], (int8_t)r[base + 3],
             width, pixel_height, gx, gy);
    os_display_fill(background);
    esp_err_t err = os_display_blit(gx, gy, width, pixel_height, icon_pixels);
    xSemaphoreGive(font_mutex);
    if (err != ESP_OK)
        ESP_LOGW(TAG, "icon probe display failed (%s)", esp_err_to_name(err));
    return err == ESP_OK;
}
#endif

static uint32_t glyph_codepoint(const uint8_t *r)
{
    return record_codepoint(r, font_blob[4]);
}

static const uint8_t *find_codepoint(uint32_t codepoint)
{
    const uint8_t *records = font_blob + FONT_HEADER_BYTES;
    size_t record_size = batch_record_size(font_blob);
    for (size_t i = 0; i < font_blob[5]; ++i) {
        const uint8_t *r = records + i * record_size;
        if (glyph_codepoint(r) == codepoint) return r;
    }
    return NULL;
}

static bool decode_next(const unsigned char **cursor, uint32_t *codepoint)
{
    const unsigned char *p = *cursor;
    uint32_t value;
    if (*p < 0x80) value = *p++;
    else if ((*p & 0xe0) == 0xc0 && p[1] && (p[1] & 0xc0) == 0x80) {
        value = ((uint32_t)(p[0] & 0x1f) << 6) | (p[1] & 0x3f);
        p += 2;
        if (value < 0x80) return false;
    } else if ((*p & 0xf0) == 0xe0 &&
               p[1] && p[2] && (p[1] & 0xc0) == 0x80 &&
               (p[2] & 0xc0) == 0x80) {
        value = ((uint32_t)(p[0] & 0x0f) << 12) |
                ((uint32_t)(p[1] & 0x3f) << 6) | (p[2] & 0x3f);
        p += 3;
        if (value < 0x800 || (value >= 0xd800 && value <= 0xdfff)) return false;
    } else if ((*p & 0xf8) == 0xf0 &&
               p[1] && p[2] && p[3] && (p[1] & 0xc0) == 0x80 &&
               (p[2] & 0xc0) == 0x80 &&
               (p[3] & 0xc0) == 0x80) {
        value = ((uint32_t)(p[0] & 0x07) << 18) |
                ((uint32_t)(p[1] & 0x3f) << 12) |
                ((uint32_t)(p[2] & 0x3f) << 6) | (p[3] & 0x3f);
        p += 4;
        if (value < 0x10000 || value > 0x10ffff) return false;
    } else return false;
    *cursor = p;
    *codepoint = value;
    return true;
}

static uint8_t alpha_at(const uint8_t *bitmap, size_t index);

static bool text_extents(const char *text, os_font_rect_t *bounds)
{
    if (!text || !*text || !bounds) return false;
    int advance = 0;
    int left = INT32_MAX, right = INT32_MIN, top = INT32_MAX, bottom = INT32_MIN;
    const unsigned char *p = (const unsigned char *)text;
    while (*p) {
        uint32_t cp;
        if (!decode_next(&p, &cp)) return false;
        const uint8_t *r = find_codepoint(cp);
        if (!r) return false;
        size_t base = record_field_base(font_blob[4]);
        int gx = advance + (int8_t)r[base + 2];
        int gy = (int8_t)r[base + 3];
        const uint8_t *bitmap = font_blob + record_offset(r, font_blob[4]);
        for (int y = 0; y < r[base + 1]; ++y) {
            for (int x = 0; x < r[base]; ++x) {
                if (!alpha_at(bitmap, (size_t)y * r[base] + x)) continue;
                if (gx + x < left) left = gx + x;
                if (gx + x + 1 > right) right = gx + x + 1;
                if (gy + y < top) top = gy + y;
                if (gy + y + 1 > bottom) bottom = gy + y + 1;
            }
        }
        advance += r[base + 4];
    }
    if (right <= left || bottom <= top) return false;
    *bounds = (os_font_rect_t){left, top, right - left, bottom - top};
    return true;
}

bool os_font_measure(unsigned face_id, const os_appearance_face_t *face,
                     const char *text, os_text_layout_t *layout)
{
    if (face_id > 2 || !face || !font_mutex) return false;
    xSemaphoreTake(font_mutex, portMAX_DELAY);
    os_font_rect_t ink;
    bool ok = load_batch_locked(face_id, face) && text_extents(text, &ink);
    xSemaphoreGive(font_mutex);
    return ok && os_text_layout(&ink, face->center_x, face->baseline_y, false, layout);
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
                         const os_font_rect_t *bounds, const os_text_layout_t *layout)
{
    if (!face || !pixels || !bounds || face_id > 2 || !font_mutex) return false;
    xSemaphoreTake(font_mutex, portMAX_DELAY);
    if (!load_batch_locked(face_id, face)) {
        xSemaphoreGive(font_mutex);
        return false;
    }
    int pen = 0;
    const unsigned char *p = (const unsigned char *)text;
    while (*p) {
        uint32_t cp;
        if (!decode_next(&p, &cp)) {
            xSemaphoreGive(font_mutex);
            return false;
        }
        const uint8_t *r = find_codepoint(cp);
        if (!r) {
            xSemaphoreGive(font_mutex);
            return false;
        }
        size_t base = record_field_base(font_blob[4]);
        int gx = pen + (int8_t)r[base + 2];
        int gy = face->baseline_y + (int8_t)r[base + 3];
        gy -= face->baseline_y;
        int left = layout->origin_x + os_text_scale(gx, layout->scale);
        int top = layout->origin_y + os_text_scale(gy, layout->scale);
        int right = layout->origin_x + os_text_scale(gx + r[base], layout->scale);
        int bottom = layout->origin_y + os_text_scale(gy + r[base + 1], layout->scale);
        const uint8_t *bitmap = font_blob + record_offset(r, font_blob[4]);
        int x0 = left > bounds->x ? left : bounds->x;
        int y0 = top > bounds->y ? top : bounds->y;
        int x1 = right < bounds->x + bounds->w ? right : bounds->x + bounds->w;
        int y1 = bottom < bounds->y + bounds->h ? bottom : bounds->y + bounds->h;
        if (x1 > x0 && y1 > y0) {
            for (int y = y0; y < y1; ++y) {
                int sy = (y - top) * r[base + 1] / (bottom - top);
                for (int x = x0; x < x1; ++x) {
                    int sx = (x - left) * r[base] / (right - left);
                    uint8_t alpha = alpha_at(bitmap, (size_t)sy * r[base] + sx);
                    size_t index = (size_t)(y - bounds->y) * bounds->w + x - bounds->x;
                    if (alpha) pixels[index] = blend_rgb565(pixels[index], face->color, alpha);
                }
            }
        }
        pen += r[base + 4];
    }
    xSemaphoreGive(font_mutex);
    return true;
}
