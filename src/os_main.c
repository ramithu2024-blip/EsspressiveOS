#ifdef ESSPRESSIVE_OS
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_mac.h"
#include "esp_heap_caps.h"
#include <stdlib.h>
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "os_config.h"
#include "os_appearance.h"
#include "os_display.h"
#include "os_font.h"
#include "os_clock_group.h"
#include "os_network.h"
#include "os_wallpaper.h"
#include "os_time.h"
#include "os_timezone.h"

static const char *TAG = "esspressive";
static void app_worker_task(void *arg);
static esp_reset_reason_t boot_reset_reason;
static volatile bool warning_demo_active;
static volatile bool serial_debug_mode;
static const uint16_t MOCHA_BASE = 0x18E5;
#define HOME_STRIP_ROWS 8
static uint16_t home_region[OS_LCD_W * HOME_STRIP_ROWS];
static os_font_rect_t previous_text_rect[3];
static bool previous_text_rect_valid[3];
static bool previous_wallpaper_ready;
static uint32_t previous_wallpaper_generation;
static char previous_clock[16];
static char previous_date[24];
static int previous_time_valid = -1;
static void restore_wallpaper_rect(int x, int y, int w, int h, uint16_t *pixels);
static int previous_wifi = -1;
static bool previous_status_drawn;
static char previous_status_icon_name[OS_APPEARANCE_ICON_NAME];
static char previous_status_icon_url[OS_APPEARANCE_ICON_URL];
static bool previous_companion_connected;
static os_appearance_icon_style_t previous_wifi_style;
static os_appearance_icon_style_t previous_companion_style;
static volatile int statusbar_test_mode = -1;
static volatile bool icon_gallery_active;
#ifdef ESSOS_DEV_DIAGNOSTICS
static volatile bool clock_sweep_requested;
#endif

static void log_stack_watermark(const char *phase)
{
    ESP_LOGI(TAG, "stack high-water task=%s phase=%s min-free=%u bytes",
             pcTaskGetName(NULL), phase,
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
}

static const uint8_t recovery_glyphs[][5] = {
    {0x3E,0x51,0x49,0x45,0x3E}, {0x00,0x42,0x7F,0x40,0x00},
    {0x42,0x61,0x51,0x49,0x46}, {0x21,0x41,0x45,0x4B,0x31},
    {0x18,0x14,0x12,0x7F,0x10}, {0x27,0x45,0x45,0x45,0x39},
    {0x3C,0x4A,0x49,0x49,0x30}, {0x01,0x71,0x09,0x05,0x03},
    {0x36,0x49,0x49,0x49,0x36}, {0x06,0x49,0x49,0x29,0x1E},
    {0x00,0x36,0x36,0x00,0x00}, {0x08,0x08,0x08,0x08,0x08},
    {0x7E,0x09,0x09,0x09,0x7E}, {0x7F,0x02,0x0C,0x02,0x7F},
    {0x7F,0x09,0x09,0x09,0x06}, {0,0,0,0,0},
};

// Compact 5x7 glyphs used only for the startup power warning. This keeps the
// warning independent of LittleFS, downloaded fonts, and network startup.
static const uint8_t warning_font[54][7] = {
    {0,0,14,1,15,17,15}, {16,16,30,17,17,17,30},
    {0,0,14,16,16,16,14}, {1,1,15,17,17,17,15},
    {0,0,14,17,31,16,14}, {6,8,30,8,8,8,8},
    {0,15,17,17,15,1,14}, {16,16,30,17,17,17,17},
    {4,0,12,4,4,4,14}, {0,0,0,0,0,0,0},
    {16,16,18,20,24,20,18}, {12,4,4,4,4,4,14},
    {0,0,26,21,21,21,21}, {0,0,30,17,17,17,17},
    {0,0,14,17,17,17,14}, {0,30,17,17,30,16,16},
    {0,0,0,0,0,0,0}, {0,0,22,25,16,16,16},
    {0,0,15,16,14,1,30}, {8,8,30,8,8,9,6},
    {0,0,17,17,17,19,13}, {0,0,0,0,0,0,0},
    {0,0,17,17,21,21,10}, {0,0,0,0,0,0,0},
    {0,17,17,17,15,1,14}, {0,0,0,0,0,0,0},
    {14,17,17,31,17,17,17}, {30,17,17,30,17,17,30},
    {14,17,16,16,16,17,14}, {30,17,17,17,17,17,30},
    {31,16,16,30,16,16,31}, {31,16,16,30,16,16,16},
    {14,17,16,23,17,17,15}, {17,17,17,31,17,17,17},
    {14,4,4,4,4,4,14}, {7,2,2,2,18,18,12},
    {17,18,20,24,20,18,17}, {16,16,16,16,16,16,31},
    {17,27,21,21,17,17,17}, {17,25,21,19,17,17,17},
    {14,17,17,17,17,17,14}, {30,17,17,30,16,16,16},
    {14,17,17,17,21,18,13}, {30,17,17,30,20,18,17},
    {15,16,16,14,1,1,30}, {31,4,4,4,4,4,4},
    {17,17,17,17,17,17,14}, {17,17,17,17,17,10,4},
    {17,17,17,21,21,21,10}, {17,17,10,4,10,17,17},
    {17,17,10,4,4,4,4}, {31,1,2,4,8,16,31},
    {0,0,0,0,0,4,8}, {0,0,0,0,0,0,4},
};

static const uint8_t *warning_glyph(char c)
{
    if (c >= 'a' && c <= 'z') return warning_font[c - 'a'];
    if (c >= 'A' && c <= 'Z') return warning_font[26 + c - 'A'];
    if (c == ',') return warning_font[52];
    if (c == '.') return warning_font[53];
    return NULL;
}

static const char *reset_reason_name(esp_reset_reason_t reason)
{
    switch (reason) {
    case ESP_RST_UNKNOWN: return "unknown";
    case ESP_RST_POWERON: return "power-on";
    case ESP_RST_EXT: return "external";
    case ESP_RST_SW: return "software";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT: return "interrupt-watchdog";
    case ESP_RST_TASK_WDT: return "task-watchdog";
    case ESP_RST_WDT: return "watchdog";
    case ESP_RST_DEEPSLEEP: return "deep-sleep";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_SDIO: return "SDIO";
    case ESP_RST_USB: return "USB";
    case ESP_RST_JTAG: return "JTAG";
    case ESP_RST_EFUSE: return "eFuse";
    case ESP_RST_PWR_GLITCH: return "power-glitch";
    case ESP_RST_CPU_LOCKUP: return "CPU-lockup";
    default: return "unrecognized";
    }
}

static void draw_brownout_warning(void)
{
    static const char *lines[] = {
        "Insufficient", "power detected.", "Check your USB",
        "port, cable or", "power supply.",
    };
    const int scale = 2;
    const int line_height = 14;
    const int line_gap = 4;
    const int total_height = 5 * line_height + 4 * line_gap;

    os_display_fill(0xF800);
    for (size_t line = 0; line < sizeof(lines) / sizeof(lines[0]); ++line) {
        size_t chars = strlen(lines[line]);
        int width = (int)chars * 6 * scale - scale;
        int x = (OS_LCD_W - width) / 2;
        int y = (OS_LCD_H - total_height) / 2 +
                (int)line * (line_height + line_gap);
        for (int gy = 0; gy < 7; ++gy) {
            for (int col = 0; col < scale * width; ++col) home_region[col] = 0xF800;
            for (size_t ch = 0; ch < chars; ++ch) {
                const uint8_t *glyph = warning_glyph(lines[line][ch]);
                if (!glyph) continue;
                for (int gx = 0; gx < 5; ++gx) {
                    if (!(glyph[gy] & (1u << (4 - gx)))) continue;
                    for (int sy = 0; sy < scale; ++sy)
                        for (int sx = 0; sx < scale; ++sx) {
                            int px = (int)ch * 6 * scale + gx * scale + sx;
                            home_region[sy * width + px] = 0xFFFF;
                        }
                }
            }
            os_display_blit(x, y + gy * scale, width, scale, home_region);
        }
    }
}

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
                                 const os_font_rect_t *bounds, uint16_t *pixels,
                                 const os_text_layout_t *layout, int pixel)
{
    int pen = 0;
    for (const char *p = text; *p; ++p) {
        int idx = *p >= '0' && *p <= '9' ? *p - '0' : *p == ':' ? 10 :
                  *p == 'A' ? 12 : *p == 'M' ? 13 : *p == 'P' ? 14 : *p == ' ' ? 15 : 11;
        for (int gy = 0; gy < 7; ++gy) {
            for (int gx = 0; gx < 5; ++gx) {
                if (!(recovery_glyphs[idx][gx] & (1 << gy))) continue;
                int left = layout->origin_x + os_text_scale(pen + gx * pixel, layout->scale);
                int right = layout->origin_x + os_text_scale(pen + (gx + 1) * pixel, layout->scale);
                int top = layout->origin_y + os_text_scale((gy - 7) * pixel, layout->scale);
                int bottom = layout->origin_y + os_text_scale((gy - 6) * pixel, layout->scale);
                for (int y = top; y < bottom; ++y) {
                    for (int x = left; x < right; ++x) {
                        if (x >= bounds->x && x < bounds->x + bounds->w &&
                            y >= bounds->y && y < bounds->y + bounds->h)
                            pixels[(size_t)(y - bounds->y) * bounds->w +
                                   (x - bounds->x)] = face->color;
                    }
                }
            }
        }
        pen += 6 * pixel;
    }
}

static bool measure_text_region(const char *text, unsigned face_id,
                                const os_appearance_face_t *face,
                                os_text_layout_t *layout, bool *antialiased)
{
    *antialiased = os_font_measure(face_id, face, text, layout);
    int pixel = face->size >= 48 ? 5 : 2;
    if (!*antialiased) {
        os_font_rect_t ink = {0, -7 * pixel, ((int)strlen(text) * 6 - 1) * pixel, 7 * pixel};
        if (!os_text_layout(&ink, face->center_x, face->baseline_y, false, layout))
            return false;
    }
    return true;
}

static bool render_text_region(const char *text, unsigned face_id,
                               const os_appearance_face_t *face)
{
    os_text_layout_t layout;
    bool antialiased;
    if (!measure_text_region(text, face_id, face, &layout, &antialiased))
        return false;
    int pixel = face->size >= 48 ? 5 : 2;
    os_font_rect_t target = layout.rect;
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
    if (target.w <= 0 || target.h <= 0 || region.w > OS_LCD_W) return false;
    for (int y = region.y; y < region.y + region.h; y += HOME_STRIP_ROWS) {
        int rows = region.y + region.h - y;
        if (rows > HOME_STRIP_ROWS) rows = HOME_STRIP_ROWS;
        os_font_rect_t strip = {region.x, y, region.w, rows};
        if (!os_wallpaper_ready() ||
            !os_wallpaper_read_region(strip.x, strip.y, strip.w, strip.h, home_region))
            for (int i = 0; i < strip.w * strip.h; ++i) home_region[i] = MOCHA_BASE;
        if (antialiased) {
            if (!os_font_draw_buffer(face_id, face, text, home_region, &strip, &layout))
                return false;
        } else {
            draw_recovery_buffer(text, face, &strip, home_region, &layout, pixel);
        }
        if (os_display_blit(strip.x, strip.y, strip.w, strip.h, home_region) != ESP_OK)
            return false;
    }
    previous_text_rect[face_id] = target;
    previous_text_rect_valid[face_id] = true;
    if (face_id == 0)
        ESP_LOGI(TAG, "clock %s rendered with %s at x=%d y=%d w=%d h=%d scale=%d/256",
                 text, antialiased ? "asset font" : "recovery font",
                 layout.rect.x, layout.rect.y, layout.rect.w, layout.rect.h, layout.scale);
    return true;
}

static os_font_rect_t text_dirty_rect(const os_text_layout_t *layout)
{
    os_font_rect_t rect = layout->rect;
    --rect.x; --rect.y; rect.w += 2; rect.h += 2;
    if (rect.x < 0) { rect.w += rect.x; rect.x = 0; }
    if (rect.y < 0) { rect.h += rect.y; rect.y = 0; }
    if (rect.x + rect.w > OS_LCD_W) rect.w = OS_LCD_W - rect.x;
    if (rect.y + rect.h > OS_LCD_H) rect.h = OS_LCD_H - rect.y;
    return rect;
}

static os_font_rect_t rect_union(os_font_rect_t a, os_font_rect_t b)
{
    int left = a.x < b.x ? a.x : b.x;
    int top = a.y < b.y ? a.y : b.y;
    int right_a = a.x + a.w, right_b = b.x + b.w;
    int bottom_a = a.y + a.h, bottom_b = b.y + b.h;
    int right = right_a > right_b ? right_a : right_b;
    int bottom = bottom_a > bottom_b ? bottom_a : bottom_b;
    return (os_font_rect_t){left, top, right - left, bottom - top};
}

static bool draw_text_layer(const char *text, unsigned face_id,
                            const os_appearance_face_t *face,
                            const os_text_layout_t *layout, bool antialiased,
                            const os_font_rect_t *strip)
{
    if (antialiased)
        return os_font_draw_buffer(face_id, face, text, home_region, strip, layout);
    else {
        int pixel = face->size >= 48 ? 5 : 2;
        draw_recovery_buffer(text, face, strip, home_region, layout, pixel);
        return true;
    }
}

static bool render_clock_group(const char *clock, int hour, bool valid,
                               const os_appearance_t *appearance)
{
    char meridiem_text[3] = {0};
    if (valid) {
        int normalized = hour % 24;
        if (normalized < 0) normalized += 24;
        strlcpy(meridiem_text, normalized < 12 ? "AM" : "PM", sizeof(meridiem_text));
    } else if (strstr(clock, "--")) {
        strlcpy(meridiem_text, "--", sizeof(meridiem_text));
    }

    os_appearance_face_t main_face = appearance->clock;
    os_text_layout_t main_layout;
    bool main_antialiased;

    os_appearance_face_t small_face = appearance->clock;
    small_face.size = appearance->meridiem.size;
    small_face.color = appearance->meridiem.color;
    strlcpy(small_face.batch_url, appearance->meridiem.batch_url,
            sizeof(small_face.batch_url));
    os_text_layout_t small_layout = {0};
    bool small_antialiased = false;
    if (meridiem_text[0]) {
        main_face.center_x = 0;
        small_face.center_x = 0;
        if (!measure_text_region(clock, 0, &main_face, &main_layout,
                                 &main_antialiased) ||
            !measure_text_region(meridiem_text, 2, &small_face, &small_layout,
                                 &small_antialiased))
            return false;
        int main_center, small_center;
        int spacing = os_clock_group_layout(
            appearance->clock.center_x, appearance->meridiem.spacing,
            (os_clock_ink_t){main_layout.rect.x, main_layout.rect.w},
            (os_clock_ink_t){small_layout.rect.x, small_layout.rect.w},
            &main_center, &small_center);
        if (spacing < 8 || main_center < 0 || main_center >= OS_LCD_W ||
            small_center < 0 || small_center >= OS_LCD_W)
            return false;
        main_face.center_x = (uint8_t)main_center;
        small_face.center_x = (uint8_t)small_center;
        if (!measure_text_region(clock, 0, &main_face, &main_layout,
                                 &main_antialiased) ||
            !measure_text_region(meridiem_text, 2, &small_face, &small_layout,
                                 &small_antialiased))
            return false;
    } else {
        main_face.center_x = appearance->clock.center_x;
    }
    if (!meridiem_text[0] &&
        !measure_text_region(clock, 0, &main_face, &main_layout,
                             &main_antialiased))
        return false;

    os_font_rect_t main_rect = text_dirty_rect(&main_layout);
    os_font_rect_t dirty = main_rect;
    if (meridiem_text[0])
        dirty = rect_union(dirty, text_dirty_rect(&small_layout));
    if (previous_text_rect_valid[0])
        dirty = rect_union(dirty, previous_text_rect[0]);
    if (previous_text_rect_valid[2])
        dirty = rect_union(dirty, previous_text_rect[2]);
    if (dirty.w <= 0 || dirty.h <= 0 || dirty.w > OS_LCD_W ||
        dirty.x < 0 || dirty.y < 0 || dirty.x + dirty.w > OS_LCD_W ||
        dirty.y + dirty.h > OS_LCD_H)
        return false;

    // Clock and meridiem are a single transparent foreground group. Restore
    // wallpaper once per bounded strip, blend both alpha masks, then transfer.
    for (int y = dirty.y; y < dirty.y + dirty.h; y += HOME_STRIP_ROWS) {
        int rows = dirty.y + dirty.h - y;
        if (rows > HOME_STRIP_ROWS) rows = HOME_STRIP_ROWS;
        os_font_rect_t strip = {dirty.x, y, dirty.w, rows};
        restore_wallpaper_rect(strip.x, strip.y, strip.w, strip.h, home_region);
        if (!draw_text_layer(clock, 0, &main_face, &main_layout,
                             main_antialiased, &strip))
            return false;
        if (meridiem_text[0] &&
            !draw_text_layer(meridiem_text, 2, &small_face, &small_layout,
                             small_antialiased, &strip))
            return false;
        if (os_display_blit(strip.x, strip.y, strip.w, strip.h, home_region) != ESP_OK)
            return false;
    }
    previous_text_rect[0] = main_rect;
    previous_text_rect_valid[0] = true;
    previous_text_rect_valid[2] = false;
    if (meridiem_text[0]) {
        previous_text_rect[2] = text_dirty_rect(&small_layout);
        previous_text_rect_valid[2] = true;
    }
    ESP_LOGI(TAG, "clock group %s %s rendered in shared dirty region x=%d y=%d w=%d h=%d",
             clock, meridiem_text[0] ? meridiem_text : "--",
             dirty.x, dirty.y, dirty.w, dirty.h);
    return true;
}

static void restore_wallpaper_rect(int x, int y, int w, int h, uint16_t *pixels)
{
    if (os_wallpaper_ready() && os_wallpaper_read_region(x, y, w, h, pixels))
        return;
    for (int i = 0; i < w * h; ++i) pixels[i] = MOCHA_BASE;
}

static void render_home(const os_config_t *cfg)
{
    if (warning_demo_active) return;
    os_appearance_t appearance;
    os_appearance_get(&appearance);
    static os_appearance_t previous_appearance;
    static bool previous_appearance_valid;
    static bool previous_clock_24_hour;
    static char previous_date_format[OS_DATE_FORMAT_MAX];
    time_t now = 0;
    struct tm tm;
    bool valid = os_time_get_utc(&now) && localtime_r(&now, &tm) != NULL;
    char clock[16], date[24];
    valid = valid && tm.tm_year + 1900 >= 2020;
    if (valid) {
        os_clock_format(clock, tm.tm_hour, tm.tm_min, cfg->clock_24_hour);
        if (!strftime(date, sizeof(date), cfg->date_format, &tm))
            strlcpy(date, "----:--:--", sizeof(date));
    } else {
        strlcpy(clock, "--:--", sizeof(clock));
        strlcpy(date, "----:--:--", sizeof(date));
    }
    bool wallpaper_ready = os_wallpaper_ready();
    uint32_t wallpaper_generation = os_wallpaper_generation();
    bool wallpaper_changed = wallpaper_ready != previous_wallpaper_ready ||
        wallpaper_generation != previous_wallpaper_generation;
    if (wallpaper_changed && previous_wallpaper_generation != 0)
        (void)os_wallpaper_draw_background();
    bool time_valid_changed = valid != (previous_time_valid != 0);
    bool fonts_ready = os_font_is_ready(0) && os_font_is_ready(1) &&
                       os_font_meridiem_ready();
    static bool previous_fonts_ready;
    bool font_change = fonts_ready != previous_fonts_ready;
    bool clock_appearance_changed = !previous_appearance_valid ||
        appearance.clock.size != previous_appearance.clock.size ||
        appearance.clock.color != previous_appearance.clock.color ||
        appearance.clock.center_x != previous_appearance.clock.center_x ||
        appearance.clock.baseline_y != previous_appearance.clock.baseline_y ||
        strcmp(appearance.clock.family, previous_appearance.clock.family) ||
        strcmp(appearance.clock.weight, previous_appearance.clock.weight) ||
        strcmp(appearance.clock.batch_url, previous_appearance.clock.batch_url) ||
        appearance.meridiem.size != previous_appearance.meridiem.size ||
        appearance.meridiem.spacing != previous_appearance.meridiem.spacing ||
        appearance.meridiem.color != previous_appearance.meridiem.color ||
        strcmp(appearance.meridiem.batch_url, previous_appearance.meridiem.batch_url);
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
                          !previous_appearance_valid ||
                          appearance.meridiem.size != previous_appearance.meridiem.size ||
                          appearance.meridiem.spacing != previous_appearance.meridiem.spacing ||
                          appearance.meridiem.color != previous_appearance.meridiem.color ||
                          strcmp(appearance.meridiem.batch_url,
                                 previous_appearance.meridiem.batch_url) ||
                           time_valid_changed || cfg->clock_24_hour != previous_clock_24_hour ||
                          strcmp(clock, previous_clock);
    bool date_changed = !previous_text_rect_valid[1] || wallpaper_changed ||
                        font_change || date_appearance_changed ||
                         time_valid_changed || strcmp(cfg->date_format, previous_date_format) ||
                         strcmp(date, previous_date);
    if (clock_changed && !render_clock_group(clock, valid ? tm.tm_hour : -1,
                                             valid, &appearance))
        previous_text_rect_valid[0] = false;
    if (date_changed && !render_text_region(date, 1, &appearance.date))
        previous_text_rect_valid[1] = false;
    if (clock_changed || date_changed) {
        ESP_LOGI(TAG, "clock/date redraw: %s %s", clock, date);
        strlcpy(previous_clock, clock, sizeof(previous_clock));
        strlcpy(previous_date, date, sizeof(previous_date));
        previous_time_valid = valid;
    }
    previous_fonts_ready = fonts_ready;
    previous_appearance = appearance;
    previous_clock_24_hour = cfg->clock_24_hour;
    strlcpy(previous_date_format, cfg->date_format, sizeof(previous_date_format));
    previous_appearance_valid = true;
    previous_wallpaper_ready = wallpaper_ready;
    previous_wallpaper_generation = wallpaper_generation;

    // Exactly one Wi-Fi glyph is shown. A companion glyph is gated by the
    // explicit companion-session state; ordinary Wi-Fi clients do not count.
    os_network_status_t network = (os_network_status_t)
        (statusbar_test_mode >= 0 ? statusbar_test_mode : os_network_status());
    os_network_security_t security = os_network_security();
    const char *wifi_name =
        network == OS_NETWORK_UNCONFIGURED ? "nf-md-wifi_cog" :
        network == OS_NETWORK_CONNECTING ? "nf-md-wifi_sync" :
        network == OS_NETWORK_DISCONNECTED ? "nf-md-wifi_alert" :
        security == OS_NETWORK_SECURITY_SECURED ? "nf-md-wifi_lock" :
        security == OS_NETWORK_SECURITY_OPEN ? "nf-md-wifi_lock_open" :
                                                "nf-md-wifi";
    os_appearance_icon_t wifi_icon;
    bool wifi_icon_found = os_appearance_icon_find(wifi_name, &wifi_icon);
    const char *wifi_icon_url = wifi_icon_found ? wifi_icon.batch_url : "";
    // A paired companion transport is not currently available in firmware.
    // Keep this false until an explicit session signal exists.
    const bool companion_connected = false;
    const os_appearance_icon_style_t wifi_style = appearance.status_wifi;
    const os_appearance_icon_style_t companion_style = appearance.status_companion;
    bool style_changed =
        wifi_style.size != previous_wifi_style.size ||
        wifi_style.color != previous_wifi_style.color ||
        wifi_style.center_x != previous_wifi_style.center_x ||
        wifi_style.center_y != previous_wifi_style.center_y ||
        companion_style.size != previous_companion_style.size ||
        companion_style.color != previous_companion_style.color ||
        companion_style.center_x != previous_companion_style.center_x ||
        companion_style.center_y != previous_companion_style.center_y;
    if (!previous_status_drawn || previous_wifi != (int)network ||
        strcmp(previous_status_icon_name, wifi_name) || style_changed ||
        strcmp(previous_status_icon_url, wifi_icon_url) ||
        previous_companion_connected != companion_connected ||
        wallpaper_changed || font_change ||
        (clock_changed && previous_text_rect_valid[0] && previous_text_rect[0].y < 64) ||
        (date_changed && previous_text_rect_valid[1] && previous_text_rect[1].y < 64)) {
        // Clear only the transparent status layer back to the current
        // wallpaper; there are no panels, separators, or notification badges.
        for (int y = 0; y < 64; y += HOME_STRIP_ROWS) {
            restore_wallpaper_rect(0, y, OS_LCD_W, HOME_STRIP_ROWS, home_region);
            (void)os_display_blit(0, y, OS_LCD_W, HOME_STRIP_ROWS, home_region);
        }
        if (previous_text_rect_valid[0] && previous_text_rect[0].y < 64)
            (void)render_clock_group(clock, valid ? tm.tm_hour : -1, valid, &appearance);
        if (previous_text_rect_valid[1] && previous_text_rect[1].y < 64)
            (void)render_text_region(date, 1, &appearance.date);
        bool wifi_icon_prepared = wifi_icon_found &&
                                  os_font_icon_prepare(&wifi_icon);
        if (wifi_icon_prepared && wifi_icon.size == wifi_style.size &&
            os_font_icon_draw(&wifi_icon, wifi_style.center_x, wifi_style.center_y,
                              wifi_style.color)) {
            ESP_LOGI(TAG, "Wi-Fi status glyph %s state=%d security=%d",
                     wifi_name, (int)network, (int)security);
        } else {
            ESP_LOGW(TAG, "Wi-Fi status glyph %s unavailable or style-size mismatch",
                     wifi_name);
        }
        if (companion_connected) {
            os_appearance_icon_t companion;
            if (os_appearance_icon_find("nf-md-connection", &companion) &&
                companion.size == companion_style.size &&
                os_font_icon_prepare(&companion))
                (void)os_font_icon_draw(&companion, companion_style.center_x,
                                        companion_style.center_y,
                                        companion_style.color);
        }
        previous_wifi = (int)network;
        strlcpy(previous_status_icon_name, wifi_name,
                sizeof(previous_status_icon_name));
        strlcpy(previous_status_icon_url, wifi_icon_url,
                sizeof(previous_status_icon_url));
        previous_wifi_style = wifi_style;
        previous_companion_style = companion_style;
        previous_companion_connected = companion_connected;
        previous_status_drawn = true;
    }
}

static void print_time_diagnostics(const os_config_t *cfg)
{
    time_t utc;
    if (!os_time_get_utc(&utc)) {
        printf("UTC: unsynchronised; local: unavailable; timezone: %s; DST: unknown; last NTP: never\n",
               cfg->timezone);
        return;
    }
    struct tm utc_tm, local_tm;
    char utc_text[24], local_text[40], sync_text[24] = "never";
    if (!gmtime_r(&utc, &utc_tm) || !localtime_r(&utc, &local_tm)) {
        printf("UTC: invalid; local: unavailable; timezone: %s; DST: unknown\n",
               cfg->timezone);
        return;
    }
    strftime(utc_text, sizeof(utc_text), "%Y-%m-%dT%H:%M:%SZ", &utc_tm);
    strftime(local_text, sizeof(local_text), "%Y-%m-%d %H:%M:%S %Z (%z)",
             &local_tm);
    time_t last_sync;
    if (os_time_get_last_sync(&last_sync)) {
        struct tm sync_tm;
        if (gmtime_r(&last_sync, &sync_tm))
            strftime(sync_text, sizeof(sync_text), "%Y-%m-%dT%H:%M:%SZ",
                     &sync_tm);
    }
    printf("UTC: %s; local: %s; timezone: %s; DST: %s; last NTP: %s\n",
           utc_text, local_text, cfg->timezone,
           local_tm.tm_isdst > 0 ? "active" : "inactive", sync_text);
}

static bool serial_read_command(char *line, size_t capacity)
{
    size_t used = 0;
    while (1) {
        unsigned char ch;
        ssize_t count = read(STDIN_FILENO, &ch, 1);
        if (count != 1) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        if (ch == 3) {
            if (serial_debug_mode) {
                serial_debug_mode = false;
                esp_log_level_set("*", ESP_LOG_WARN);
                puts("\ndebug mode ended (Ctrl+C)");
            }
            return false;
        }
        if (ch == '\r' || ch == '\n') {
            if (!used) continue;
            line[used] = 0;
            return true;
        }
        if (ch == 8 || ch == 127) {
            if (used) --used;
            continue;
        }
        if (ch >= 0x20 && ch != 0x7f && used + 1 < capacity)
            line[used++] = (char)ch;
    }
}

static void serial_command_task(void *arg)
{
    os_config_t *cfg = arg;
    char line[384];
    char serial_edit_password[OS_EDIT_PASSWORD_MAX] = {0};
    bool serial_authorized = !os_config_edit_password_required();
    puts("\nEspOS serial commands: help | debug | auth | auth-reset | device | wifi | "
         "wallpaper | allow_insecure_wallpapers | manifest | timezone | time | status");
    while (1) {
        if (!serial_read_command(line, sizeof(line))) continue;
        if (!strcmp(line, "help")) {
            printf("debug                  stream live INFO logs and performance diagnostics\n");
            printf("exit                   leave debug mode (Ctrl+C also exits)\n");
            printf("auth <edit-password>  authorize serial settings until reboot\n");
            printf("auth-reset            clear edit-password only (local USB recovery)\n");
            printf("device                print stable device identity and protocol metadata\n");
            printf("wifi <ssid> <password>  serial provisioning; saves to NVS\n");
            puts("wallpaper <url|default>  preview for this session, or restore the asset pack");
            puts("allow_insecure_wallpapers <true|false>  enable or disable HTTP wallpaper only");
            printf("manifest <https-url>    change appearance/font manifest\n");
            printf("timezone <IANA-name>    select a supported IANA timezone\n");
            printf("clock-format <12h|24h>  select clock format\n");
            printf("date-format <format>    YYYY-MM-DD, DD/MM/YYYY, MM/DD/YYYY, DD.MM.YYYY, Mon DD, YYYY, DD Mon YYYY, Weekday Month DD, Weekday DD Mon\n");
            printf("time                    show UTC/local/DST/NTP diagnostics\n");
            printf("install <preconfigured|webui|serial>  select provisioning method\n");
#ifdef ESSOS_DEV_DIAGNOSTICS
            printf("assets                   show configured manifest URL\n");
            printf("brownout-demo           show warning safely and reboot normally\n");
            printf("statusbar-demo           cycle connecting/connected/disconnected indicators\n");
            printf("icon-gallery             show all seven official Nerd Font glyphs\n");
            printf("icon-probe               exact Wi-Fi glyph, 48px, white on black\n");
            printf("icon-probe-export        stream the composited 48px PPM over USB\n");
            printf("wifi-reconnect-demo      disconnect briefly and verify automatic reconnect\n");
            printf("clock-sweep             render every hour in both clock formats\n");
#endif
        } else if (!strcmp(line, "debug")) {
            serial_debug_mode = true;
            esp_log_level_set("*", ESP_LOG_INFO);
            ESP_LOGI(TAG, "debug mode enabled; timestamps and severity are included");
        } else if (!strcmp(line, "device")) {
            uint8_t mac[6];
            esp_chip_info_t chip = {0};
            esp_read_mac(mac, ESP_MAC_WIFI_STA);
            esp_chip_info(&chip);
            const esp_app_desc_t *app = esp_app_get_description();
            printf("{\"protocol_version\":1,\"device_id\":\"%02x%02x%02x%02x%02x%02x\","
                   "\"hardware_profile\":\"esp32-c3-gc9a01-cst816d\","
                   "\"chip_model\":\"ESP32-C3\",\"chip_revision\":%u,"
                   "\"firmware_version\":\"%s\"}\n",
                   mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
                   (unsigned)chip.revision, app->version);
        } else if (!strcmp(line, "exit") && serial_debug_mode) {
            serial_debug_mode = false;
            esp_log_level_set("*", ESP_LOG_WARN);
            puts("debug mode ended");
        } else if (!strncmp(line, "auth ", 5)) {
            serial_authorized = os_config_edit_password_matches(line + 5);
            if (serial_authorized)
                strlcpy(serial_edit_password, line + 5, sizeof(serial_edit_password));
            else serial_edit_password[0] = 0;
            printf("%s\n", serial_authorized ? "Authorized" : "Authorization failed");
        } else if (!strcmp(line, "auth-reset")) {
            esp_err_t err = os_config_clear_edit_password();
            if (err == ESP_OK) {
                serial_authorized = true;
                serial_edit_password[0] = 0;
                puts("Edit password cleared; other settings were preserved.");
            } else {
                printf("Edit password reset failed: %s\n", esp_err_to_name(err));
            }
        } else if ((!strncmp(line, "wifi ", 5) || !strncmp(line, "wallpaper ", 10) ||
                    !strncmp(line, "allow_insecure_wallpapers ", 26) ||
                    !strncmp(line, "manifest ", 9) || !strncmp(line, "install ", 8) ||
                    !strncmp(line, "timezone ", 9) || !strncmp(line, "clock-format ", 13) ||
                    !strncmp(line, "date-format ", 12)) &&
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
            if (!strcmp(url, "default")) {
                puts(os_wallpaper_set_session(NULL, false) ?
                     "Restoring the asset pack wallpaper" : "Could not restore the asset pack wallpaper");
                continue;
            }
            if (!cfg->allow_insecure_wallpapers && !strncasecmp(url, "http://", 7)) {
                puts("HTTP wallpapers are disabled; use allow_insecure_wallpapers true to opt in");
                continue;
            }
            if (!os_config_wallpaper_url_allowed(url, cfg->allow_insecure_wallpapers) ||
                strlen(url) >= OS_URL_MAX) {
                puts("Use a valid wallpaper URL without user information (max 255 bytes)");
                continue;
            }
            puts(os_wallpaper_set_session(url, cfg->allow_insecure_wallpapers) ?
                 "Downloading session wallpaper (not saved)" : "Could not start wallpaper download");
        } else if (!strncmp(line, "allow_insecure_wallpapers ", 26)) {
            const char *value = line + 26;
            if (strcmp(value, "true") && strcmp(value, "false")) {
                puts("Use allow_insecure_wallpapers true or false");
                continue;
            }
            os_config_t next = *cfg;
            next.allow_insecure_wallpapers = !strcmp(value, "true");
            esp_err_t err = os_network_update(cfg, &next, serial_edit_password);
            printf("allow_insecure_wallpapers: %s\n", err == ESP_OK ? value : "save failed");
            if (err == ESP_OK && !next.allow_insecure_wallpapers)
                os_wallpaper_disable_session_http();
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
        } else if (!strncmp(line, "clock-format ", 13)) {
            const char *format = line + 13;
            if (strcmp(format, "12h") && strcmp(format, "24h")) {
                puts("Use clock-format 12h or clock-format 24h");
                continue;
            }
            os_config_t next = *cfg;
            next.clock_24_hour = !strcmp(format, "24h");
            esp_err_t err = os_network_update(cfg, &next, serial_edit_password);
            printf("Clock format %s: %s\n", format, err == ESP_OK ? "saved" : "save failed");
        } else if (!strncmp(line, "date-format ", 12)) {
            const char *format = line + 12;
            os_config_t next = *cfg;
            strlcpy(next.date_format, format, sizeof(next.date_format));
            esp_err_t err = os_network_update(cfg, &next, serial_edit_password);
            printf("Date format %s: %s\n", format,
                   err == ESP_OK ? "saved" : "invalid or save failed");
        } else if (!strncmp(line, "timezone ", 9)) {
            const char *zone = line + 9;
            if (!os_timezone_find(zone)) {
                printf("Unsupported IANA timezone. Type help for the command form.\n");
                continue;
            }
            os_config_t next = *cfg;
            strlcpy(next.timezone, zone, sizeof(next.timezone));
            esp_err_t err = os_network_update(cfg, &next, serial_edit_password);
            printf("Timezone %s: %s\n", zone, err == ESP_OK ? "saved" : "save failed");
        } else if (!strcmp(line, "time")) {
            print_time_diagnostics(cfg);
        } else if (!strcmp(line, "status")) {
            printf("Reset reason: %s (%d); Wi-Fi: %s; install method: %s; free heap: %u; min heap: %u\n",
                   reset_reason_name(boot_reset_reason), (int)boot_reset_reason,
                   os_network_connected() ? "connected" : "not connected",
                   install_method_name(cfg->install_method),
                   (unsigned)esp_get_free_heap_size(),
                    (unsigned)esp_get_minimum_free_heap_size());
            printf("Wallpaper: %s\n", os_wallpaper_session_active() ? "session override" :
                   (os_wallpaper_ready() ? "asset pack or factory" : "built-in background colour"));
            printf("allow_insecure_wallpapers: %s\n", cfg->allow_insecure_wallpapers ? "true" : "false");
#ifdef ESSOS_DEV_DIAGNOSTICS
        } else if (!strcmp(line, "clock-sweep")) {
            clock_sweep_requested = true;
        } else if (!strcmp(line, "wifi-reconnect-demo")) {
            bool started = os_network_test_disconnect();
            printf("Wi-Fi reconnect exercise %s; watch wifi_retry stack watermark and connected status.\n",
                   started ? "started" : "could not start (Wi-Fi not connected)");
        } else if (!strcmp(line, "icon-gallery")) {
            static const char *names[] = {
                "nf-md-wifi", "nf-md-wifi_lock", "nf-md-wifi_lock_open",
                "nf-md-wifi_cog", "nf-md-wifi_alert", "nf-md-wifi_sync",
                "nf-md-connection",
            };
            static const uint32_t cps[] = {
                0xF05A9, 0xF16BF, 0xF16C0, 0xF16BE, 0xF16B5, 0xF16C7, 0xF1616,
            };
            icon_gallery_active = true;
            log_stack_watermark("icon-gallery-start");
            for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
                os_appearance_icon_t icon;
                bool found = os_appearance_icon_find(names[i], &icon);
                bool prepared = found && os_font_icon_prepare(&icon);
                os_display_fill(MOCHA_BASE);
                bool drawn = prepared &&
                    os_font_icon_draw(&icon, OS_LCD_W / 2, OS_LCD_H / 2, 0xFFFF);
                ESP_LOGI(TAG, "icon-gallery %s U+%05lX prepared=%d drawn=%d",
                         names[i], (unsigned long)cps[i], prepared, drawn);
                printf("icon-gallery %s U+%05lX prepared=%d drawn=%d; inspect display\n",
                       names[i], (unsigned long)cps[i], prepared, drawn);
                vTaskDelay(pdMS_TO_TICKS(1400));
                if (prepared) os_font_icon_release(&icon);
            }
            os_display_fill(MOCHA_BASE);
            log_stack_watermark("icon-gallery-finished");
            icon_gallery_active = false;
        } else if (!strcmp(line, "icon-probe")) {
            os_appearance_icon_t icon;
            bool found = os_appearance_icon_find("nf-md-wifi", &icon);
            bool prepared = found && os_font_icon_prepare(&icon);
            bool drawn = prepared &&
                os_font_icon_draw_probe(&icon, 48, 0xFFFF, 0x0000);
            printf("icon-probe nf-md-wifi U+F05A9 found=%d prepared=%d drawn=%d; "
                   "48px white on black, inspect the physical display\n",
                   found, prepared, drawn);
        } else if (!strcmp(line, "icon-probe-export")) {
            FILE *f = fopen("/littlefs/icon-probe.ppm", "rb");
            if (!f) {
                printf("Run icon-probe first; PPM export is not available.\n");
            } else {
                uint8_t buf[256];
                size_t n;
                printf("ICON-PROBE-PPM-HEX-BEGIN\n");
                while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
                    for (size_t i = 0; i < n; ++i) printf("%02x", buf[i]);
                    putchar('\n');
                }
                fclose(f);
                (void)unlink("/littlefs/icon-probe.ppm");
                printf("ICON-PROBE-PPM-HEX-END\n");
            }
        } else if (!strcmp(line, "brownout-demo")) {
            printf("Showing brownout warning for five seconds; no voltage fault is simulated.\n");
            warning_demo_active = true;
            vTaskDelay(pdMS_TO_TICKS(100));
            draw_brownout_warning();
            vTaskDelay(pdMS_TO_TICKS(5000));
            printf("Brownout warning demo complete; rebooting normally.\n");
            esp_restart();
        } else if (!strcmp(line, "statusbar-demo")) {
            const int states[] = {
                OS_NETWORK_CONNECTING, OS_NETWORK_CONNECTED, OS_NETWORK_DISCONNECTED,
            };
            const char *labels[] = {"connecting", "connected", "disconnected"};
            for (size_t i = 0; i < 3; ++i) {
                statusbar_test_mode = states[i];
                printf("Showing Wi-Fi status: %s\n", labels[i]);
                vTaskDelay(pdMS_TO_TICKS(2500));
            }
            statusbar_test_mode = -1;
            printf("Restored live Wi-Fi status.\n");
        } else if (!strcmp(line, "assets")) {
            printf("manifest=%s\n",
                   cfg->appearance_manifest_url[0] ? cfg->appearance_manifest_url : "(missing)");
#endif
        } else if (*line) printf("Unknown command. Type help.\n");
    }
}

void app_main(void)
{
    esp_log_level_set("*", ESP_LOG_WARN);
    boot_reset_reason = esp_reset_reason();
    os_time_init();
    ESP_LOGI(TAG, "reset reason: %s (%d)", reset_reason_name(boot_reset_reason),
             (int)boot_reset_reason);
    // Filesystem, font cache and UI buffers are initialized in separate tasks;
    // keep the ESP-IDF main task's default stack out of the large UI call path.
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS init failed: %s", esp_err_to_name(err));
        while (1) vTaskDelay(pdMS_TO_TICKS(1000));
    }
    TaskHandle_t app_task = NULL;
    xTaskCreate(app_worker_task, "essos_app", 12288, NULL, 5, &app_task);
    if (app_task) vTaskDelete(NULL);
    ESP_LOGE(TAG, "could not create application worker task");
    for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
}

static void app_worker_task(void *arg)
{
    (void)arg;
    log_stack_watermark("boot-enter");
    ESP_ERROR_CHECK(os_display_init());
    if (boot_reset_reason == ESP_RST_BROWNOUT) {
        draw_brownout_warning();
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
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
    log_stack_watermark("filesystem-config-loaded");
    if (!os_timezone_apply(config.timezone)) {
        ESP_LOGW(TAG, "unsupported timezone; using Etc/UTC");
        strlcpy(config.timezone, "Etc/UTC", sizeof(config.timezone));
        (void)os_timezone_apply(config.timezone);
    }
    ESP_LOGI(TAG, "timezone: %s", config.timezone);
    os_appearance_init(&config);
    os_font_init();
    os_appearance_t appearance;
    os_appearance_get(&appearance);
    os_font_load_cached(&appearance);
    ESP_LOGI(TAG, "provisioning method: %u", (unsigned)config.install_method);
    ESP_LOGI(TAG, "Esspressive OS v0.0.1 starting (GC9A01 240x240)");
    (void)os_network_start(&config);
    log_stack_watermark("wifi-started");
    os_wallpaper_start();
    os_wallpaper_refresh_appearance(&config);
    esp_err_t ota_confirm_err = esp_ota_mark_app_valid_cancel_rollback();
    if (ota_confirm_err != ESP_OK && ota_confirm_err != ESP_ERR_NOT_FOUND)
        ESP_LOGW(TAG, "could not confirm healthy OTA image (%s)",
                 esp_err_to_name(ota_confirm_err));
    xTaskCreate(serial_command_task, "serial_cmd", 8192, &config, 3, NULL);
    while (1) {
        static unsigned render_count;
        static int64_t last_debug_metrics;
        if (++render_count % 30 == 0) log_stack_watermark("normal-render");
        int64_t ui_start = esp_timer_get_time();
#ifdef ESSOS_DEV_DIAGNOSTICS
        if (clock_sweep_requested) {
            clock_sweep_requested = false;
            os_appearance_get(&appearance);
            int rendered = 0;
            for (int hour = 0; hour < 24; ++hour) {
                for (int minute = 0; minute < 60; ++minute) {
                    char clock[9];
                    os_clock_format(clock, hour, minute, false);
                    if (render_clock_group(clock, hour, true, &appearance)) ++rendered;
                    vTaskDelay(1);
                }
            }
            printf("Clock sweep: %d/1440 12-hour minute combinations rendered\n", rendered);
            previous_clock[0] = 0;
        }
#endif
        if (!icon_gallery_active) render_home(&config);
        int64_t render_us = esp_timer_get_time() - ui_start;
        int64_t now_us = esp_timer_get_time();
        if (serial_debug_mode && now_us - last_debug_metrics >= 5000000) {
            last_debug_metrics = now_us;
            ESP_LOGI(TAG, "debug metrics render=%lld us heap=%u min_heap=%u network=%d stack_free=%u",
                     render_us, (unsigned)esp_get_free_heap_size(),
                     (unsigned)esp_get_minimum_free_heap_size(),
                     (int)os_network_status(),
                     (unsigned)uxTaskGetStackHighWaterMark(NULL));
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
#endif
