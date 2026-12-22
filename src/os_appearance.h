#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "os_config.h"

#define OS_APPEARANCE_FACE_NAME 64
#define OS_APPEARANCE_WEIGHT 32
#define OS_APPEARANCE_URL 513
#define OS_APPEARANCE_ICON_NAME 40
#define OS_APPEARANCE_ICON_URL 257
#define OS_APPEARANCE_ICON_MAX 32

typedef struct {
    char name[OS_APPEARANCE_ICON_NAME];
    char batch_url[OS_APPEARANCE_ICON_URL];
    uint32_t codepoint;
    uint8_t size;
    bool persistent;
} os_appearance_icon_t;

typedef struct {
    uint8_t size;
    uint16_t color;
    char color_key[16];
    uint8_t center_x;
    uint8_t center_y;
} os_appearance_icon_style_t;

typedef struct {
    char family[OS_APPEARANCE_FACE_NAME];
    char weight[OS_APPEARANCE_WEIGHT];
    char batch_url[OS_APPEARANCE_URL];
    char color_key[16];
    uint8_t size;
    uint16_t color;
    uint8_t center_x;
    uint8_t baseline_y;
} os_appearance_face_t;

typedef struct {
    char batch_url[OS_APPEARANCE_URL];
    char color_key[16];
    uint8_t size;
    uint8_t spacing;
    uint16_t color;
} os_appearance_meridiem_t;

typedef struct {
    char wallpaper_url[OS_URL_MAX];
    char palette_url[OS_APPEARANCE_URL];
    uint32_t font_cache_limit_bytes;
    os_appearance_face_t clock;
    os_appearance_meridiem_t meridiem;
    os_appearance_face_t date;
    os_appearance_icon_style_t status_wifi;
    os_appearance_icon_style_t status_companion;
} os_appearance_t;

void os_appearance_init(const os_config_t *config);
bool os_appearance_refresh(const os_config_t *config);
void os_appearance_get(os_appearance_t *appearance);
size_t os_appearance_icon_count(void);
bool os_appearance_icon_at(size_t index, os_appearance_icon_t *icon);
bool os_appearance_icon_find(const char *name, os_appearance_icon_t *icon);
