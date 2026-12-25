#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_event.h"
#include "esp_littlefs.h"
#include "esp_netif.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_err.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "os_display.h"
#include "os_ota.h"
#include "setup_state.h"

#define TOUCH_SDA GPIO_NUM_4
#define TOUCH_SCL GPIO_NUM_5
#define TOUCH_INT GPIO_NUM_0
#define TOUCH_RST GPIO_NUM_1
#define TOUCH_ADDR 0x15
#define OTA_CONNECTED BIT0
#define OTA_CONNECT_FAILED BIT1
#define SETUP_SSID_MAX 32
#define SETUP_PASSWORD_MAX 64
#define SETUP_MANIFEST_MAX 384

typedef struct {
    char brand[32];
    char welcome[72];
} setup_branding_t;

static const char *TAG = "espos_setup";
static setup_screen_t screen = SETUP_SCREEN_WELCOME;
static setup_branding_t branding = {
    .brand = "EspOS",
    .welcome = "Thanks for installing EspOS!",
};
static char device_id[18];
static bool touch_ready;
static bool touch_latched;
static uint8_t touch_chip_id;
static int64_t last_touch_us;
static uint16_t frame[OS_LCD_W * OS_LCD_H];
static QueueHandle_t input_queue;
static i2c_master_dev_handle_t touch_device;
static char install_ssid[SETUP_SSID_MAX + 1];
static char install_password[SETUP_PASSWORD_MAX + 1];
static char runtime_manifest[SETUP_MANIFEST_MAX];
static char install_status[80] = "WAITING FOR INSTALL COMMAND";
static EventGroupHandle_t ota_events;
static bool ota_wifi_started;

static void canvas_rect(int x, int y, int w, int h, uint16_t color)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > OS_LCD_W) w = OS_LCD_W - x;
    if (y + h > OS_LCD_H) h = OS_LCD_H - y;
    if (w <= 0 || h <= 0) return;
    for (int row = y; row < y + h; ++row)
        for (int col = x; col < x + w; ++col)
            frame[row * OS_LCD_W + col] = color;
}

// Compact 5x7 uppercase font. Lowercase manufacturer text is rendered uppercase
// so the offline setup UI has no asset or font-download dependency.
static const uint8_t font[][5] = {
    [0] = {0,0,0,0,0},
    ['A'-32] = {0x7e,0x11,0x11,0x11,0x7e},
    ['B'-32] = {0x7f,0x49,0x49,0x49,0x36},
    ['C'-32] = {0x3e,0x41,0x41,0x41,0x22},
    ['D'-32] = {0x7f,0x41,0x41,0x22,0x1c},
    ['E'-32] = {0x7f,0x49,0x49,0x49,0x41},
    ['F'-32] = {0x7f,0x09,0x09,0x09,0x01},
    ['G'-32] = {0x3e,0x41,0x49,0x49,0x7a},
    ['H'-32] = {0x7f,0x08,0x08,0x08,0x7f},
    ['I'-32] = {0x41,0x41,0x7f,0x41,0x41},
    ['J'-32] = {0x20,0x40,0x41,0x3f,0x01},
    ['K'-32] = {0x7f,0x08,0x14,0x22,0x41},
    ['L'-32] = {0x7f,0x40,0x40,0x40,0x40},
    ['M'-32] = {0x7f,0x02,0x0c,0x02,0x7f},
    ['N'-32] = {0x7f,0x04,0x08,0x10,0x7f},
    ['O'-32] = {0x3e,0x41,0x41,0x41,0x3e},
    ['P'-32] = {0x7f,0x09,0x09,0x09,0x06},
    ['Q'-32] = {0x3e,0x41,0x51,0x21,0x5e},
    ['R'-32] = {0x7f,0x09,0x19,0x29,0x46},
    ['S'-32] = {0x46,0x49,0x49,0x49,0x31},
    ['T'-32] = {0x01,0x01,0x7f,0x01,0x01},
    ['U'-32] = {0x3f,0x40,0x40,0x40,0x3f},
    ['V'-32] = {0x1f,0x20,0x40,0x20,0x1f},
    ['W'-32] = {0x3f,0x40,0x38,0x40,0x3f},
    ['X'-32] = {0x63,0x14,0x08,0x14,0x63},
    ['Y'-32] = {0x07,0x08,0x70,0x08,0x07},
    ['Z'-32] = {0x61,0x51,0x49,0x45,0x43},
    ['0'-32] = {0x3e,0x51,0x49,0x45,0x3e},
    ['1'-32] = {0x00,0x42,0x7f,0x40,0x00},
    ['2'-32] = {0x42,0x61,0x51,0x49,0x46},
    ['3'-32] = {0x21,0x41,0x45,0x4b,0x31},
    ['4'-32] = {0x18,0x14,0x12,0x7f,0x10},
    ['5'-32] = {0x27,0x45,0x45,0x45,0x39},
    ['6'-32] = {0x3c,0x4a,0x49,0x49,0x30},
    ['7'-32] = {0x01,0x71,0x09,0x05,0x03},
    ['8'-32] = {0x36,0x49,0x49,0x49,0x36},
    ['9'-32] = {0x06,0x49,0x49,0x29,0x1e},
    ['!'-32] = {0x00,0x00,0x5f,0x00,0x00},
    ['?'-32] = {0x02,0x01,0x51,0x09,0x06},
    ['.'-32] = {0x00,0x60,0x60,0x00,0x00},
    [':'-32] = {0x00,0x36,0x36,0x00,0x00},
    ['/'-32] = {0x20,0x10,0x08,0x04,0x02},
    ['-'-32] = {0x08,0x08,0x08,0x08,0x08},
};

static void draw_char(int x, int y, char ch, uint16_t color, int scale)
{
    ch = (char)toupper((unsigned char)ch);
    if ((unsigned char)ch < 32 || (unsigned char)ch > 126) ch = '?';
    const uint8_t *columns = font[(unsigned char)ch - 32];
    for (int col = 0; col < 5; ++col)
        for (int row = 0; row < 7; ++row)
            if (columns[col] & (1u << row))
                canvas_rect(x + col * scale, y + row * scale,
                            scale, scale, color);
}

static void draw_text(int x, int y, const char *text, uint16_t color, int scale)
{
    for (; *text && x < OS_LCD_W - 5 * scale; ++text, x += 6 * scale)
        draw_char(x, y, *text, color, scale);
}

static void draw_centered(int y, const char *text, uint16_t color, int scale)
{
    int width = (int)strlen(text) * 6 * scale - scale;
    draw_text((OS_LCD_W - width) / 2, y, text, color, scale);
}

static void draw_wrapped(int y, const char *text, uint16_t color, int scale)
{
    char line[34] = {0};
    size_t used = 0;
    int row = 0;
    while (*text) {
        while (*text == ' ') ++text;
        size_t word = strcspn(text, " ");
        if (used && used + 1 + word > 31) {
            line[used] = 0;
            draw_centered(y + row++ * 13 * scale, line, color, scale);
            used = 0;
        }
        if (used) line[used++] = ' ';
        size_t copy = word < sizeof(line) - used - 1 ? word : sizeof(line) - used - 1;
        memcpy(line + used, text, copy);
        used += copy;
        text += word;
    }
    if (used) {
        line[used] = 0;
        draw_centered(y + row * 13 * scale, line, color, scale);
    }
}

static void button(int x, int y, int w, const char *label, bool selected)
{
    uint16_t fill = selected ? 0x2D5B : 0x2129;
    canvas_rect(x, y, w, 34, fill);
    canvas_rect(x, y, w, 2, 0x6D7F);
    canvas_rect(x, y + 32, w, 2, 0x6D7F);
    draw_centered(y + 13, label, 0xFFFF, 1);
}

static void branding_load(void)
{
    static const esp_vfs_littlefs_conf_t fs = {
        .base_path = "/littlefs", .partition_label = "littlefs",
        .format_if_mount_failed = false, .dont_mount = false,
    };
    if (esp_vfs_littlefs_register(&fs) != ESP_OK) return;
    FILE *file = fopen("/littlefs/essos.conf", "r");
    if (!file) return;
    char line[192];
    while (fgets(line, sizeof(line), file)) {
        char *value = strchr(line, '=');
        if (!value) continue;
        *value++ = 0;
        value[strcspn(value, "\r\n")] = 0;
        if (!strcmp(line, "setup_brand") && *value)
            strlcpy(branding.brand, value, sizeof(branding.brand));
        else if (!strcmp(line, "setup_welcome") && *value)
            strlcpy(branding.welcome, value, sizeof(branding.welcome));
        else if (!strcmp(line, "wifi_ssid") && strlen(value) <= SETUP_SSID_MAX)
            strlcpy(install_ssid, value, sizeof(install_ssid));
        else if (!strcmp(line, "wifi_password") &&
                 strlen(value) <= SETUP_PASSWORD_MAX)
            strlcpy(install_password, value, sizeof(install_password));
        else if (!strcmp(line, "runtime_manifest_url") &&
                 strlen(value) < sizeof(runtime_manifest) &&
                 !strncmp(value, "https://", 8))
            strlcpy(runtime_manifest, value, sizeof(runtime_manifest));
    }
    fclose(file);
}

static void identity_load(void)
{
    uint8_t mac[6] = {0};
    esp_efuse_mac_get_default(mac);
    snprintf(device_id, sizeof(device_id), "%02X%02X%02X%02X%02X%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

static esp_err_t touch_read(uint8_t reg, uint8_t *data, size_t len)
{
    return i2c_master_transmit_receive(touch_device, &reg, 1, data, len, 40);
}

static bool touch_init(void)
{
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0, .sda_io_num = TOUCH_SDA, .scl_io_num = TOUCH_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus;
    if (i2c_new_master_bus(&bus_cfg, &bus) != ESP_OK) return false;
    const i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = TOUCH_ADDR,
        .scl_speed_hz = 400000,
    };
    if (i2c_master_bus_add_device(bus, &dev_cfg, &touch_device) != ESP_OK) return false;
    gpio_set_direction(TOUCH_INT, GPIO_MODE_OUTPUT);
    gpio_set_level(TOUCH_INT, 1);
    vTaskDelay(pdMS_TO_TICKS(1));
    gpio_set_level(TOUCH_INT, 0);
    vTaskDelay(pdMS_TO_TICKS(1));
    gpio_set_direction(TOUCH_RST, GPIO_MODE_OUTPUT);
    gpio_set_level(TOUCH_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(TOUCH_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(300));
    uint8_t sleep_mode = 0xff;
    i2c_master_transmit(touch_device, (uint8_t[]){0xFE, sleep_mode}, 2, 50);
    touch_chip_id = 0;
    return touch_read(0xA7, &touch_chip_id, 1) == ESP_OK &&
           touch_chip_id != 0 && touch_chip_id != 0xff;
}

static void setup_dispatch(setup_event_t event)
{
    screen = setup_state_transition(screen, event);
}

static void render(void)
{
    const uint16_t ink = 0xFFFF, muted = 0xBDF7, accent = 0x7DFF;
    canvas_rect(0, 0, OS_LCD_W, OS_LCD_H, 0x1082);
    draw_centered(18, branding.brand, accent, 2);
    canvas_rect(24, 43, 192, 2, 0x4D55);
    switch (screen) {
    case SETUP_SCREEN_WELCOME:
        draw_wrapped(76, branding.welcome, ink, 2);
        draw_centered(137, "OFFLINE SETUP", muted, 1);
        button(48, 184, 144, "GET STARTED", true);
        if (!touch_ready) draw_centered(226, "USB SERIAL: NEXT", muted, 1);
        break;
    case SETUP_SCREEN_METHOD:
        draw_centered(61, "CHOOSE SETUP", ink, 2);
        button(28, 105, 184, "USB WITH TETHER", true);
        button(28, 151, 184, "WI-FI SETUP", false);
        draw_centered(207, touch_ready ? "TAP AN OPTION" : "SERIAL: USB OR WIFI", muted, 1);
        break;
    case SETUP_SCREEN_USB:
        draw_centered(61, "USB SETUP", ink, 2);
        draw_wrapped(93, "DOWNLOAD ESPOS TETHER FROM GITHUB. CONNECT THIS DEVICE WITH A USB DATA CABLE.", muted, 1);
        draw_centered(163, "DEVICE ID", accent, 1);
        draw_centered(177, device_id, ink, 1);
        if (runtime_manifest[0] && install_ssid[0]) {
            button(22, 203, 88, "BACK", true);
            button(118, 203, 100, "INSTALL", false);
            if (!touch_ready) draw_centered(226, "SERIAL: BACK OR INSTALL", muted, 1);
        } else {
            button(48, 203, 144, "BACK", true);
            if (!touch_ready) draw_centered(226, "USB SERIAL: BACK", muted, 1);
        }
        break;
    case SETUP_SCREEN_WIFI:
        draw_centered(61, "WI-FI SETUP", ink, 2);
        draw_wrapped(95, "WI-FI INSTALLATION WILL CONTINUE IN ESPOS TETHER. THIS OFFLINE SCREEN IS READY.", muted, 1);
        draw_centered(160, "DEVICE ID", accent, 1);
        draw_centered(174, device_id, ink, 1);
        button(48, 203, 144, "BACK", true);
        if (!touch_ready) draw_centered(226, "USB SERIAL: BACK", muted, 1);
        break;
    case SETUP_SCREEN_INSTALL:
        draw_centered(61, "INSTALL ESPOS", ink, 2);
        draw_wrapped(105, install_status, accent, 1);
        canvas_rect(24, 177, 192, 10, 0x2129);
        button(48, 203, 144, "BACK", true);
        break;
    }
    ESP_ERROR_CHECK(os_display_blit(0, 0, OS_LCD_W, OS_LCD_H, frame));
}

static void poll_touch(void)
{
    uint8_t count = 0, point[4];
    if (!touch_ready) return;
    if (touch_read(0x02, &count, 1) != ESP_OK) return;
    if (!(count & 0x0f)) {
        touch_latched = false;
        return;
    }
    if (touch_latched || touch_read(0x03, point, sizeof(point)) != ESP_OK) return;
    touch_latched = true;
    int64_t now = esp_timer_get_time();
    if (now - last_touch_us < 350000) return;
    last_touch_us = now;
    int x = ((point[0] & 0x0f) << 8) | point[1];
    int y = ((point[2] & 0x0f) << 8) | point[3];
    if (x < 0 || x >= OS_LCD_W || y < 0 || y >= OS_LCD_H) return;
    setup_event_t event = SETUP_EVENT_BACK;
    if (screen == SETUP_SCREEN_WELCOME) event = SETUP_EVENT_NEXT;
    else if (screen == SETUP_SCREEN_METHOD) {
        if (y >= 80 && y < 145) event = SETUP_EVENT_USB;
        else if (y >= 145) event = SETUP_EVENT_WIFI;
    } else if (screen == SETUP_SCREEN_USB && runtime_manifest[0] &&
               install_ssid[0] && y >= 190 && x >= 112) {
        event = SETUP_EVENT_INSTALL;
    }
    (void)xQueueSend(input_queue, &event, 0);
}

static void serial_navigation_task(void *arg)
{
    (void)arg;
    char line[40];
    puts("Setup USB commands: NEXT, BACK, USB, WIFI, INSTALL.");
    for (;;) {
        if (!fgets(line, sizeof(line), stdin)) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        setup_event_t event;
        if (!strncasecmp(line, "NEXT", 4) || line[0] == 'n' || line[0] == 'N')
            event = SETUP_EVENT_NEXT;
        else if (!strncasecmp(line, "BACK", 4) || line[0] == 'b' || line[0] == 'B')
            event = SETUP_EVENT_BACK;
        else if (!strncasecmp(line, "USB", 3) || line[0] == 'u' || line[0] == 'U')
            event = SETUP_EVENT_USB;
        else if (!strncasecmp(line, "WIFI", 4) || line[0] == 'w' || line[0] == 'W')
            event = SETUP_EVENT_WIFI;
        else if (!strncasecmp(line, "INSTALL", 7))
            event = SETUP_EVENT_INSTALL;
        else continue;
        (void)xQueueSend(input_queue, &event, portMAX_DELAY);
    }
}

static void ota_wifi_event(void *context, esp_event_base_t base, int32_t id,
                           void *event_data)
{
    (void)context;
    (void)event_data;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        (void)esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(ota_events, OTA_CONNECTED);
        (void)esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        xEventGroupSetBits(ota_events, OTA_CONNECTED);
    }
}

static bool ota_wifi_connect(void)
{
    if (!install_ssid[0] || !runtime_manifest[0]) return false;
    if (ota_wifi_started) {
        EventBits_t bits = xEventGroupWaitBits(ota_events, OTA_CONNECTED,
            pdFALSE, pdTRUE, pdMS_TO_TICKS(45000));
        return (bits & OTA_CONNECTED) != 0;
    }
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK || esp_netif_init() != ESP_OK ||
        esp_event_loop_create_default() != ESP_OK ||
        !esp_netif_create_default_wifi_sta()) return false;
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    if (esp_wifi_init(&init) != ESP_OK) return false;
    ota_events = xEventGroupCreate();
    if (!ota_events) return false;
    if (esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
            ota_wifi_event, NULL, NULL) != ESP_OK ||
        esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
            ota_wifi_event, NULL, NULL) != ESP_OK) return false;
    wifi_config_t config = {0};
    memcpy(config.sta.ssid, install_ssid, strlen(install_ssid));
    memcpy(config.sta.password, install_password, strlen(install_password));
    if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK ||
        esp_wifi_set_config(WIFI_IF_STA, &config) != ESP_OK ||
        esp_wifi_start() != ESP_OK) return false;
    ota_wifi_started = true;
    EventBits_t bits = xEventGroupWaitBits(ota_events, OTA_CONNECTED,
        pdFALSE, pdTRUE, pdMS_TO_TICKS(45000));
    return (bits & OTA_CONNECTED) != 0;
}

static void ota_progress(size_t received, size_t total, void *context)
{
    (void)context;
    if (!total) return;
    unsigned percent = (unsigned)(received * 100 / total);
    snprintf(install_status, sizeof(install_status), "DOWNLOADING SIGNED IMAGE %u%%",
             percent);
    canvas_rect(24, 177, 192, 10, 0x2129);
    canvas_rect(24, 177, (int)(192 * percent / 100), 10, 0x7DFF);
    ESP_ERROR_CHECK(os_display_blit(0, 0, OS_LCD_W, OS_LCD_H, frame));
}

static void install_runtime(void)
{
    if (!runtime_manifest[0] || !install_ssid[0]) {
        puts("Runtime install needs wifi_ssid and runtime_manifest_url in LittleFS essos.conf.");
        strlcpy(install_status, "CONFIGURE WI-FI AND SIGNED MANIFEST", sizeof(install_status));
        render();
        return;
    }
    strlcpy(install_status, "CONNECTING TO CONFIGURED WI-FI", sizeof(install_status));
    render();
    if (!ota_wifi_connect()) {
        puts("Runtime install stopped: configured Wi-Fi connection failed.");
        strlcpy(install_status, "WI-FI CONNECTION FAILED", sizeof(install_status));
        render();
        return;
    }
    strlcpy(install_status, "VERIFYING SIGNED RUNTIME", sizeof(install_status));
    render();
    esp_err_t err = os_ota_install(runtime_manifest, ota_progress, NULL);
    if (err != ESP_OK) {
        printf("Runtime install rejected or failed safely: %s\n", esp_err_to_name(err));
        strlcpy(install_status, "INSTALL FAILED - SAFE TO RETRY", sizeof(install_status));
        render();
        return;
    }
    puts("Signed EspOS runtime staged; restarting into the new image.");
    esp_restart();
}

void app_main(void)
{
    ESP_ERROR_CHECK(os_display_init());
    identity_load();
    branding_load();
    touch_ready = touch_init();
    input_queue = xQueueCreate(4, sizeof(setup_event_t));
    if (!input_queue) ESP_ERROR_CHECK(ESP_ERR_NO_MEM);
    if (xTaskCreate(serial_navigation_task, "setup_serial_nav", 4096,
                    NULL, 2, NULL) != pdPASS)
        ESP_ERROR_CHECK(ESP_ERR_NO_MEM);
    if (touch_ready)
        ESP_LOGI(TAG, "offline OOBE started; touch controller ID=0x%02x device=%s",
                 touch_chip_id, device_id);
    else
        ESP_LOGI(TAG, "offline OOBE started; touch unavailable, USB serial navigation enabled; device=%s",
                 device_id);
    render();
    for (;;) {
        poll_touch();
        setup_event_t event;
        if (xQueueReceive(input_queue, &event, 0) == pdTRUE) {
            if (event == SETUP_EVENT_INSTALL) {
                setup_dispatch(event);
                render();
                install_runtime();
            } else {
                setup_dispatch(event);
            }
            render();
        }
        vTaskDelay(pdMS_TO_TICKS(30));
    }
}
