#ifdef ESSPRESSIVE_OS
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_ota_ops.h"
#include "esp_heap_caps.h"
#include <stdlib.h>
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "os_config.h"
#include "os_appearance.h"
#include "os_display.h"
#include "os_font.h"
#include "os_network.h"
#include "os_wallpaper.h"

static const char *TAG = "esspressive";
static void app_worker_task(void *arg);
static const uint16_t MOCHA_BASE = 0x18E5;
static const uint16_t MOCHA_GREEN = 0xA732; /* #a6e3a1 */
static const uint16_t MOCHA_RED = 0xF455; /* #f38ba8 */
static uint16_t home_region[220 * 72];
static os_font_rect_t previous_text_rect[2];
static bool previous_text_rect_valid[2];
static bool previous_wallpaper_ready;
static uint32_t previous_wallpaper_generation;
static char previous_clock[8];
static char previous_date[16];
static int previous_time_valid = -1;
static int previous_wifi = -1;

static const uint8_t digits[12][5] = {
    {0x3E,0x51,0x49,0x45,0x3E}, {0x00,0x42,0x7F,0x40,0x00},
    {0x42,0x61,0x51,0x49,0x46}, {0x21,0x41,0x45,0x4B,0x31},
    {0x18,0x14,0x12,0x7F,0x10}, {0x27,0x45,0x45,0x45,0x39},
    {0x3C,0x4A,0x49,0x49,0x30}, {0x01,0x71,0x09,0x05,0x03},
    {0x36,0x49,0x49,0x49,0x36}, {0x06,0x49,0x49,0x29,0x1E},
    {0x00,0x36,0x36,0x00,0x00}, {0x08,0x08,0x08,0x08,0x08},
};

static const char *install_method_name(os_install_method_t method)
{
    switch (method) {
    case OS_INSTALL_PRECONFIGURED: return "preconfigured";
    case OS_INSTALL_WEBUI: return "webui";
    case OS_INSTALL_SERIAL: return "serial";
    default: return "unknown";
    }
}

static void draw_recovery_buffer(const char *text, const os_appearance_face_t *face,
                                 const os_font_rect_t *bounds, uint16_t *pixels)
{
    int scale = face->size >= 48 ? 5 : 2;
    int total = (int)strlen(text) * 6 * scale - scale;
    int start_x = face->center_x - total / 2;
    int start_y = face->baseline_y - 7 * scale;
    for (const char *p = text; *p; ++p) {
        int idx = (*p >= '0' && *p <= '9') ? *p - '0' : (*p == ':' ? 10 : 11);
        for (int gy = 0; gy < 7; ++gy) {
            for (int gx = 0; gx < 5; ++gx) {
                if (!(digits[idx][gx] & (1 << gy))) continue;
                for (int sy = 0; sy < scale; ++sy) {
                    for (int sx = 0; sx < scale; ++sx) {
                        int x = start_x + gx * scale + sx;
                        int y = start_y + gy * scale + sy;
                        if (x >= bounds->x && x < bounds->x + bounds->w &&
                            y >= bounds->y && y < bounds->y + bounds->h)
                            pixels[(size_t)(y - bounds->y) * bounds->w +
                                   (x - bounds->x)] = face->color;
                    }
                }
            }
        }
        start_x += 6 * scale;
    }
}

static bool render_text_region(const char *text, unsigned face_id,
                               const os_appearance_face_t *face)
{
    os_font_rect_t target;
    bool antialiased = os_font_measure(face_id, face, text, &target);
    if (!antialiased) {
        int scale = face->size >= 48 ? 5 : 2;
        target.w = (int)strlen(text) * 6 * scale - scale;
        target.h = 7 * scale;
        target.x = face->center_x - target.w / 2;
        target.y = face->baseline_y - target.h;
    }
    // Include a one-pixel fringe so faint antialias coverage is restored too.
    --target.x; --target.y; target.w += 2; target.h += 2;
    if (target.x < 0) { target.w += target.x; target.x = 0; }
    if (target.y < 0) { target.h += target.y; target.y = 0; }
    if (target.x + target.w > OS_LCD_W) target.w = OS_LCD_W - target.x;
    if (target.y + target.h > OS_LCD_H) target.h = OS_LCD_H - target.y;
    os_font_rect_t region = target;
    if (previous_text_rect_valid[face_id]) {
        os_font_rect_t old = previous_text_rect[face_id];
        int left = old.x < region.x ? old.x : region.x;
        int top = old.y < region.y ? old.y : region.y;
        int right_old = old.x + old.w, right_new = region.x + region.w;
        int bottom_old = old.y + old.h, bottom_new = region.y + region.h;
        region.x = left; region.y = top;
        region.w = (right_old > right_new ? right_old : right_new) - left;
        region.h = (bottom_old > bottom_new ? bottom_old : bottom_new) - top;
    }
    if (region.w <= 0 || region.h <= 0 || region.w > 220 || region.h > 72)
        return false;
    if (!os_wallpaper_ready() ||
        !os_wallpaper_read_region(region.x, region.y, region.w, region.h, home_region))
        for (int i = 0; i < region.w * region.h; ++i) home_region[i] = MOCHA_BASE;
    if (!os_font_draw_buffer(face_id, face, text, home_region, &region))
        draw_recovery_buffer(text, face, &region, home_region);
    os_display_blit(region.x, region.y, region.w, region.h, home_region);
    previous_text_rect[face_id] = target;
    previous_text_rect_valid[face_id] = true;
    return true;
}

static void render_home(void)
{
    os_appearance_t appearance;
    os_appearance_get(&appearance);
    static os_appearance_t previous_appearance;
    static bool previous_appearance_valid;
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char clock[8], date[16];
    bool valid = tm.tm_year + 1900 >= 2020;
    if (valid) {
        strftime(clock, sizeof(clock), "%H:%M", &tm);
        strftime(date, sizeof(date), "%Y-%m-%d", &tm);
    } else {
        strlcpy(clock, "--:--", sizeof(clock));
        strlcpy(date, "----:--:--", sizeof(date));
    }
    bool wallpaper_ready = os_wallpaper_ready();
    uint32_t wallpaper_generation = os_wallpaper_generation();
    bool wallpaper_changed = wallpaper_ready &&
        (!previous_wallpaper_ready || wallpaper_generation != previous_wallpaper_generation);
    bool time_valid_changed = valid != (previous_time_valid != 0);
    bool fonts_ready = os_font_is_ready(0) && os_font_is_ready(1);
    static bool previous_fonts_ready;
    bool font_change = fonts_ready != previous_fonts_ready;
    bool clock_appearance_changed = !previous_appearance_valid ||
        appearance.clock.size != previous_appearance.clock.size ||
        appearance.clock.color != previous_appearance.clock.color ||
        appearance.clock.center_x != previous_appearance.clock.center_x ||
        appearance.clock.baseline_y != previous_appearance.clock.baseline_y ||
        strcmp(appearance.clock.family, previous_appearance.clock.family) ||
        strcmp(appearance.clock.weight, previous_appearance.clock.weight) ||
        strcmp(appearance.clock.batch_url, previous_appearance.clock.batch_url);
    bool date_appearance_changed = !previous_appearance_valid ||
        appearance.date.size != previous_appearance.date.size ||
        appearance.date.color != previous_appearance.date.color ||
        appearance.date.center_x != previous_appearance.date.center_x ||
        appearance.date.baseline_y != previous_appearance.date.baseline_y ||
        strcmp(appearance.date.family, previous_appearance.date.family) ||
        strcmp(appearance.date.weight, previous_appearance.date.weight) ||
        strcmp(appearance.date.batch_url, previous_appearance.date.batch_url);
    bool clock_changed = !previous_text_rect_valid[0] || wallpaper_changed ||
                         font_change || clock_appearance_changed ||
                         time_valid_changed || strcmp(clock, previous_clock);
    bool date_changed = !previous_text_rect_valid[1] || wallpaper_changed ||
                        font_change || date_appearance_changed ||
                        time_valid_changed || strcmp(date, previous_date);
    if (clock_changed)
        (void)render_text_region(clock, 0, &appearance.clock);
    if (date_changed)
        (void)render_text_region(date, 1, &appearance.date);
    if (clock_changed || date_changed) {
        strlcpy(previous_clock, clock, sizeof(previous_clock));
        strlcpy(previous_date, date, sizeof(previous_date));
        previous_time_valid = valid;
    }
    previous_fonts_ready = fonts_ready;
    previous_appearance = appearance;
    previous_appearance_valid = true;
    previous_wallpaper_ready = wallpaper_ready;
    previous_wallpaper_generation = wallpaper_generation;

    // Compact Wi-Fi strength glyph in the upper-right status area.
    bool connected = os_network_connected();
    if (previous_wifi != (int)connected) {
        uint16_t c = connected ? MOCHA_GREEN : MOCHA_RED;
        os_display_rect(187, 13, 28, 24, MOCHA_BASE);
        for (int i=0; i<4; ++i)
            os_display_rect(190 + 7*i, 29 - i*4, 4, 4 + i*4, c);
        previous_wifi = connected;
    }
}

static void serial_command_task(void *arg)
{
    os_config_t *cfg = arg;
    char line[384];
    char serial_edit_password[OS_EDIT_PASSWORD_MAX] = {0};
    bool serial_authorized = !os_config_edit_password_required();
    printf("\nEsspressive OS serial commands: help | auth <edit-password> | wifi <ssid> <password> | wallpaper <https-url> | manifest <https-url> | status\n");
    while (1) {
        if (!fgets(line, sizeof(line), stdin)) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        line[strcspn(line, "\r\n")] = 0;
        if (!strcmp(line, "help")) {
            printf("auth <edit-password>  authorize serial settings until reboot\n");
            printf("wifi <ssid> <password>  serial provisioning; saves to NVS\n");
            printf("wallpaper <https-url>   change wallpaper source\nstatus\n");
            printf("manifest <https-url>    change appearance/font manifest\n");
            printf("install <preconfigured|webui|serial>  select provisioning method\n");
        } else if (!strncmp(line, "auth ", 5)) {
            serial_authorized = os_config_edit_password_matches(line + 5);
            if (serial_authorized)
                strlcpy(serial_edit_password, line + 5, sizeof(serial_edit_password));
            else serial_edit_password[0] = 0;
            printf("%s\n", serial_authorized ? "Authorized" : "Authorization failed");
        } else if ((!strncmp(line, "wifi ", 5) || !strncmp(line, "wallpaper ", 10) ||
                    !strncmp(line, "manifest ", 9) || !strncmp(line, "install ", 8)) &&
                   !serial_authorized) {
            printf("Authorize first with: auth <edit-password>\n");
        } else if (!strncmp(line, "wifi ", 5)) {
            char *ssid = line + 5;
            char *pass = strchr(ssid, ' ');
            if (!pass) { printf("Usage: wifi <ssid> <password>\n"); continue; }
            *pass++ = 0;
            if (!*ssid || strlen(ssid) >= sizeof(cfg->ssid) ||
                strlen(pass) >= sizeof(cfg->password)) {
                printf("SSID/password length invalid\n"); continue;
            }
            strlcpy(cfg->ssid, ssid, sizeof(cfg->ssid));
            strlcpy(cfg->password, pass, sizeof(cfg->password));
            cfg->install_method = OS_INSTALL_SERIAL;
            os_config_t next = *cfg;
            esp_err_t err = os_network_update(cfg, &next, serial_edit_password);
            printf("Wi-Fi configuration %s\n", err == ESP_OK ? "saved; connecting" : "failed");
        } else if (!strncmp(line, "install ", 8)) {
            os_install_method_t method;
            const char *name = line + 8;
            if (!strcmp(name, "preconfigured")) method = OS_INSTALL_PRECONFIGURED;
            else if (!strcmp(name, "webui")) method = OS_INSTALL_WEBUI;
            else if (!strcmp(name, "serial")) method = OS_INSTALL_SERIAL;
            else { printf("Use preconfigured, webui, or serial\n"); continue; }
            os_config_t next = *cfg;
            next.install_method = method;
            esp_err_t err = os_network_update(cfg, &next, serial_edit_password);
            printf("Installation method %s\n", err == ESP_OK ? "saved" : "failed");
        } else if (!strncmp(line, "wallpaper ", 10)) {
            const char *url = line + 10;
            if (strncmp(url, "https://", 8) || strlen(url) >= sizeof(cfg->wallpaper_url)) {
                printf("Use a valid HTTPS URL (max %u chars)\n", (unsigned)sizeof(cfg->wallpaper_url)-1);
                continue;
            }
            strlcpy(cfg->wallpaper_url, url, sizeof(cfg->wallpaper_url));
            os_config_t next = *cfg;
            esp_err_t err = os_network_update(cfg, &next, serial_edit_password);
            if (err == ESP_OK) {
                printf("Wallpaper URL saved; downloading asynchronously\n");
                os_wallpaper_start(cfg);
            } else printf("Could not save wallpaper URL\n");
        } else if (!strncmp(line, "manifest ", 9)) {
            const char *url = line + 9;
            if (strncmp(url, "https://", 8) ||
                strlen(url) >= sizeof(cfg->appearance_manifest_url)) {
                printf("Use a valid HTTPS manifest URL (max %u chars)\n",
                       (unsigned)sizeof(cfg->appearance_manifest_url) - 1);
                continue;
            }
            strlcpy(cfg->appearance_manifest_url, url,
                    sizeof(cfg->appearance_manifest_url));
            os_config_t next = *cfg;
            esp_err_t err = os_network_update(cfg, &next, serial_edit_password);
            if (err == ESP_OK) {
                os_wallpaper_refresh_appearance(cfg);
                printf("Manifest URL saved; refreshing appearance\n");
            }
            else printf("Could not save manifest URL\n");
        } else if (!strcmp(line, "status")) {
            printf("Wi-Fi: %s; install method: %s; free heap: %u; min heap: %u\n",
                   os_network_connected() ? "connected" : "not connected",
                   install_method_name(cfg->install_method),
                   (unsigned)esp_get_free_heap_size(),
                   (unsigned)esp_get_minimum_free_heap_size());
        } else if (*line) printf("Unknown command. Type help.\n");
    }
}

void app_main(void)
{
    // Filesystem, font cache and UI buffers are initialized in separate tasks;
    // keep the ESP-IDF main task's default stack out of the large UI call path.
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS init failed: %s", esp_err_to_name(err));
        while (1) vTaskDelay(pdMS_TO_TICKS(1000));
    }
    TaskHandle_t app_task = NULL;
    xTaskCreate(app_worker_task, "essos_app", 8192, NULL, 5, &app_task);
    if (app_task) vTaskDelete(NULL);
    ESP_LOGE(TAG, "could not create application worker task");
    for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
}

static void app_worker_task(void *arg)
{
    (void)arg;
    ESP_ERROR_CHECK(os_display_init());
    os_display_fill(MOCHA_BASE);
    os_config_t config = {0};
    esp_err_t config_err = os_config_load(&config);
    if (config_err != ESP_OK)
        ESP_LOGW(TAG, "NVS config read failed (%s); defaults plus WebUI provisioning enabled",
                 esp_err_to_name(config_err));
    else
        ESP_LOGI(TAG, "NVS config loaded: Wi-Fi %s, manifest %s",
                 config.ssid[0] ? "configured" : "not configured",
                 config.appearance_manifest_url[0] ? "configured" : "missing");
    if (os_wallpaper_storage_init() == ESP_OK) {
        esp_err_t import_err = os_config_import_file(&config);
        if (import_err == ESP_OK)
            ESP_LOGI(TAG, "preconfigured installation imported into NVS");
    } else {
        ESP_LOGW(TAG, "LittleFS unavailable; using fallback background");
    }
    os_appearance_init(&config);
    os_font_init();
    os_appearance_t appearance;
    os_appearance_get(&appearance);
    os_font_load_cached(&appearance);
    ESP_LOGI(TAG, "provisioning method: %u", (unsigned)config.install_method);
    ESP_LOGI(TAG, "Esspressive OS v0.0.1 starting (GC9A01 240x240)");
    (void)os_network_start(&config);
    os_wallpaper_start(&config);
    esp_err_t ota_confirm_err = esp_ota_mark_app_valid_cancel_rollback();
    if (ota_confirm_err != ESP_OK && ota_confirm_err != ESP_ERR_NOT_FOUND)
        ESP_LOGW(TAG, "could not confirm healthy OTA image (%s)",
                 esp_err_to_name(ota_confirm_err));
    xTaskCreate(serial_command_task, "serial_cmd", 3072, &config, 3, NULL);
    setenv("TZ", config.timezone[0] ? config.timezone : "UTC0", 1);
    tzset();
    while (1) {
        int64_t ui_start = esp_timer_get_time();
        render_home();
        ESP_LOGI(TAG, "home render=%lld us", esp_timer_get_time() - ui_start);
        ESP_LOGI(TAG, "heap=%u min_heap=%u",
                 (unsigned)esp_get_free_heap_size(),
                 (unsigned)esp_get_minimum_free_heap_size());
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
#endif
