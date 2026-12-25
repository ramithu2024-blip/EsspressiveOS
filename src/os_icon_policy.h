#pragma once

#include <stdbool.h>
#include <string.h>

static inline bool os_appearance_icon_is_persistent(const char *name)
{
    return name && (!strcmp(name, "nf-md-wifi_sync") ||
                    !strcmp(name, "nf-md-wifi_alert") ||
                    !strcmp(name, "nf-md-wifi_cog"));
}
