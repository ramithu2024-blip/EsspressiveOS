#include "os_timezone.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

// ESP-IDF's compact newlib has POSIX TZ rules, not a full tzdata database.
// Keep the supported IANA set explicit and map each name to current rules.
static const os_timezone_entry_t timezones[] = {
    {"Etc/UTC", "UTC0"},
    {"America/Anchorage", "AKST9AKDT,M3.2.0/2,M11.1.0/2"},
    {"America/Chicago", "CST6CDT,M3.2.0/2,M11.1.0/2"},
    {"America/Denver", "MST7MDT,M3.2.0/2,M11.1.0/2"},
    {"America/Los_Angeles", "PST8PDT,M3.2.0/2,M11.1.0/2"},
    {"America/Mexico_City", "CST6"},
    {"America/New_York", "EST5EDT,M3.2.0/2,M11.1.0/2"},
    {"America/Phoenix", "MST7"},
    {"America/Sao_Paulo", "BRT3"},
    {"America/Toronto", "EST5EDT,M3.2.0/2,M11.1.0/2"},
    {"America/Vancouver", "PST8PDT,M3.2.0/2,M11.1.0/2"},
    {"Asia/Bangkok", "ICT-7"},
    {"Asia/Dubai", "GST-4"},
    {"Asia/Hong_Kong", "HKT-8"},
    {"Asia/Kathmandu", "NPT-5:45"},
    {"Asia/Kolkata", "IST-5:30"},
    {"Asia/Seoul", "KST-9"},
    {"Asia/Shanghai", "CST-8"},
    {"Asia/Singapore", "SGT-8"},
    {"Asia/Tokyo", "JST-9"},
    {"Australia/Adelaide", "ACST-9:30ACDT-10:30,M10.1.0/2,M4.1.0/3"},
    {"Australia/Brisbane", "AEST-10"},
    {"Australia/Perth", "AWST-8"},
    {"Australia/Sydney", "AEST-10AEDT,M10.1.0/2,M4.1.0/3"},
    {"Europe/Berlin", "CET-1CEST,M3.5.0/2,M10.5.0/3"},
    {"Europe/Dublin", "GMT0IST,M3.5.0/1,M10.5.0/2"},
    {"Europe/Helsinki", "EET-2EEST,M3.5.0/3,M10.5.0/4"},
    {"Europe/London", "GMT0BST,M3.5.0/1,M10.5.0/2"},
    {"Europe/Moscow", "MSK-3"},
    {"Europe/Paris", "CET-1CEST,M3.5.0/2,M10.5.0/3"},
    {"Europe/Reykjavik", "GMT0"},
    {"Africa/Johannesburg", "SAST-2"},
    {"Pacific/Auckland", "NZST-12NZDT,M9.5.0/2,M4.1.0/3"},
    {"Pacific/Honolulu", "HST10"},
};

const os_timezone_entry_t *os_timezone_find(const char *iana_name)
{
    if (!iana_name || !*iana_name) return NULL;
    for (size_t i = 0; i < sizeof(timezones) / sizeof(timezones[0]); ++i)
        if (!strcmp(iana_name, timezones[i].name)) return &timezones[i];
    // Read-only compatibility for installations saved before IANA names.
    if (!strcmp(iana_name, "UTC0")) return &timezones[0];
    return NULL;
}

size_t os_timezone_count(void)
{
    return sizeof(timezones) / sizeof(timezones[0]);
}

const os_timezone_entry_t *os_timezone_at(size_t index)
{
    return index < os_timezone_count() ? &timezones[index] : NULL;
}

bool os_timezone_apply(const char *iana_name)
{
    const os_timezone_entry_t *zone = os_timezone_find(iana_name);
    if (!zone || setenv("TZ", zone->posix, 1) != 0) return false;
    tzset();
    return true;
}
