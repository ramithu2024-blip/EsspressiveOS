#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define LCD_SCLK GPIO_NUM_6
#define LCD_MOSI GPIO_NUM_7
#define LCD_DC   GPIO_NUM_2
#define LCD_CS   GPIO_NUM_10
#define LCD_ON   GPIO_NUM_3

#define LCD_WIDTH  240
#define LCD_HEIGHT 240

static const char *TAG = "display-test";
static spi_device_handle_t lcd;
static uint8_t pixel_buffer[LCD_WIDTH * 2];

static void lcd_write(bool data, const uint8_t *bytes, size_t length)
{
    gpio_set_level(LCD_DC, data);
    spi_transaction_t transaction = {
        .length = length * 8,
        .tx_buffer = bytes,
    };
    ESP_ERROR_CHECK(spi_device_transmit(lcd, &transaction));
}

static void lcd_command(uint8_t command)
{
    lcd_write(false, &command, 1);
}

static void lcd_data(const uint8_t *data, size_t length)
{
    lcd_write(true, data, length);
}

static void lcd_cmd_data(uint8_t command, const uint8_t *data, size_t length)
{
    lcd_command(command);
    if (length) lcd_data(data, length);
}

static void lcd_init(void)
{
    gpio_config_t dc_config = {
        .pin_bit_mask = 1ULL << LCD_DC,
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&dc_config));
    ESP_ERROR_CHECK(gpio_set_direction(LCD_ON, GPIO_MODE_OUTPUT));
    ESP_ERROR_CHECK(gpio_set_level(LCD_ON, 1));

    spi_bus_config_t bus_config = {
        .mosi_io_num = LCD_MOSI,
        .miso_io_num = -1,
        .sclk_io_num = LCD_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = LCD_WIDTH * 2,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus_config, SPI_DMA_CH_AUTO));
    spi_device_interface_config_t device_config = {
    .clock_speed_hz = 20 * 1000 * 1000,
        .mode = 0,
        .spics_io_num = LCD_CS,
        .queue_size = 1,
    };
    ESP_ERROR_CHECK(spi_bus_add_device(SPI2_HOST, &device_config, &lcd));

    // GC9A01 power, timing, and gamma setup copied from the bundled
    // LovyanGFX Panel_GC9A01 initialization table.
    static const struct { uint8_t cmd, len, data[14]; } init[] = {
        {0xEF,0,{0}}, {0xEB,1,{0x14}}, {0xFE,0,{0}}, {0xEF,0,{0}},
        {0xEB,1,{0x14}}, {0x84,1,{0x40}}, {0x85,1,{0xFF}},
        {0x86,1,{0xFF}}, {0x87,1,{0xFF}}, {0x88,1,{0x0A}},
        {0x89,1,{0x21}}, {0x8A,1,{0x00}}, {0x8B,1,{0x80}},
        {0x8C,1,{0x01}}, {0x8D,1,{0x01}}, {0x8E,1,{0xFF}},
        {0x8F,1,{0xFF}}, {0xB6,2,{0x00,0x20}},
        {0x90,4,{0x08,0x08,0x08,0x08}}, {0xBD,1,{0x06}},
        {0xBC,1,{0x00}}, {0xFF,3,{0x60,0x01,0x04}},
        {0xC3,1,{0x13}}, {0xC4,1,{0x13}}, {0xC9,1,{0x22}},
        {0xBE,1,{0x11}}, {0xE1,2,{0x10,0x0E}},
        {0xDF,3,{0x21,0x0C,0x02}},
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
        {0x74,7,{0x10,0x85,0x80,0x00,0x00,0x4E,0x00}},
        {0x98,2,{0x3E,0x07}},
    };
    for (size_t i = 0; i < sizeof(init) / sizeof(init[0]); ++i)
        lcd_cmd_data(init[i].cmd, init[i].data, init[i].len);
    lcd_command(0x11);
    vTaskDelay(pdMS_TO_TICKS(120));
    const uint8_t pixel_format = 0x55; // 16-bit RGB565
    lcd_cmd_data(0x3A, &pixel_format, 1);
    const uint8_t memory_access = 0x08; // Match vendor demo's RGB ordering
    lcd_cmd_data(0x36, &memory_access, 1);
    lcd_command(0x21);
    lcd_command(0x29);
    vTaskDelay(pdMS_TO_TICKS(20));
}

static void lcd_fill(uint16_t color)
{
    uint8_t window[4];
    lcd_command(0x2A);
    window[0] = 0; window[1] = 0; window[2] = 0; window[3] = LCD_WIDTH - 1;
    lcd_data(window, sizeof(window));
    lcd_command(0x2B);
    window[0] = 0; window[1] = 0; window[2] = 0; window[3] = LCD_HEIGHT - 1;
    lcd_data(window, sizeof(window));
    lcd_command(0x2C);

    for (size_t i = 0; i < sizeof(pixel_buffer); i += 2) {
        pixel_buffer[i] = color >> 8;
        pixel_buffer[i + 1] = color & 0xff;
    }
    gpio_set_level(LCD_DC, 1);
    ESP_ERROR_CHECK(spi_device_acquire_bus(lcd, portMAX_DELAY));
    for (int row = 0; row < LCD_HEIGHT; ++row) {
        spi_transaction_t transaction = {
            .length = sizeof(pixel_buffer) * 8,
            .tx_buffer = pixel_buffer,
            .flags = (row == LCD_HEIGHT - 1) ? 0 : SPI_TRANS_CS_KEEP_ACTIVE,
        };
        ESP_ERROR_CHECK(spi_device_transmit(lcd, &transaction));
    }
    spi_device_release_bus(lcd);
}

#if !defined(ESSPRESSIVE_OS) && !defined(PAINT_APP)
void app_main(void)
{
    ESP_LOGI(TAG, "GC9A01 test; SCLK=6 MOSI=7 DC=2 CS=10");
    lcd_init();
    // Rainbow order: red, orange, yellow, green, blue, indigo, violet.
    const uint16_t colors[] = {
        0xF800, // Red
        0xFD20, // Orange
        0xFFE0, // Yellow
        0x07E0, // Green
        0x001F, // Blue
        0x4810, // Indigo
        0x801F, // Violet
    };
    size_t index = 0;
    while (1) {
        lcd_fill(colors[index++ % (sizeof(colors) / sizeof(colors[0]))]);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
#elif defined(PAINT_APP)
#include "driver/i2c.h"

#define TOUCH_SDA GPIO_NUM_4
#define TOUCH_SCL GPIO_NUM_5
#define TOUCH_INT GPIO_NUM_0
#define TOUCH_RST GPIO_NUM_1
#define TOUCH_ADDR 0x15

static void lcd_rect(int x, int y, int w, int h, uint16_t color)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > LCD_WIDTH) w = LCD_WIDTH - x;
    if (y + h > LCD_HEIGHT) h = LCD_HEIGHT - y;
    if (w <= 0 || h <= 0) return;
    uint8_t window[4] = {x >> 8, x, (x + w - 1) >> 8, x + w - 1};
    lcd_cmd_data(0x2A, window, 4);
    window[0] = y >> 8; window[1] = y;
    window[2] = (y + h - 1) >> 8; window[3] = y + h - 1;
    lcd_cmd_data(0x2B, window, 4);
    lcd_command(0x2C);

    uint8_t line[LCD_WIDTH * 2];
    for (int i = 0; i < w * 2; i += 2) {
        line[i] = color >> 8;
        line[i + 1] = color & 0xff;
    }
    gpio_set_level(LCD_DC, 1);
    ESP_ERROR_CHECK(spi_device_acquire_bus(lcd, portMAX_DELAY));
    for (int row = 0; row < h; ++row) {
        spi_transaction_t t = {
            .length = w * 16,
            .tx_buffer = line,
            .flags = row == h - 1 ? 0 : SPI_TRANS_CS_KEEP_ACTIVE,
        };
        ESP_ERROR_CHECK(spi_device_transmit(lcd, &t));
    }
    spi_device_release_bus(lcd);
}

static esp_err_t touch_read(uint8_t reg, uint8_t *buf, size_t len)
{
    return i2c_master_write_read_device(I2C_NUM_0, TOUCH_ADDR, &reg, 1,
                                        buf, len, pdMS_TO_TICKS(50));
}

static void touch_init(void)
{
    i2c_config_t cfg = {
        .mode = I2C_MODE_MASTER,
        .sda_io_num = TOUCH_SDA,
        .scl_io_num = TOUCH_SCL,
        .sda_pullup_en = GPIO_PULLUP_ENABLE,
        .scl_pullup_en = GPIO_PULLUP_ENABLE,
        .master.clk_speed = 400000,
    };
    ESP_ERROR_CHECK(i2c_param_config(I2C_NUM_0, &cfg));
    ESP_ERROR_CHECK(i2c_driver_install(I2C_NUM_0, cfg.mode, 0, 0, 0));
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
    uint8_t disable_sleep = 0xff;
    i2c_master_write_to_device(I2C_NUM_0, TOUCH_ADDR,
        (uint8_t[]){0xFE, disable_sleep}, 2, pdMS_TO_TICKS(50));
}

void app_main(void)
{
    static const uint16_t palette[] = {
        0x0000, 0xFFFF, 0xF800, 0xFD20, 0xFFE0, 0x07E0, 0x001F, 0x801F
    };
    uint16_t color = 0x0000;
    ESP_LOGI(TAG, "Touch paint: CST816D SDA=4 SCL=5");
    lcd_init();
    touch_init();
    lcd_fill(0xFFFF);
    for (int i = 0; i < 8; ++i)
        lcd_rect(i * 30, 0, 30, 30, palette[i]);
    lcd_rect(0, 30, LCD_WIDTH, LCD_HEIGHT - 30, 0xFFFF);

    while (1) {
        uint8_t count = 0, point[4];
        if (touch_read(0x02, &count, 1) == ESP_OK && (count & 0x0F) &&
            touch_read(0x03, point, sizeof(point)) == ESP_OK) {
            int x = ((point[0] & 0x0F) << 8) | point[1];
            int y = ((point[2] & 0x0F) << 8) | point[3];
            if (x >= LCD_WIDTH) x = LCD_WIDTH - 1;
            if (y >= LCD_HEIGHT) y = LCD_HEIGHT - 1;
            if (y < 30) {
                color = palette[x / 30];
                if (x < 30) {
                    lcd_fill(0xFFFF);
                    for (int i = 0; i < 8; ++i)
                        lcd_rect(i * 30, 0, 30, 30, palette[i]);
                    lcd_rect(0, 30, LCD_WIDTH, LCD_HEIGHT - 30, 0xFFFF);
                }
            } else {
                lcd_rect(x - 2, y - 2, 5, 5, color);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}
#endif
