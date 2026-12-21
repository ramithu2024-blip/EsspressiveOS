#pragma once
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

#define OS_LCD_W 240
#define OS_LCD_H 240

esp_err_t os_display_init(void);
void os_display_fill(uint16_t color);
void os_display_rect(int x, int y, int w, int h, uint16_t color);
esp_err_t os_display_blit(int x, int y, int w, int h, const uint16_t *pixels);
void os_display_blit_rgb565_be(int x, int y, int w, int h, const uint8_t *pixels);
