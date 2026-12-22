#include "os_clock_group.h"

int os_clock_group_layout(int group_center, int requested_spacing,
                          os_clock_ink_t clock, os_clock_ink_t meridiem,
                          int *clock_center, int *meridiem_center)
{
    if (!clock_center || !meridiem_center || clock.w <= 0 || meridiem.w <= 0)
        return -1;
    int spacing = requested_spacing < 8 ? 8 : requested_spacing;
    int total = clock.w + spacing + meridiem.w;
    int left = group_center - total / 2;
    int meridiem_left = left + clock.w + spacing;
    *clock_center = left - clock.x;
    *meridiem_center = meridiem_left - meridiem.x;
    return spacing;
}
