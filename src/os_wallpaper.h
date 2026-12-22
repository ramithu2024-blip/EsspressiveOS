#pragma once
#include <stdint.h>
#include "os_config.h"
void os_wallpaper_start(void);
bool os_wallpaper_set_session(const char *url, bool allow_http);
void os_wallpaper_disable_session_http(void);
bool os_wallpaper_session_active(void);
void os_wallpaper_refresh_appearance(const os_config_t *cfg);
bool os_wallpaper_ready(void);
uint32_t os_wallpaper_generation(void);
bool os_wallpaper_read_region(int x, int y, int w, int h, uint16_t *pixels);
bool os_wallpaper_draw_background(void);
esp_err_t os_wallpaper_storage_init(void);
