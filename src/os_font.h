#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "os_appearance.h"

typedef struct {
    int x, y, w, h;
} os_font_rect_t;

void os_font_init(void);
void os_font_load_cached(const os_appearance_t *appearance);
bool os_font_prepare(const os_appearance_t *appearance);
bool os_font_is_ready(unsigned face_id);
bool os_font_measure(unsigned face_id, const os_appearance_face_t *face,
                     const char *text, os_font_rect_t *bounds);
bool os_font_draw_buffer(unsigned face_id, const os_appearance_face_t *face,
                          const char *text, uint16_t *pixels,
                          const os_font_rect_t *bounds);
bool os_font_icon_prepare(const os_appearance_icon_t *icon);
void os_font_icon_release(const os_appearance_icon_t *icon);
bool os_font_icon_draw(const os_appearance_icon_t *icon, int center_x,
                       int center_y, uint16_t color);
#ifdef ESSOS_DEV_DIAGNOSTICS
bool os_font_icon_draw_probe(const os_appearance_icon_t *icon, int pixel_height,
                             uint16_t color, uint16_t background);
#endif
