#pragma once

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    const char *name;
    const char *posix;
} os_timezone_entry_t;

const os_timezone_entry_t *os_timezone_find(const char *iana_name);
size_t os_timezone_count(void);
const os_timezone_entry_t *os_timezone_at(size_t index);
bool os_timezone_apply(const char *iana_name);
