#define _GNU_SOURCE
#include <fcntl.h>
#include <linux/fb.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static const unsigned char FONT[95][16] = {
{0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
{0,0,24,60,60,60,24,24,24,0,24,24,0,0,0,0},
{0,0,102,102,102,36,0,0,0,0,0,0,0,0,0,0},
{0,0,0,108,108,254,108,108,108,254,108,108,0,0,0,0},
{24,24,124,198,194,192,124,6,6,134,198,124,24,24,0,0},
{0,0,0,0,194,198,12,24,48,96,198,134,0,0,0,0},
{0,0,56,108,108,56,118,220,204,204,204,118,0,0,0,0},
{0,0,48,48,48,96,0,0,0,0,0,0,0,0,0,0},
{0,0,12,24,48,48,48,48,48,48,24,12,0,0,0,0},
{0,0,48,24,12,12,12,12,12,12,24,48,0,0,0,0},
{0,0,0,0,0,102,60,255,60,102,0,0,0,0,0,0},
{0,0,0,0,0,24,24,126,24,24,0,0,0,0,0,0},
{0,0,0,0,0,0,0,0,0,24,24,24,48,0,0,0},
{0,0,0,0,0,0,0,254,0,0,0,0,0,0,0,0},
{0,0,0,0,0,0,0,0,0,0,24,24,0,0,0,0},
{0,0,0,2,6,12,24,48,96,192,128,0,0,0,0,0},
{0,0,124,198,206,222,246,230,198,198,198,124,0,0,0,0},
{0,0,24,56,120,24,24,24,24,24,24,126,0,0,0,0},
{0,0,124,198,6,12,24,48,96,192,198,254,0,0,0,0},
{0,0,124,198,6,6,60,6,6,6,198,124,0,0,0,0},
{0,0,12,28,60,108,204,254,12,12,12,30,0,0,0,0},
{0,0,254,192,192,192,252,6,6,6,198,124,0,0,0,0},
{0,0,56,96,192,192,252,198,198,198,198,124,0,0,0,0},
{0,0,254,198,6,6,12,24,48,48,48,48,0,0,0,0},
{0,0,124,198,198,198,124,198,198,198,198,124,0,0,0,0},
{0,0,124,198,198,198,126,6,6,6,12,120,0,0,0,0},
{0,0,0,0,24,24,0,0,0,24,24,0,0,0,0,0},
{0,0,0,0,24,24,0,0,0,24,24,48,0,0,0,0},
{0,0,0,6,12,24,48,96,48,24,12,6,0,0,0,0},
{0,0,0,0,0,0,126,0,0,126,0,0,0,0,0,0},
{0,0,0,96,48,24,12,6,12,24,48,96,0,0,0,0},
{0,0,124,198,198,12,24,24,24,0,24,24,0,0,0,0},
{0,0,124,198,198,222,222,222,220,192,192,124,0,0,0,0},
{0,0,16,56,108,198,198,254,198,198,198,198,0,0,0,0},
{0,0,252,102,102,102,124,102,102,102,102,252,0,0,0,0},
{0,0,60,102,194,192,192,192,192,194,102,60,0,0,0,0},
{0,0,248,108,102,102,102,102,102,102,108,248,0,0,0,0},
{0,0,254,102,98,104,120,104,96,98,102,254,0,0,0,0},
{0,0,254,102,98,104,120,104,96,96,96,240,0,0,0,0},
{0,0,60,102,194,192,192,222,198,198,102,58,0,0,0,0},
{0,0,198,198,198,198,254,198,198,198,198,198,0,0,0,0},
{0,0,60,24,24,24,24,24,24,24,24,60,0,0,0,0},
{0,0,30,12,12,12,12,12,204,204,204,120,0,0,0,0},
{0,0,230,102,102,108,120,120,108,102,102,230,0,0,0,0},
{0,0,240,96,96,96,96,96,96,98,102,254,0,0,0,0},
{0,0,198,238,254,254,214,198,198,198,198,198,0,0,0,0},
{0,0,198,230,246,254,222,206,198,198,198,198,0,0,0,0},
{0,0,124,198,198,198,198,198,198,198,198,124,0,0,0,0},
{0,0,252,102,102,102,124,96,96,96,96,240,0,0,0,0},
{0,0,124,198,198,198,198,198,198,214,222,124,12,14,0,0},
{0,0,252,102,102,102,124,108,102,102,102,230,0,0,0,0},
{0,0,124,198,198,96,56,12,6,198,198,124,0,0,0,0},
{0,0,126,126,90,24,24,24,24,24,24,60,0,0,0,0},
{0,0,198,198,198,198,198,198,198,198,198,124,0,0,0,0},
{0,0,198,198,198,198,198,198,198,108,56,16,0,0,0,0},
{0,0,198,198,198,198,214,214,214,254,238,108,0,0,0,0},
{0,0,198,198,108,124,56,56,124,108,198,198,0,0,0,0},
{0,0,102,102,102,102,60,24,24,24,24,60,0,0,0,0},
{0,0,254,198,134,12,24,48,96,194,198,254,0,0,0,0},
{0,0,60,48,48,48,48,48,48,48,48,60,0,0,0,0},
{0,0,0,128,192,224,112,56,28,14,6,2,0,0,0,0},
{0,0,60,12,12,12,12,12,12,12,12,60,0,0,0,0},
{16,56,108,198,0,0,0,0,0,0,0,0,0,0,0,0},
{0,0,0,0,0,0,0,0,0,0,0,0,0,255,0,0},
{0,48,48,24,0,0,0,0,0,0,0,0,0,0,0,0},
{0,0,0,0,0,120,12,124,204,204,204,118,0,0,0,0},
{0,0,224,96,96,120,108,102,102,102,102,124,0,0,0,0},
{0,0,0,0,0,124,198,192,192,192,198,124,0,0,0,0},
{0,0,28,12,12,60,108,204,204,204,204,118,0,0,0,0},
{0,0,0,0,0,124,198,254,192,192,198,124,0,0,0,0},
{0,0,56,108,100,96,240,96,96,96,96,240,0,0,0,0},
{0,0,0,0,0,118,204,204,204,204,204,124,12,204,120,0},
{0,0,224,96,96,108,118,102,102,102,102,230,0,0,0,0},
{0,0,24,24,0,56,24,24,24,24,24,60,0,0,0,0},
{0,0,6,6,0,14,6,6,6,6,6,102,102,60,0,0},
{0,224,96,96,102,108,120,120,108,102,230,0,0,0,0,0},
{0,56,24,24,24,24,24,24,24,24,60,0,0,0,0,0},
{0,0,0,0,236,254,214,214,214,214,198,0,0,0,0,0},
{0,0,0,0,220,102,102,102,102,102,102,0,0,0,0,0},
{0,0,0,0,124,198,198,198,198,198,124,0,0,0,0,0},
{0,0,0,0,220,102,102,102,102,102,124,96,96,240,0,0},
{0,0,0,0,118,204,204,204,204,204,124,12,12,30,0,0},
{0,0,0,0,220,118,102,96,96,96,240,0,0,0,0,0},
{0,0,0,0,124,198,96,56,12,198,124,0,0,0,0,0},
{0,16,48,48,252,48,48,48,48,54,28,0,0,0,0,0},
{0,0,0,0,204,204,204,204,204,204,118,0,0,0,0,0},
{0,0,0,0,198,198,198,198,198,108,56,0,0,0,0,0},
{0,0,0,0,198,198,214,214,214,254,108,0,0,0,0,0},
{0,0,0,0,198,108,56,56,56,108,198,0,0,0,0,0},
{0,0,0,0,198,198,198,198,198,198,126,6,12,248,0,0},
{0,0,0,0,254,204,24,48,96,198,254,0,0,0,0,0},
{0,14,24,24,24,112,24,24,24,24,14,0,0,0,0,0},
{0,24,24,24,24,0,24,24,24,24,24,0,0,0,0,0},
{0,112,24,24,24,14,24,24,24,24,112,0,0,0,0,0},
{0,118,220,0,0,0,0,0,0,0,0,0,0,0,0,0}
};

struct fb {
    int fd;
    uint8_t *mm;
    size_t mapsz;
    struct fb_var_screeninfo v;
    struct fb_fix_screeninfo f;
    int cols, rows, curx, cury;
    int scale;
};

static uint32_t px(const struct fb *fb, uint8_t r, uint8_t g, uint8_t b) {
    if (fb->v.bits_per_pixel == 32)
        return ((uint32_t)r << fb->v.red.offset) | ((uint32_t)g << fb->v.green.offset) | ((uint32_t)b << fb->v.blue.offset);
    if (fb->v.bits_per_pixel == 16) {
        uint32_t rr = r * ((1u<<fb->v.red.length)-1) / 255;
        uint32_t gg = g * ((1u<<fb->v.green.length)-1) / 255;
        uint32_t bb = b * ((1u<<fb->v.blue.length)-1) / 255;
        return (rr<<fb->v.red.offset)|(gg<<fb->v.green.offset)|(bb<<fb->v.blue.offset);
    }
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
}

static void putpx(struct fb *fb, int x, int y, uint32_t c) {
    if (x < 0 || y < 0 || x >= (int)fb->v.xres || y >= (int)fb->v.yres) return;
    size_t off = (size_t)y * fb->f.line_length + (size_t)x * (fb->v.bits_per_pixel/8);
    uint8_t *p = fb->mm + off;
    if (fb->v.bits_per_pixel == 32) { *(uint32_t*)p = c; }
    else if (fb->v.bits_per_pixel == 24) { p[0]=c; p[1]=c>>8; p[2]=c>>16; }
    else if (fb->v.bits_per_pixel == 16) { *(uint16_t*)p = (uint16_t)c; }
}

static void fill_rect(struct fb *fb, int x, int y, int w, int h, uint32_t c) {
    for (int yy=y; yy<y+h; yy++)
        for (int xx=x; xx<x+w; xx++) putpx(fb,xx,yy,c);
}

static void scroll_up(struct fb *fb, int lines, uint32_t bg) {
    int rowh = 16 * fb->scale;
    int pixels = lines * rowh;
    int h = (int)fb->v.yres;
    int wbytes = (int)fb->f.line_length;
    if (pixels <= 0 || pixels >= h) return;
    memmove(fb->mm, fb->mm + (size_t)pixels * wbytes, (size_t)(h-pixels) * wbytes);
    fill_rect(fb, 0, h-pixels, fb->v.xres, pixels, bg);
}

static void draw_char(struct fb *fb, int col, int row, char ch, uint32_t fg, uint32_t bg) {
    int s = fb->scale;
    int x0 = col*8*s, y0 = row*16*s;
    unsigned const char *glyph = (unsigned const char*)FONT[0];
    if ((unsigned char)ch >= 32 && (unsigned char)ch <= 126) glyph = FONT[(unsigned char)ch-32];
    for (int y=0;y<16;y++) {
        unsigned char bits = glyph[y];
        for (int x=0;x<8;x++) {
            uint32_t c = (bits & (0x80>>x)) ? fg : bg;
            for (int dy=0; dy<s; dy++)
                for (int dx=0; dx<s; dx++)
                    putpx(fb, x0+x*s+dx, y0+y*s+dy, c);
        }
    }
}

static void newline(struct fb *fb, uint32_t bg) {
    fb->curx = 0;
    fb->cury++;
    if (fb->cury >= fb->rows) { scroll_up(fb,1,bg); fb->cury = fb->rows-1; }
}

static void emit_char(struct fb *fb, char ch, uint32_t fg, uint32_t bg) {
    if (ch == '\n') { newline(fb,bg); return; }
    if (ch == '\r') { fb->curx = 0; return; }
    if (ch == '\t') { int n=4-(fb->curx%4); for(int i=0;i<n;i++) emit_char(fb,' ',fg,bg); return; }
    if ((unsigned char)ch < 32 || (unsigned char)ch > 126) ch = '?';
    if (fb->curx >= fb->cols) newline(fb,bg);
    draw_char(fb, fb->curx, fb->cury, ch, fg, bg);
    fb->curx++;
}

static void emit_str(struct fb *fb, const char *s, uint32_t fg, uint32_t bg) {
    for (; *s; s++) emit_char(fb, *s, fg, bg);
}

static int open_fb(struct fb *fb, const char *path) {
    int scale = fb->scale;
    memset(fb,0,sizeof(*fb));
    fb->scale = scale ? scale : 2;
    fb->fd = open(path, O_RDWR);
    if (fb->fd < 0) return -1;
    if (ioctl(fb->fd, FBIOGET_FSCREENINFO, &fb->f) < 0) { close(fb->fd); return -1; }
    if (ioctl(fb->fd, FBIOGET_VSCREENINFO, &fb->v) < 0) { close(fb->fd); return -1; }
    fb->mapsz = fb->f.line_length * fb->v.yres;
    fb->mm = mmap(NULL, fb->mapsz, PROT_READ|PROT_WRITE, MAP_SHARED, fb->fd, 0);
    if (fb->mm == MAP_FAILED) { close(fb->fd); return -1; }
    if (fb->scale < 1) fb->scale = 1;
    if (fb->scale > 4) fb->scale = 4;
    fb->cols = fb->v.xres / (8 * fb->scale);
    fb->rows = fb->v.yres / (16 * fb->scale);
    if (fb->cols > 256) fb->cols = 256;
    return 0;
}

int main(int argc, char **argv) {
    const char *fbpath = NULL;
    const char *follow = NULL;
    int scale = 2;
    for (int i=1;i<argc;i++) {
        if (!strcmp(argv[i],"-f") && i+1<argc) follow=argv[++i];
        else if (!strcmp(argv[i],"-d") && i+1<argc) fbpath=argv[++i];
        else if (!strcmp(argv[i],"-s") && i+1<argc) scale=atoi(argv[++i]);
    }
    if (scale < 1) scale = 1;
    if (scale > 4) scale = 4;
    const char *cands[] = {fbpath, "/dev/fb0", "/dev/graphics/fb0", NULL};
    struct fb fb;
    int ok=0;
    for (int i=0;cands[i];i++) { if(cands[i]) { memset(&fb,0,sizeof(fb)); fb.scale=scale; if(open_fb(&fb,cands[i])==0){fbpath=cands[i]; ok=1; break;} } }
    if (!ok) { fprintf(stderr,"fbcon-log: no framebuffer\n"); return 1; }
    uint32_t bg = px(&fb,0,0,0), fg = px(&fb,0,255,0);
    fill_rect(&fb,0,0,fb.v.xres,fb.v.yres,bg);
    char msg[256];
    snprintf(msg,sizeof(msg),"[fbcon-log] %s %dx%d@%dbpp ll=%d ro=%d go=%d bo=%d scale=%d\n",
             fbpath, fb.v.xres, fb.v.yres, fb.v.bits_per_pixel, fb.f.line_length,
             fb.v.red.offset, fb.v.green.offset, fb.v.blue.offset, fb.scale);
    fprintf(stderr,"%s",msg);
    emit_str(&fb,msg,fg,bg);
    msync(fb.mm,fb.mapsz,MS_SYNC);
    ioctl(fb.fd, FBIOPAN_DISPLAY, &fb.v);

    if (follow) {
        FILE *f = fopen(follow,"r");
        if (!f) { emit_str(&fb,"[fbcon-log] cannot open follow file\n",px(&fb,255,80,80),bg); }
        char line[1024];
        if (f) {
            while (fgets(line,sizeof(line),f)) emit_str(&fb,line,fg,bg);
        }
        for (;;) {
            if (!f) { f = fopen(follow,"r"); if (f) fseek(f,0,SEEK_END); }
            if (f && fgets(line,sizeof(line),f)) { emit_str(&fb,line,fg,bg); msync(fb.mm,fb.mapsz,MS_SYNC); continue; }
            clearerr(f);
            msync(fb.mm,fb.mapsz,MS_SYNC);
            usleep(250000);
        }
    } else {
        char buf[1024]; ssize_t n;
        while ((n=read(0,buf,sizeof(buf)))>0) { for(ssize_t i=0;i<n;i++) emit_char(&fb,buf[i],fg,bg); msync(fb.mm,fb.mapsz,MS_SYNC); }
    }
    return 0;
}
