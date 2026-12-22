#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "os_clock_group.h"

typedef struct {
    char ch;
    int ink_x;
    int ink_end;
    int advance;
} glyph_t;

// Tight alpha bounds and advances extracted from the published BMF batches.
static const glyph_t clock_glyphs[] = {
    {'0',2,29,33}, {'1',2,24,33}, {'2',2,30,33}, {'3',1,29,33},
    {'4',1,30,33}, {'5',2,29,33}, {'6',2,29,33}, {'7',1,32,33},
    {'8',1,30,33}, {'9',1,30,33}, {':',10,21,33},
};
static const glyph_t meridiem_glyphs[] = {
    {'A',0,8,8}, {'M',0,8,8}, {'P',0,8,8},
};

static const glyph_t *find(const glyph_t *glyphs, size_t count, char ch)
{
    for (size_t i = 0; i < count; ++i)
        if (glyphs[i].ch == ch) return &glyphs[i];
    return NULL;
}

static os_clock_ink_t measure(const char *text, const glyph_t *glyphs, size_t count)
{
    int pen = 0, left = 0x7fffffff, right = -0x7fffffff;
    for (; *text; ++text) {
        const glyph_t *glyph = find(glyphs, count, *text);
        assert(glyph);
        if (pen + glyph->ink_x < left) left = pen + glyph->ink_x;
        if (pen + glyph->ink_end > right) right = pen + glyph->ink_end;
        pen += glyph->advance;
    }
    return (os_clock_ink_t){left, right - left};
}

int main(void)
{
    unsigned tested = 0;
    for (int hour = 0; hour < 24; ++hour) {
        for (int minute = 0; minute < 60; ++minute) {
            char clock[6], meridiem[3];
            snprintf(clock, sizeof(clock), "%02d:%02d",
                     hour % 12 ? hour % 12 : 12, minute);
            snprintf(meridiem, sizeof(meridiem), "%s", hour < 12 ? "AM" : "PM");
            os_clock_ink_t clock_ink = measure(
                clock, clock_glyphs, sizeof(clock_glyphs) / sizeof(clock_glyphs[0]));
            os_clock_ink_t meridiem_ink = measure(
                meridiem, meridiem_glyphs,
                sizeof(meridiem_glyphs) / sizeof(meridiem_glyphs[0]));

            for (int requested = 4; requested <= 32; requested += 4) {
                int clock_center, meridiem_center;
                int gap = os_clock_group_layout(120, requested, clock_ink,
                    meridiem_ink, &clock_center, &meridiem_center);
                int clock_left = clock_center + clock_ink.x;
                int clock_right = clock_left + clock_ink.w;
                int meridiem_left = meridiem_center + meridiem_ink.x;
                int meridiem_right = meridiem_left + meridiem_ink.w;
                assert(gap >= 8);
                assert(meridiem_left - clock_right == (requested < 8 ? 8 : requested));
                assert(clock_left + (meridiem_right - clock_left) / 2 == 120);
            }
            ++tested;
        }
    }
    assert(tested == 1440);
    puts("1440 12-hour minute combinations passed visible-edge spacing and centering checks");
    return 0;
}
