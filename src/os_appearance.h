#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "os_config.h"

#define OS_APPEARANCE_FACE_NAME 64
#define OS_APPEARANCE_WEIGHT 32
#define OS_APPEARANCE_URL 513

typedef struct {
    char family[OS_APPEARANCE_FACE_NAME];
    char weight[OS_APPEARANCE_WEIGHT];
    char batch_url[OS_APPEARANCE_URL];
    uint8_t size;
    uint16_t color;
    uint8_t center_x;
    uint8_t baseline_y;
} os_appearance_face_t;

typedef struct {
    char wallpaper_url[OS_URL_MAX];
    uint32_t font_cache_limit_bytes;
    os_appearance_face_t clock;
    os_appearance_face_t date;
} os_appearance_t;

void os_appearance_init(os_config_t *config);
bool os_appearance_refresh(os_config_t *config);
void os_appearance_get(os_appearance_t *appearance);
