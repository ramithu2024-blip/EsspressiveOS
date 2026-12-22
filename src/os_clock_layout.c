#include "os_font.h"
#include <stdio.h>

#define DISPLAY_CENTER 120
#define CLOCK_RADIUS 117
#define CLOCK_TOP 16
#define CLOCK_BOTTOM 224
#define SCALE_ONE 256

void os_clock_format(char text[9], int hour, int minute, bool clock_24_hour)
{
    unsigned h = (unsigned)hour % 24, m = (unsigned)minute % 60;
    if (clock_24_hour) snprintf(text, 9, "%02u:%02u", h, m);
    else snprintf(text, 9, "%02u:%02u %s", h % 12 ? h % 12 : 12, m, h < 12 ? "AM" : "PM");
}

int os_text_scale(int coordinate, int scale)
{
    int scaled = coordinate * scale;
    return scaled >= 0 ? scaled / SCALE_ONE : (scaled - SCALE_ONE + 1) / SCALE_ONE;
}

static int clamp(int value, int minimum, int maximum)
{
    if (value < minimum) return minimum;
    return value > maximum ? maximum : value;
}

bool os_text_layout(const os_font_rect_t *ink, int center_x, int baseline,
                    bool clock, os_text_layout_t *layout)
{
    if (ink->w <= 0 || ink->h <= 0) return false;
    // Limit the starting scale before testing the circular chord at the
    // rectangle's furthest edge. Use the same uniform scale for both axes.
    int scale = SCALE_ONE;
    if (clock && ink->w > 2 * CLOCK_RADIUS)
        scale = 2 * CLOCK_RADIUS * SCALE_ONE / ink->w;
    for (; scale > 0; --scale) {
        int left = os_text_scale(ink->x, scale);
        int top = os_text_scale(ink->y, scale);
        int w = os_text_scale(ink->x + ink->w, scale) - left;
        int h = os_text_scale(ink->y + ink->h, scale) - top;
        if (!w || !h) return false;
        int x = center_x - w / 2, y = baseline + top;
        if (clock) {
            if (h > CLOCK_BOTTOM - CLOCK_TOP) continue;
            y = clamp(y, CLOCK_TOP, CLOCK_BOTTOM - h);
            int dy = DISPLAY_CENTER - y;
            if (y + h - DISPLAY_CENTER > dy) dy = y + h - DISPLAY_CENTER;
            int half = CLOCK_RADIUS;
            while (half * half + dy * dy > CLOCK_RADIUS * CLOCK_RADIUS) --half;
            if (w > 2 * half) continue;
            x = clamp(x, DISPLAY_CENTER - half, DISPLAY_CENTER + half - w);
        }
        *layout = (os_text_layout_t){
            .rect = {x, y, w, h}, .origin_x = x - left, .origin_y = y - top, .scale = scale,
        };
        return true;
    }
    return false;
}
