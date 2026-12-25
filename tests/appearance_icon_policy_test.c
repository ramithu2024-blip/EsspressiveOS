#include <stdio.h>

#include "os_icon_policy.h"

int main(void)
{
    static const struct {
        const char *name;
        bool persistent;
    } cases[] = {
        {"nf-md-wifi", false},
        {"nf-md-wifi_lock", false},
        {"nf-md-wifi_lock_open", false},
        {"nf-md-wifi_sync", true},
        {"nf-md-wifi_alert", true},
        {"nf-md-wifi_cog", true},
        {"nf-md-connection", false},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        bool actual = os_appearance_icon_is_persistent(cases[i].name);
        if (actual != cases[i].persistent) {
            fprintf(stderr, "%s persistence mismatch: got %d, expected %d\n",
                    cases[i].name, actual, cases[i].persistent);
            return 1;
        }
    }
    if (os_appearance_icon_is_persistent(NULL)) {
        fputs("null icon name must not be persistent\n", stderr);
        return 1;
    }
    puts("Firmware icon cache policy passed.");
    return 0;
}
