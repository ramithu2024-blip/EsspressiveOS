#define _GNU_SOURCE
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../src/os_timezone.h"

static time_t utc(int year, int month, int day, int hour, int minute)
{
    struct tm tm = {
        .tm_year = year - 1900, .tm_mon = month - 1, .tm_mday = day,
        .tm_hour = hour, .tm_min = minute,
    };
    return timegm(&tm);
}

static struct tm local_at(const char *zone, time_t timestamp)
{
    assert(os_timezone_apply(zone));
    struct tm result;
    assert(localtime_r(&timestamp, &result));
    return result;
}

int main(void)
{
    for (size_t i = 0; i < os_timezone_count(); ++i) {
        const os_timezone_entry_t *entry = os_timezone_at(i);
        assert(entry && os_timezone_find(entry->name));
        assert(os_timezone_apply(entry->name));
        time_t probe = utc(2026, 6, 1, 12, 0);
        struct tm local;
        assert(localtime_r(&probe, &local));
    }
    assert(!os_timezone_find("Mars/Olympus_Mons"));

    // Sydney starts DST at 2026-10-03 16:00 UTC: 01:59 -> 03:00.
    struct tm t = local_at("Australia/Sydney", utc(2026, 10, 3, 15, 59));
    assert(t.tm_mon == 9 && t.tm_mday == 4 && t.tm_hour == 1 &&
           t.tm_min == 59 && t.tm_isdst == 0);
    t = local_at("Australia/Sydney", utc(2026, 10, 3, 16, 0));
    assert(t.tm_mon == 9 && t.tm_mday == 4 && t.tm_hour == 3 &&
           t.tm_min == 0 && t.tm_isdst > 0);

    // Sydney ends DST at 2026-04-04 16:00 UTC: 02:59 -> 02:00.
    t = local_at("Australia/Sydney", utc(2026, 4, 4, 15, 59));
    assert(t.tm_mon == 3 && t.tm_mday == 5 && t.tm_hour == 2 &&
           t.tm_min == 59 && t.tm_isdst > 0);
    t = local_at("Australia/Sydney", utc(2026, 4, 4, 16, 0));
    assert(t.tm_mon == 3 && t.tm_mday == 5 && t.tm_hour == 2 &&
           t.tm_min == 0 && t.tm_isdst == 0);

    // New York uses the northern-hemisphere rules: 01:59 -> 03:00.
    t = local_at("America/New_York", utc(2026, 3, 8, 6, 59));
    assert(t.tm_hour == 1 && t.tm_min == 59 && t.tm_isdst == 0);
    t = local_at("America/New_York", utc(2026, 3, 8, 7, 0));
    assert(t.tm_hour == 3 && t.tm_min == 0 && t.tm_isdst > 0);

    t = local_at("Asia/Kolkata", utc(2026, 1, 1, 0, 0));
    assert(t.tm_hour == 5 && t.tm_min == 30 && t.tm_isdst == 0);
    puts("Timezone mappings and simulated DST transitions passed.");
    return 0;
}
