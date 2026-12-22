#pragma once

typedef struct {
    int x;
    int w;
} os_clock_ink_t;

// Input ink boxes are measured with center_x=0. The returned centers place
// their visible edges around group_center with at least an eight-pixel gap.
int os_clock_group_layout(int group_center, int requested_spacing,
                          os_clock_ink_t clock, os_clock_ink_t meridiem,
                          int *clock_center, int *meridiem_center);
