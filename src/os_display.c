#include "os_display.h"
#include <stdbool.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_check.h"
#include "freertos/semphr.h"

#define LCD_SCLK GPIO_NUM_6
#define LCD_MOSI GPIO_NUM_7
#define LCD_DC GPIO_NUM_2
#define LCD_CS GPIO_NUM_10
#define LCD_ENABLE GPIO_NUM_3

static spi_device_handle_t lcd;
static SemaphoreHandle_t display_lock;
static uint8_t linebuf[OS_LCD_W * 2];

static esp_err_t tx(bool data, const void *buf, size_t len)
{
    gpio_set_level(LCD_DC, data);
    spi_transaction_t t = {.length = len * 8, .tx_buffer = buf};
    return spi_device_transmit(lcd, &t);
}

static esp_err_t cmd(uint8_t c, const uint8_t *data, size_t len)
{
    ESP_RETURN_ON_ERROR(tx(false, &c, 1), "lcd", "command");
    if (len) ESP_RETURN_ON_ERROR(tx(true, data, len), "lcd", "data");
    return ESP_OK;
}

esp_err_t os_display_init(void)
{
    gpio_config_t io = {.pin_bit_mask = 1ULL << LCD_DC, .mode = GPIO_MODE_OUTPUT};
    ESP_RETURN_ON_ERROR(gpio_config(&io), "lcd", "dc gpio");
    ESP_RETURN_ON_ERROR(gpio_set_direction(LCD_ENABLE, GPIO_MODE_OUTPUT), "lcd", "enable gpio");
    ESP_RETURN_ON_ERROR(gpio_set_level(LCD_ENABLE, 1), "lcd", "enable");
    spi_bus_config_t bus = {
        .mosi_io_num = LCD_MOSI, .miso_io_num = -1, .sclk_io_num = LCD_SCLK,
        .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = OS_LCD_W * 2,
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO), "lcd", "spi bus");
    spi_device_interface_config_t dev = {
        .clock_speed_hz = 20000000, .mode = 0, .spics_io_num = LCD_CS, .queue_size = 1,
    };
    ESP_RETURN_ON_ERROR(spi_bus_add_device(SPI2_HOST, &dev, &lcd), "lcd", "spi device");
    display_lock = xSemaphoreCreateMutex();
    if (!display_lock) return ESP_ERR_NO_MEM;
    static const struct { uint8_t c, n, d[14]; } init[] = {
        {0xEF,0,{0}}, {0xEB,1,{0x14}}, {0xFE,0,{0}}, {0xEF,0,{0}},
        {0xEB,1,{0x14}}, {0x84,1,{0x40}}, {0x85,1,{0xFF}},
        {0x86,1,{0xFF}}, {0x87,1,{0xFF}}, {0x88,1,{0x0A}},
        {0x89,1,{0x21}}, {0x8A,1,{0x00}}, {0x8B,1,{0x80}},
        {0x8C,1,{0x01}}, {0x8D,1,{0x01}}, {0x8E,1,{0xFF}},
        {0x8F,1,{0xFF}}, {0xB6,2,{0x00,0x20}},
        {0x90,4,{0x08,0x08,0x08,0x08}}, {0xBD,1,{0x06}},
        {0xBC,1,{0x00}}, {0xFF,3,{0x60,0x01,0x04}},
        {0xC3,1,{0x13}}, {0xC4,1,{0x13}}, {0xC9,1,{0x22}},
        {0xBE,1,{0x11}}, {0xE1,2,{0x10,0x0E}}, {0xDF,3,{0x21,0x0C,0x02}},
        {0xF0,6,{0x45,0x09,0x08,0x08,0x26,0x2A}},
        {0xF1,6,{0x43,0x70,0x72,0x36,0x37,0x6F}},
        {0xF2,6,{0x45,0x09,0x08,0x08,0x26,0x2A}},
        {0xF3,6,{0x43,0x70,0x72,0x36,0x37,0x6F}},
        {0xED,2,{0x1B,0x0B}}, {0xAE,1,{0x77}}, {0xCD,1,{0x63}},
        {0x70,9,{0x07,0x07,0x04,0x0E,0x0F,0x09,0x07,0x08,0x03}},
        {0xE8,1,{0x34}},
        {0x62,12,{0x18,0x0D,0x71,0xED,0x70,0x70,0x18,0x0F,0x71,0xEF,0x70,0x70}},
        {0x63,12,{0x18,0x11,0x71,0xF1,0x70,0x70,0x18,0x13,0x71,0xF3,0x70,0x70}},
        {0x64,7,{0x28,0x29,0xF1,0x01,0xF1,0x00,0x07}},
        {0x66,10,{0x3C,0x00,0xCD,0x67,0x45,0x45,0x10,0x00,0x00,0x00}},
        {0x67,10,{0x00,0x3C,0x00,0x00,0x00,0x01,0x54,0x10,0x32,0x98}},
        {0x74,7,{0x10,0x85,0x80,0x00,0x00,0x4E,0x00}}, {0x98,2,{0x3E,0x07}},
    };
    for (size_t i = 0; i < sizeof(init)/sizeof(init[0]); ++i)
        ESP_RETURN_ON_ERROR(cmd(init[i].c, init[i].d, init[i].n), "lcd", "init table");
    ESP_RETURN_ON_ERROR(tx(false, (uint8_t[]){0x11}, 1), "lcd", "sleep out");
    vTaskDelay(pdMS_TO_TICKS(120));
    ESP_RETURN_ON_ERROR(cmd(0x3A, (uint8_t[]){0x55}, 1), "lcd", "rgb565");
    ESP_RETURN_ON_ERROR(cmd(0x36, (uint8_t[]){0x08}, 1), "lcd", "rgb order");
    ESP_RETURN_ON_ERROR(tx(false, (uint8_t[]){0x21}, 1), "lcd", "inversion");
    ESP_RETURN_ON_ERROR(tx(false, (uint8_t[]){0x29}, 1), "lcd", "display on");
    return ESP_OK;
}

esp_err_t os_display_blit(int x, int y, int w, int h, const uint16_t *pixels)
{
    if (!pixels || w <= 0 || h <= 0 || x < 0 || y < 0 ||
        x + w > OS_LCD_W || y + h > OS_LCD_H || !lcd || !display_lock)
        return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(display_lock, portMAX_DELAY);
    uint8_t win[4] = {x >> 8, x, (x+w-1) >> 8, x+w-1};
    esp_err_t err = cmd(0x2A, win, 4);
    if (err == ESP_OK) {
        win[0] = y >> 8; win[1] = y; win[2] = (y+h-1) >> 8; win[3] = y+h-1;
        err = cmd(0x2B, win, 4);
    }
    if (err == ESP_OK) err = tx(false, (uint8_t[]){0x2C}, 1);
    if (err == ESP_OK) err = gpio_set_level(LCD_DC, 1);
    if (err == ESP_OK) err = spi_device_acquire_bus(lcd, portMAX_DELAY);
    if (err == ESP_OK) {
        for (int row = 0; row < h; ++row) {
            const uint16_t *src = pixels + row * w;
            for (int col = 0; col < w; ++col) {
                linebuf[col*2] = src[col] >> 8;
                linebuf[col*2+1] = src[col] & 0xff;
            }
            spi_transaction_t t = {
                .length = (size_t)w * 16, .tx_buffer = linebuf,
                .flags = row == h-1 ? 0 : SPI_TRANS_CS_KEEP_ACTIVE,
            };
            err = spi_device_transmit(lcd, &t);
            if (err != ESP_OK) break;
        }
        spi_device_release_bus(lcd);
    }
    xSemaphoreGive(display_lock);
    return err;
}

// Stream already byte-ordered RGB565 (MSB first) straight to SPI. This is
// used by the host-converted wallpaper so no pixel swapping or JPEG decode is
// needed on the ESP32.
void os_display_blit_rgb565_be(int x, int y, int w, int h, const uint8_t *pixels)
{
    if (!pixels || w <= 0 || h <= 0 || x < 0 || y < 0 ||
        x + w > OS_LCD_W || y + h > OS_LCD_H) return;
    xSemaphoreTake(display_lock, portMAX_DELAY);
    uint8_t win[4] = {x >> 8, x, (x+w-1) >> 8, x+w-1};
    cmd(0x2A, win, 4);
    win[0] = y >> 8; win[1] = y; win[2] = (y+h-1) >> 8; win[3] = y+h-1;
    cmd(0x2B, win, 4);
    tx(false, (uint8_t[]){0x2C}, 1);
    gpio_set_level(LCD_DC, 1);
    spi_device_acquire_bus(lcd, portMAX_DELAY);
    for (int row = 0; row < h; ++row) {
        spi_transaction_t t = {
            .length = (size_t)w * 16,
            .tx_buffer = pixels + (size_t)row * w * 2,
            .flags = row == h-1 ? 0 : SPI_TRANS_CS_KEEP_ACTIVE,
        };
        spi_device_transmit(lcd, &t);
    }
    spi_device_release_bus(lcd);
    xSemaphoreGive(display_lock);
}

void os_display_rect(int x, int y, int w, int h, uint16_t color)
{
    if (x < 0 || y < 0 || w <= 0 || h <= 0 || x+w > OS_LCD_W || y+h > OS_LCD_H) return;
    xSemaphoreTake(display_lock, portMAX_DELAY);
    for (int i = 0; i < w; ++i) linebuf[i*2] = color >> 8, linebuf[i*2+1] = color;
    // A solid row is sent without retaining a frame buffer.
    uint8_t win[4] = {x >> 8, x, (x+w-1) >> 8, x+w-1};
    cmd(0x2A, win, 4);
    win[0]=y>>8; win[1]=y; win[2]=(y+h-1)>>8; win[3]=y+h-1;
    cmd(0x2B, win, 4);
    tx(false, (uint8_t[]){0x2C}, 1); gpio_set_level(LCD_DC, 1);
    spi_device_acquire_bus(lcd, portMAX_DELAY);
    for (int r=0; r<h; ++r) {
        spi_transaction_t t={.length=(size_t)w*16,.tx_buffer=linebuf,
            .flags=r==h-1?0:SPI_TRANS_CS_KEEP_ACTIVE};
        spi_device_transmit(lcd,&t);
    }
    spi_device_release_bus(lcd);
    xSemaphoreGive(display_lock);
}

void os_display_fill(uint16_t color) { os_display_rect(0,0,OS_LCD_W,OS_LCD_H,color); }
