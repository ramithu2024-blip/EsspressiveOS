#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 240
#define H 240
#define STRIP_ROWS 8

typedef struct { int x, y, w, h; } rect_t;
typedef struct {
    rect_t rect;
    const uint8_t *alpha;
    int w, h;
    uint16_t color;
} layer_t;

static uint16_t framebuffer[W * H];
static uint16_t strip[W * STRIP_ROWS];
static uint16_t wallpaper[W * H];

static uint16_t blend(uint16_t bg, uint16_t fg, unsigned a)
{
    unsigned br = (bg >> 11) & 31, bgc = (bg >> 5) & 63, bb = bg & 31;
    unsigned fr = (fg >> 11) & 31, fgc = (fg >> 5) & 63, fb = fg & 31;
    unsigned inv = 15 - a;
    return (uint16_t)((((fr*a + br*inv + 7)/15) << 11) |
                      (((fgc*a + bgc*inv + 7)/15) << 5) |
                      ((fb*a + bb*inv + 7)/15));
}

static rect_t unite(rect_t a, rect_t b)
{
    int x = a.x < b.x ? a.x : b.x, y = a.y < b.y ? a.y : b.y;
    int r = a.x+a.w > b.x+b.w ? a.x+a.w : b.x+b.w;
    int d = a.y+a.h > b.y+b.h ? a.y+a.h : b.y+b.h;
    return (rect_t){x,y,r-x,d-y};
}

static void paint(uint16_t *pixels, rect_t bounds, const layer_t *l)
{
    for (int y = 0; y < l->h; ++y)
        for (int x = 0; x < l->w; ++x) {
            int dx = l->rect.x + x, dy = l->rect.y + y;
            if (dx < bounds.x || dy < bounds.y ||
                dx >= bounds.x+bounds.w || dy >= bounds.y+bounds.h) continue;
            unsigned a = l->alpha[y*l->w+x];
            if (a)
                pixels[(dy-bounds.y)*bounds.w + dx-bounds.x] =
                    blend(pixels[(dy-bounds.y)*bounds.w + dx-bounds.x],
                          l->color, a);
        }
}

static void update(rect_t dirty, const layer_t *layers, size_t count)
{
    for (int y=dirty.y; y<dirty.y+dirty.h; y+=STRIP_ROWS) {
        int rows = dirty.y+dirty.h-y;
        if (rows > STRIP_ROWS) rows=STRIP_ROWS;
        rect_t r={dirty.x,y,dirty.w,rows};
        for(int yy=0;yy<rows;++yy)
            memcpy(strip+yy*r.w, wallpaper+(y+yy)*W+r.x,
                   (size_t)r.w*sizeof(uint16_t));
        for(size_t i=0;i<count;++i) paint(strip,r,&layers[i]);
        for(int yy=0;yy<rows;++yy)
            memcpy(framebuffer+(y+yy)*W+r.x,strip+yy*r.w,
                   (size_t)r.w*sizeof(uint16_t));
    }
}

static void full_reference(uint16_t *out, const layer_t *layers, size_t n)
{
    memcpy(out, wallpaper, sizeof(wallpaper));
    rect_t screen={0,0,W,H};
    for(size_t i=0;i<n;++i) paint(out,screen,&layers[i]);
}

static void check_equal(const layer_t *layers,size_t n,rect_t dirty)
{
    update(dirty,layers,n);
    uint16_t expected[W*H];
    full_reference(expected,layers,n);
    assert(memcmp(framebuffer,expected,sizeof(expected))==0);
}

static void export_ppm(const char *path)
{
    FILE *f=fopen(path,"wb"); assert(f);
    fprintf(f,"P6\n%d %d\n255\n",W,H);
    for(size_t i=0;i<W*H;++i) {
        uint16_t p=framebuffer[i];
        uint8_t rgb[3]={
            (uint8_t)((((p>>11)&31)*255+15)/31),
            (uint8_t)((((p>>5)&63)*255+31)/63),
            (uint8_t)(((p&31)*255+15)/31)};
        assert(fwrite(rgb,1,3,f)==3);
    }
    assert(fclose(f)==0);
}

int main(void)
{
    static uint8_t clock_a[12*4], clock_b[12*4], meridiem_am[7*4],
                   meridiem_pm[7*4], date_mask[15*3], icon_mask[4*4];
    for(size_t i=0;i<sizeof(wallpaper)/sizeof(wallpaper[0]);++i)
        wallpaper[i]=(uint16_t)(0x2104u+(i*31u)%0x9cf7u);
    memset(clock_a,0, sizeof(clock_a)); memset(clock_b,0,sizeof(clock_b));
    memset(meridiem_am,0,sizeof(meridiem_am));
    memset(meridiem_pm,0,sizeof(meridiem_pm));
    memset(date_mask,0,sizeof(date_mask)); memset(icon_mask,0,sizeof(icon_mask));
    for(int i=0;i<48;++i) {
        clock_a[i]=(i%5==0)?4:15;
        clock_b[i]=(i%7==0)?0:15;
    }
    for(int i=0;i<28;++i) { meridiem_am[i]=(i%3)?15:6; meridiem_pm[i]=(i%4)?15:9; }
    for(int i=0;i<45;++i) date_mask[i]=(i%4)?12:0;
    for(int i=0;i<16;++i) icon_mask[i]=(i%2)?15:0;
    layer_t group[3]={
        {{92,25,12,4},clock_a,12,4,0xffff},
        {{99,27,7,4},meridiem_am,7,4,0xffe0},
        {{95,53,15,3},date_mask,15,3,0x07ff}
    };
    uint16_t reference[W*H];
    memcpy(framebuffer,wallpaper,sizeof(framebuffer));
    update(group[0].rect,group,1);
    update(group[1].rect,group+1,1); // Former per-element wallpaper restore.
    full_reference(reference,group,2);
    assert(memcmp(framebuffer,reference,sizeof(reference))!=0);

    memcpy(framebuffer,wallpaper,sizeof(framebuffer));
    rect_t prior=unite(group[0].rect,group[1].rect);
    // Initial draw and capture.
    check_equal(group,3,unite(prior,group[2].rect));
    export_ppm("/tmp/opencode/clock-compositor-initial.ppm");

    // Minute update with old/new clock ink overlapping the AM background area.
    layer_t next[3]={group[0],group[1],group[2]};
    next[0].alpha=clock_b; next[0].color=0xf800;
    rect_t minute_dirty=unite(prior,next[0].rect);
    check_equal(next,3,unite(minute_dirty,next[2].rect));
    export_ppm("/tmp/opencode/clock-compositor-minute.ppm");

    // AM->PM transition: shared redraw must reapply digits after wallpaper.
    next[1].alpha=meridiem_pm; next[1].color=0x07e0;
    check_equal(next,3,unite(unite(prior,next[0].rect),next[1].rect));
    export_ppm("/tmp/opencode/clock-compositor-ampm.ppm");

    // Wallpaper replacement invalidates all old rendered pixels.
    for(size_t i=0;i<sizeof(wallpaper)/sizeof(wallpaper[0]);++i)
        wallpaper[i]=(uint16_t)(0x4208u+(i*17u)%0x7befu);
    check_equal(next,3,(rect_t){0,0,W,H});
    export_ppm("/tmp/opencode/clock-compositor-wallpaper.ppm");

    // Status icon update remains transparent: zero-alpha pixels reveal wallpaper.
    layer_t status={ {96,26,4,4},icon_mask,4,4,0xffff };
    layer_t all[4]={next[0],next[1],next[2],status};
    check_equal(all,4,(rect_t){90,20,24,40});
    puts("clock compositor regression passed: initial, minute, AM/PM, wallpaper, status icon");
    return 0;
}
