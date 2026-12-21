#pragma once

#include <stdbool.h>
#include <time.h>
#include <sys/time.h>

void os_time_init(void);
bool os_time_get_utc(time_t *utc);
bool os_time_get_last_sync(time_t *utc);
void os_time_note_sync(struct timeval *utc);
