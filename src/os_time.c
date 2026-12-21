#include "os_time.h"

#include <stdint.h>
#include <sys/time.h>

#include "esp_timer.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"

#define VALID_EPOCH_SECONDS 1577836800LL /* 2020-01-01 UTC */

static const char *TAG = "timekeeper";
static portMUX_TYPE time_lock = portMUX_INITIALIZER_UNLOCKED;
static int64_t utc_anchor_us;
static int64_t monotonic_anchor_us;
static int64_t last_sync_utc_us;
static bool clock_valid;

static int64_t monotonic_now_us(void)
{
    return esp_timer_get_time();
}

void os_time_init(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    int64_t utc_us = (int64_t)tv.tv_sec * 1000000 + tv.tv_usec;
    portENTER_CRITICAL(&time_lock);
    clock_valid = tv.tv_sec >= VALID_EPOCH_SECONDS;
    utc_anchor_us = utc_us;
    monotonic_anchor_us = monotonic_now_us();
    last_sync_utc_us = 0;
    portEXIT_CRITICAL(&time_lock);
}

void os_time_note_sync(struct timeval *utc)
{
    if (!utc || utc->tv_sec < VALID_EPOCH_SECONDS) return;
    portENTER_CRITICAL(&time_lock);
    utc_anchor_us = (int64_t)utc->tv_sec * 1000000 + utc->tv_usec;
    monotonic_anchor_us = monotonic_now_us();
    last_sync_utc_us = utc_anchor_us;
    clock_valid = true;
    portEXIT_CRITICAL(&time_lock);
    struct tm tm;
    char stamp[24] = "unknown";
    if (gmtime_r(&utc->tv_sec, &tm))
        strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%SZ", &tm);
    ESP_LOGI(TAG, "NTP synchronised; UTC=%s", stamp);
}

bool os_time_get_utc(time_t *utc)
{
    if (!utc) return false;
    int64_t now = monotonic_now_us();
    int64_t value;
    bool valid;
    portENTER_CRITICAL(&time_lock);
    valid = clock_valid;
    value = utc_anchor_us + (now - monotonic_anchor_us);
    portEXIT_CRITICAL(&time_lock);
    if (!valid) return false;
    *utc = (time_t)(value / 1000000);
    return true;
}

bool os_time_get_last_sync(time_t *utc)
{
    if (!utc) return false;
    int64_t value;
    portENTER_CRITICAL(&time_lock);
    value = last_sync_utc_us;
    portEXIT_CRITICAL(&time_lock);
    if (!value) return false;
    *utc = (time_t)(value / 1000000);
    return true;
}
