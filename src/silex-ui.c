#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/fs.h>
#include <linux/gpio.h>
#include <linux/input.h>
#include <linux/kd.h>
#include <linux/reboot.h>
#include <pty.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/timerfd.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "font_ter16x32.h"

/* Colors (ARGB32) */
#define C_BG        0xff10141a
#define C_CARD      0xff1b222c
#define C_BORDER    0xff2d3848
#define C_ACCENT    0xff2ec27e
#define C_ACCENT_DK 0xff1b4d37
#define C_TEXT      0xffe8eef5
#define C_MUTED     0xff8b99ab
#define C_WARN      0xfff5c211
#define C_DANGER    0xffe01b24
#define C_KEY_BG    0xff262f3d
#define C_KEY_FN    0xff1e2530
#define C_KEY_ENT   0xff1c71d8
#define C_BLACK     0xff000000

enum view_state { VIEW_HOME = 0, VIEW_REBOOT, VIEW_TERM };

struct fb_ctx {
    int fd, tty_fd;
    uint8_t *back;
    size_t mapsz;
    struct fb_var_screeninfo v;
    struct fb_fix_screeninfo f;
    int w, h;
};

struct input_dev {
    int fd;
    int is_touch;
    int min_x, max_x, min_y, max_y;
    int cur_x, cur_y;
    int touching;
};

#define TERM_HIST 128
#define TERM_MAX_COLS 44
struct term_cell { char ch; uint32_t fg; };
struct term_ctx {
    int master_fd;
    pid_t pid;
    int cols, rows;
    int kb_visible;
    int kb_sym;    /* 0 = ABC, 1 = 123 */
    int ctrl_sticky, shift_sticky;
    struct term_cell lines[TERM_HIST][TERM_MAX_COLS];
    int head, count;
    int cur_col, cur_row;
    uint32_t cur_fg;
    int ansi_state;
    char ansi_buf[32];
    size_t ansi_len;
};

static struct fb_ctx g_fb;
static struct input_dev g_inputs[16];
static int g_ninputs = 0;
static enum view_state g_view = VIEW_HOME;
static int g_home_focus = 0;
static int g_reboot_focus = 0;
static int g_vol_up = 0, g_vol_dn = 0;
static struct term_ctx g_term;

static unsigned long long g_prev_tot = 0, g_prev_idle = 0;
static int g_cpu_pct = 0;

static uint32_t fb_px(uint32_t argb) {
    uint8_t r = (argb >> 16) & 0xff, g = (argb >> 8) & 0xff, b = argb & 0xff;
    if (g_fb.v.bits_per_pixel == 32) {
        uint32_t a = (g_fb.v.transp.length > 0) ? (0xffu << g_fb.v.transp.offset) : 0;
        return a | ((uint32_t)r << g_fb.v.red.offset) | ((uint32_t)g << g_fb.v.green.offset) | ((uint32_t)b << g_fb.v.blue.offset);
    }
    return argb;
}

static void fill_rect(int x, int y, int w, int h, uint32_t argb) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > g_fb.w) w = g_fb.w - x;
    if (y + h > g_fb.h) h = g_fb.h - y;
    if (w <= 0 || h <= 0) return;
    uint32_t c = fb_px(argb);
    for (int yy = y; yy < y + h; yy++) {
        uint32_t *row = (uint32_t *)(g_fb.back + (size_t)yy * g_fb.f.line_length) + x;
        for (int xx = 0; xx < w; xx++) row[xx] = c;
    }
}

static void draw_border(int x, int y, int w, int h, int t, uint32_t argb) {
    fill_rect(x, y, w, t, argb);
    fill_rect(x, y + h - t, w, t, argb);
    fill_rect(x, y, t, h, argb);
    fill_rect(x + w - t, y, t, h, argb);
}

/* Render native Terminus 16x32 glyph (scale=1 -> 16x32, scale=2 -> 32x64) */
static void draw_char(int x, int y, char ch, int scale, uint32_t fg_argb, uint32_t bg_argb, int opaque) {
    unsigned char uc = (unsigned char)ch;
    if (uc < 32 || uc > 126) uc = '?';
    const unsigned char *glyph = &FONT_TER16X32[(size_t)uc * 64];
    uint32_t fg = fb_px(fg_argb), bg = fb_px(bg_argb);
    for (int r = 0; r < 32; r++) {
        uint16_t bits = ((uint16_t)glyph[r * 2] << 8) | glyph[r * 2 + 1];
        for (int c = 0; c < 16; c++) {
            int on = (bits & (0x8000u >> c)) != 0;
            if (!on && !opaque) continue;
            uint32_t pxv = on ? fg : bg;
            if (scale == 1) {
                int py = y + r, px_x = x + c;
                if (py >= 0 && py < g_fb.h && px_x >= 0 && px_x < g_fb.w) {
                    uint32_t *row = (uint32_t *)(g_fb.back + (size_t)py * g_fb.f.line_length);
                    row[px_x] = pxv;
                }
            } else {
                for (int dy = 0; dy < scale; dy++) {
                    int py = y + r * scale + dy;
                    if (py < 0 || py >= g_fb.h) continue;
                    uint32_t *row = (uint32_t *)(g_fb.back + (size_t)py * g_fb.f.line_length);
                    for (int dx = 0; dx < scale; dx++) {
                        int px_x = x + c * scale + dx;
                        if (px_x >= 0 && px_x < g_fb.w) row[px_x] = pxv;
                    }
                }
            }
        }
    }
}

static void draw_text(int x, int y, const char *s, int scale, uint32_t fg, uint32_t bg, int opaque) {
    int adv = 16 * scale;
    for (; *s; s++, x += adv) {
        if (x + adv > g_fb.w) break;
        draw_char(x, y, *s, scale, fg, bg, opaque);
    }
}

static void draw_text_center(int rx, int ry, int rw, int rh, const char *s, int scale, uint32_t fg) {
    int tw = (int)strlen(s) * 16 * scale;
    int th = 32 * scale;
    int tx = rx + (rw - tw) / 2;
    int ty = ry + (rh - th) / 2;
    draw_text(tx, ty, s, scale, fg, 0, 0);
}

static void fb_present(void) {
    lseek(g_fb.fd, 0, SEEK_SET);
    size_t rem = g_fb.mapsz;
    const uint8_t *p = g_fb.back;
    while (rem > 0) {
        ssize_t w = write(g_fb.fd, p, rem);
        if (w <= 0) {
            if (w < 0 && errno == EINTR) continue;
            if (w < 0 && (errno == ENODEV || errno == EIO || errno == EBADF)) _exit(1);
            break;
        }
        p += w;
        rem -= (size_t)w;
    }
    ioctl(g_fb.fd, FBIOPAN_DISPLAY, &g_fb.v);
}

static int init_fb(void) {
    g_fb.tty_fd = open("/dev/tty0", O_RDWR);
    if (g_fb.tty_fd >= 0) ioctl(g_fb.tty_fd, KDSETMODE, KD_GRAPHICS);

    g_fb.fd = open("/dev/fb0", O_RDWR);
    if (g_fb.fd < 0) return -1;
    if (ioctl(g_fb.fd, FBIOGET_FSCREENINFO, &g_fb.f) < 0) return -1;
    if (ioctl(g_fb.fd, FBIOGET_VSCREENINFO, &g_fb.v) < 0) return -1;
    g_fb.w = (int)g_fb.v.xres;
    g_fb.h = (int)g_fb.v.yres;
    g_fb.mapsz = (size_t)g_fb.f.line_length * (size_t)g_fb.v.yres;
    g_fb.back = malloc(g_fb.mapsz);
    return g_fb.back ? 0 : -1;
}

static void format_time_str(char *out, size_t n) {
    time_t now = time(NULL);
    struct tm tm;
    if (localtime_r(&now, &tm) && tm.tm_year + 1900 >= 2020)
        snprintf(out, n, "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
    else
        snprintf(out, n, "--:--:--");
}

static void read_battery_str(char *out, size_t n) {
    DIR *d = opendir("/sys/class/power_supply");
    if (!d) { snprintf(out, n, "BAT: N/A"); return; }
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char p[320], buf[32];
        snprintf(p, sizeof(p), "/sys/class/power_supply/%s/capacity", de->d_name);
        FILE *f = fopen(p, "r");
        if (f && fgets(buf, sizeof(buf), f)) {
            fclose(f);
            snprintf(out, n, "BAT: %d%%", atoi(buf));
            closedir(d);
            return;
        }
        if (f) fclose(f);
    }
    closedir(d);
    snprintf(out, n, "BAT: N/A");
}

static void read_net_str(char *out, size_t n) {
    FILE *f = fopen("/run/adb_state", "r");
    if (f) {
        char st[32] = {0};
        if (fgets(st, sizeof(st), f)) {
            st[strcspn(st, "\r\n")] = 0;
            fclose(f);
            snprintf(out, n, "ADB: %s", st);
            return;
        }
        fclose(f);
    }
    snprintf(out, n, "USB: 172.16.42.1");
}

static void update_cpu_mem(int *cpu_out, int *mem_out, unsigned long *mem_used_mb, unsigned long *mem_tot_mb) {
    FILE *f = fopen("/proc/stat", "r");
    if (f) {
        unsigned long long u = 0, ni = 0, sys = 0, id = 0, io = 0, irq = 0, sirq = 0;
        if (fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu", &u, &ni, &sys, &id, &io, &irq, &sirq) >= 4) {
            unsigned long long tot = u + ni + sys + id + io + irq + sirq;
            unsigned long long idle = id + io;
            if (g_prev_tot > 0 && tot > g_prev_tot) {
                unsigned long long dt = tot - g_prev_tot;
                unsigned long long di = idle - g_prev_idle;
                g_cpu_pct = (int)(100ULL * (dt - di) / dt);
            }
            g_prev_tot = tot;
            g_prev_idle = idle;
        }
        fclose(f);
    }
    *cpu_out = g_cpu_pct;

    unsigned long mt = 0, ma = 0;
    f = fopen("/proc/meminfo", "r");
    if (f) {
        char line[128];
        while (fgets(line, sizeof(line), f)) {
            sscanf(line, "MemTotal: %lu kB", &mt);
            sscanf(line, "MemAvailable: %lu kB", &ma);
        }
        fclose(f);
    }
    *mem_tot_mb = mt / 1024;
    *mem_used_mb = (mt > ma) ? (mt - ma) / 1024 : 0;
    *mem_out = (mt > 0) ? (int)(100UL * (*mem_used_mb) / (*mem_tot_mb)) : 0;
}

static void draw_bar(int x, int y, int w, int h, int pct, uint32_t fg) {
    fill_rect(x, y, w, h, 0xff0c1015);
    draw_border(x, y, w, h, 2, C_BORDER);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    int fw = (w - 4) * pct / 100;
    if (fw > 0) fill_rect(x + 2, y + 2, fw, h - 4, fg);
}

static unsigned long long read_block_mb(const char *bname) {
    char szp[256], szs[32] = {0};
    snprintf(szp, sizeof(szp), "/sys/class/block/%s/size", bname);
    FILE *sf = fopen(szp, "r");
    unsigned long long sectors = 0;
    if (sf && fgets(szs, sizeof(szs), sf)) sectors = strtoull(szs, NULL, 10);
    if (sf) fclose(sf);
    return (sectors * 512ULL) / (1024ULL * 1024ULL);
}

static void draw_home(void) {
    fill_rect(0, 0, g_fb.w, g_fb.h, C_BG);

    /* Header */
    fill_rect(24, 52, g_fb.w - 48, 108, C_CARD);
    draw_border(24, 52, g_fb.w - 48, 108, 2, C_BORDER);
    draw_text(44, 62, "SILEX RECOVERY v0.1.0", 1, C_ACCENT, 0, 0);
    struct utsname uts;
    uname(&uts);
    char sub[160];
    snprintf(sub, sizeof(sub), "%s (%s)", uts.release, uts.machine);
    draw_text(44, 108, sub, 1, C_MUTED, 0, 0);

    /* Status strip (HH:MM:SS | BAT | USB) */
    char tstr[16], bstr[24], nstr[32], sline[96];
    format_time_str(tstr, sizeof(tstr));
    read_battery_str(bstr, sizeof(bstr));
    read_net_str(nstr, sizeof(nstr));
    fill_rect(24, 174, g_fb.w - 48, 56, C_CARD);
    draw_border(24, 174, g_fb.w - 48, 56, 2, C_BORDER);
    snprintf(sline, sizeof(sline), "%s | %s | %s", tstr, bstr, nstr);
    draw_text(38, 186, sline, 1, C_TEXT, 0, 0);

    /* CPU & MEM card */
    int cpu = 0, mem = 0;
    unsigned long mused = 0, mtot = 0;
    update_cpu_mem(&cpu, &mem, &mused, &mtot);
    fill_rect(24, 246, g_fb.w - 48, 180, C_CARD);
    draw_border(24, 246, g_fb.w - 48, 180, 2, C_BORDER);
    char buf[160];
    snprintf(buf, sizeof(buf), "CPU: %d%%", cpu);
    draw_text(44, 260, buf, 1, C_TEXT, 0, 0);
    draw_bar(44, 298, g_fb.w - 88, 24, cpu, C_ACCENT);
    snprintf(buf, sizeof(buf), "MEM: %lu / %lu MB (%d%%)", mused, mtot, mem);
    draw_text(44, 338, buf, 1, C_TEXT, 0, 0);
    draw_bar(44, 376, g_fb.w - 88, 24, mem, 0xff3584e4);

    /* Storage card (eMMC partlabels + SD card) */
    fill_rect(24, 442, g_fb.w - 48, 500, C_CARD);
    draw_border(24, 442, g_fb.w - 48, 500, 2, C_BORDER);
    draw_text(44, 458, "STORAGE PARTITIONS", 1, C_ACCENT, 0, 0);
    const char *labels[] = { "userdata", "super", "cache", "boot", "recovery", "para", NULL };
    int py = 506;
    for (int i = 0; labels[i]; i++) {
        char path[128], rlink[128] = {0};
        snprintf(path, sizeof(path), "/dev/disk/by-partlabel/%s", labels[i]);
        ssize_t rl = readlink(path, rlink, sizeof(rlink) - 1);
        if (rl > 0) {
            rlink[rl] = 0;
            const char *bname = strrchr(rlink, '/');
            bname = bname ? bname + 1 : rlink;
            unsigned long long mb = read_block_mb(bname);
            if (mb >= 1024)
                snprintf(buf, sizeof(buf), "%-10s %5llu.%llu GB (%s)", labels[i], mb / 1024, (mb % 1024) * 10 / 1024, bname);
            else
                snprintf(buf, sizeof(buf), "%-10s %5llu MB (%s)", labels[i], mb, bname);
            draw_text(44, py, buf, 1, C_TEXT, 0, 0);
        } else {
            snprintf(buf, sizeof(buf), "%-10s (not found)", labels[i]);
            draw_text(44, py, buf, 1, C_MUTED, 0, 0);
        }
        py += 54;
    }
    /* SD Card row: check /sys/block/mmcblkX/device/type == "SD" */
    char sd_dev[32] = {0};
    for (int d = 0; d < 4 && !sd_dev[0]; d++) {
        char tpath[64], type[16] = {0};
        snprintf(tpath, sizeof(tpath), "/sys/block/mmcblk%d/device/type", d);
        FILE *tf = fopen(tpath, "r");
        if (!tf) continue;
        if (fgets(type, sizeof(type), tf)) {
            type[strcspn(type, "\r\n")] = 0;
            if (strcmp(type, "SD") == 0) {
                char ppath[64];
                snprintf(ppath, sizeof(ppath), "/sys/class/block/mmcblk%dp1/size", d);
                if (access(ppath, R_OK) == 0)
                    snprintf(sd_dev, sizeof(sd_dev), "mmcblk%dp1", d);
                else
                    snprintf(sd_dev, sizeof(sd_dev), "mmcblk%d", d);
            }
        }
        fclose(tf);
    }
    if (sd_dev[0]) {
        unsigned long long mb = read_block_mb(sd_dev);
        if (mb >= 1024)
            snprintf(buf, sizeof(buf), "%-10s %5llu.%llu GB (%s)", "sdcard", mb / 1024, (mb % 1024) * 10 / 1024, sd_dev);
        else
            snprintf(buf, sizeof(buf), "%-10s %5llu MB (%s)", "sdcard", mb, sd_dev);
        draw_text(44, py, buf, 1, C_TEXT, 0, 0);
    } else {
        draw_text(44, py, "sdcard     (no card)", 1, C_MUTED, 0, 0);
    }

    /* Quick info card */
    fill_rect(24, 960, g_fb.w - 48, 110, C_CARD);
    draw_border(24, 960, g_fb.w - 48, 110, 2, C_BORDER);
    draw_text(44, 976, "SSH: root@172.16.42.1:22", 1, C_TEXT, 0, 0);
    draw_text(44, 1020, "Serial: COM6 (ttyGS0)", 1, C_MUTED, 0, 0);

    /* Bottom bar: [ Terminal ] and [ Reboot ] */
    int bw = (g_fb.w - 72) / 2;
    int by = 1400, bh = 120;
    fill_rect(24, by, bw, bh, g_home_focus == 0 ? C_ACCENT_DK : C_CARD);
    draw_border(24, by, bw, bh, 3, g_home_focus == 0 ? C_ACCENT : C_BORDER);
    draw_text_center(24, by, bw, bh, "Terminal", 1, g_home_focus == 0 ? C_ACCENT : C_TEXT);

    int rx = 48 + bw;
    fill_rect(rx, by, bw, bh, g_home_focus == 1 ? C_ACCENT_DK : C_CARD);
    draw_border(rx, by, bw, bh, 3, g_home_focus == 1 ? C_ACCENT : C_BORDER);
    draw_text_center(rx, by, bw, bh, "Reboot", 1, g_home_focus == 1 ? C_ACCENT : C_TEXT);
}

static void dim_screen(void) {
    if (!g_fb.back) return;
    size_t npx = (size_t)g_fb.w * (size_t)g_fb.h;
    uint32_t *p = (uint32_t *)g_fb.back;
    for (size_t i = 0; i < npx; i++) {
        uint32_t c = p[i];
        uint32_t r = ((c >> 16) & 0xff) * 3 / 8;
        uint32_t g = ((c >> 8) & 0xff) * 3 / 8;
        uint32_t b = (c & 0xff) * 3 / 8;
        p[i] = 0xff000000U | (r << 16) | (g << 8) | b;
    }
}

static void draw_reboot(void) {
    draw_home();
    dim_screen();
    int mx = 64, my = 320, mw = g_fb.w - 128, mh = 780;
    fill_rect(mx, my, mw, mh, 0xff161c24);
    draw_border(mx, my, mw, mh, 3, C_ACCENT);
    draw_text_center(mx, my + 16, mw, 56, "REBOOT TO", 1, C_ACCENT);

    const char *items[6] = {
        "System",
        "Recovery",
        "Bootloader",
#ifdef ENABLE_FASTBOOTD
        "Fastbootd",
#else
        "Fastbootd (NA)",
#endif
        "Power Off",
        "Cancel"
    };
    for (int i = 0; i < 6; i++) {
        int iy = my + 96 + i * 106 + (i >= 4 ? 18 : 0);
        if (i == 4) fill_rect(mx + 28, iy - 12, mw - 56, 2, C_BORDER);
        int is_na = (i == 3);
#ifdef ENABLE_FASTBOOTD
        is_na = 0;
#endif
        int sel = (g_reboot_focus == i);
        uint32_t bg = sel ? C_ACCENT_DK : C_CARD;
        uint32_t bd = sel ? C_ACCENT : C_BORDER;
        uint32_t fg = is_na ? C_MUTED : (i == 4 ? C_DANGER : (sel ? C_ACCENT : C_TEXT));
        fill_rect(mx + 28, iy, mw - 56, 86, bg);
        draw_border(mx + 28, iy, mw - 56, 86, 2, bd);
        draw_text_center(mx + 28, iy, mw - 56, 86, items[i], 1, fg);
    }
}

/* Terminal */
static void term_clear(void) {
    for (int i = 0; i < TERM_HIST; i++)
        for (int c = 0; c < TERM_MAX_COLS; c++)
            g_term.lines[i][c] = (struct term_cell){ ' ', C_TEXT };
    g_term.head = 0;
    g_term.count = 1;
    g_term.cur_col = 0;
    g_term.cur_row = 0;
}

static struct term_cell *term_line_at(int vis_row) {
    int base = (g_term.count > g_term.rows) ? (g_term.count - g_term.rows) : 0;
    int idx = (g_term.head + base + vis_row) % TERM_HIST;
    return g_term.lines[idx];
}

static void term_newline(void) {
    g_term.cur_col = 0;
    if (g_term.cur_row + 1 < g_term.rows) {
        g_term.cur_row++;
        if (g_term.cur_row >= g_term.count) g_term.count = g_term.cur_row + 1;
    } else {
        int next_idx = (g_term.head + g_term.count) % TERM_HIST;
        if (g_term.count < TERM_HIST) g_term.count++;
        else g_term.head = (g_term.head + 1) % TERM_HIST;
        for (int c = 0; c < TERM_MAX_COLS; c++)
            g_term.lines[next_idx][c] = (struct term_cell){ ' ', C_TEXT };
    }
}

static void term_apply_csi(char cmd) {
    g_term.ansi_buf[g_term.ansi_len] = 0;
    int n = g_term.ansi_buf[0] ? atoi(g_term.ansi_buf) : 1;
    if (n < 1) n = 1;

    if (cmd == 'J') {
        int mode = g_term.ansi_buf[0] ? atoi(g_term.ansi_buf) : 0;
        if (mode == 2) {
            term_clear();
        } else if (mode == 0) {
            struct term_cell *ln = term_line_at(g_term.cur_row);
            for (int c = g_term.cur_col; c < TERM_MAX_COLS; c++)
                ln[c] = (struct term_cell){ ' ', C_TEXT };
            for (int r = g_term.cur_row + 1; r < g_term.rows; r++) {
                struct term_cell *rln = term_line_at(r);
                for (int c = 0; c < TERM_MAX_COLS; c++)
                    rln[c] = (struct term_cell){ ' ', C_TEXT };
            }
        }
    } else if (cmd == 'H' || cmd == 'f') {
        int r = 1, c = 1;
        sscanf(g_term.ansi_buf, "%d;%d", &r, &c);
        if (r < 1) r = 1;
        if (c < 1) c = 1;
        g_term.cur_row = (r - 1 < g_term.rows) ? r - 1 : g_term.rows - 1;
        g_term.cur_col = (c - 1 < g_term.cols) ? c - 1 : g_term.cols - 1;
    } else if (cmd == 'A') {
        g_term.cur_row = (g_term.cur_row >= n) ? g_term.cur_row - n : 0;
    } else if (cmd == 'B') {
        g_term.cur_row += n;
        if (g_term.cur_row >= g_term.rows) g_term.cur_row = g_term.rows - 1;
    } else if (cmd == 'C') {
        g_term.cur_col += n;
        if (g_term.cur_col >= g_term.cols) g_term.cur_col = g_term.cols - 1;
    } else if (cmd == 'D') {
        g_term.cur_col = (g_term.cur_col >= n) ? g_term.cur_col - n : 0;
    } else if (cmd == 'G') {
        int c = n - 1;
        if (c < 0) c = 0;
        if (c >= g_term.cols) c = g_term.cols - 1;
        g_term.cur_col = c;
    } else if (cmd == 'K') {
        int mode = g_term.ansi_buf[0] ? atoi(g_term.ansi_buf) : 0;
        struct term_cell *ln = term_line_at(g_term.cur_row);
        int start = (mode == 0) ? g_term.cur_col : 0;
        int end = (mode == 1) ? g_term.cur_col + 1 : TERM_MAX_COLS;
        if (end > TERM_MAX_COLS) end = TERM_MAX_COLS;
        for (int c = start; c < end; c++)
            ln[c] = (struct term_cell){ ' ', C_TEXT };
    } else if (cmd == 'P') {
        struct term_cell *ln = term_line_at(g_term.cur_row);
        for (int c = g_term.cur_col; c < TERM_MAX_COLS; c++) {
            if (c + n < TERM_MAX_COLS) ln[c] = ln[c + n];
            else ln[c] = (struct term_cell){ ' ', C_TEXT };
        }
    } else if (cmd == 'm') {
        static const uint32_t pal[8] = {
            0xff222222, 0xffe01b24, 0xff2ec27e, 0xfff5c211,
            0xff3584e4, 0xffc061cb, 0xff33d17a, C_TEXT
        };
        char *p = g_term.ansi_buf;
        if (!*p) g_term.cur_fg = C_TEXT;
        while (*p) {
            int code = (int)strtol(p, &p, 10);
            if (code == 0) g_term.cur_fg = C_TEXT;
            else if (code >= 30 && code <= 37) g_term.cur_fg = pal[code - 30];
            else if (code >= 90 && code <= 97) g_term.cur_fg = pal[code - 90];
            if (*p == ';') p++;
        }
    }
}

static void term_feed(const char *buf, size_t n) {
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)buf[i];
        if (g_term.ansi_state == 1) {
            if (ch == '[') { g_term.ansi_state = 2; g_term.ansi_len = 0; }
            else g_term.ansi_state = 0;
            continue;
        }
        if (g_term.ansi_state == 2) {
            if (ch >= 0x40 && ch <= 0x7e) {
                term_apply_csi((char)ch);
                g_term.ansi_state = 0;
            } else if (g_term.ansi_len + 1 < sizeof(g_term.ansi_buf)) {
                g_term.ansi_buf[g_term.ansi_len++] = (char)ch;
            }
            continue;
        }
        if (ch == 0x1b) { g_term.ansi_state = 1; continue; }
        if (ch == '\r') { g_term.cur_col = 0; continue; }
        if (ch == '\n') { term_newline(); continue; }
        if (ch == '\b' || ch == 0x7f) { if (g_term.cur_col > 0) g_term.cur_col--; continue; }
        if (ch == '\t') {
            int sp = 4 - (g_term.cur_col % 4);
            for (int k = 0; k < sp; k++) term_feed(" ", 1);
            continue;
        }
        if (ch >= 32 && ch <= 126) {
            if (g_term.cur_col >= g_term.cols) term_newline();
            struct term_cell *ln = term_line_at(g_term.cur_row);
            ln[g_term.cur_col++] = (struct term_cell){ (char)ch, g_term.cur_fg };
        }
    }
}

static void term_update_winsz(void) {
    int canvas_h = (g_term.kb_visible ? 1056 : 1560) - 128;
    g_term.cols = (g_fb.w - 32) / 16;
    if (g_term.cols > TERM_MAX_COLS) g_term.cols = TERM_MAX_COLS;
    g_term.rows = canvas_h / 32;
    if (g_term.rows < 4) g_term.rows = 4;
    if (g_term.master_fd >= 0) {
        struct winsize ws = { .ws_row = (unsigned short)g_term.rows, .ws_col = (unsigned short)g_term.cols };
        ioctl(g_term.master_fd, TIOCSWINSZ, &ws);
    }
}

static void term_start(int epfd) {
    if (g_term.master_fd >= 0) return;
    term_clear();
    g_term.cur_fg = C_TEXT;
    g_term.kb_visible = 1;
    g_term.kb_sym = 0;
    term_update_winsz();
    int m = -1;
    pid_t pid = forkpty(&m, NULL, NULL, NULL);
    if (pid == 0) {
        setenv("TERM", "linux", 1);
        setenv("TZ", "CST-8", 1);
        setenv("HOME", "/root", 1);
        setenv("PATH", "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", 1);
        execl("/bin/sh", "sh", "-l", (char *)NULL);
        _exit(127);
    }
    if (pid > 0) {
        fcntl(m, F_SETFL, fcntl(m, F_GETFL, 0) | O_NONBLOCK);
        g_term.master_fd = m;
        g_term.pid = pid;
        term_update_winsz();
        struct epoll_event ev = { .events = EPOLLIN, .data.fd = m };
        epoll_ctl(epfd, EPOLL_CTL_ADD, m, &ev);
        const char *hint = "Type 'tools' for available commands.\r\n";
        term_feed(hint, strlen(hint));
    }
}

/* iOS-style layout + PC Linux row */
struct vkey { const char *lbl; const char *shf; char ch; char shf_ch; int w_pct; int special; };
enum { SP_NONE = 0, SP_CTRL, SP_SHIFT, SP_SYM, SP_TAB, SP_ESC, SP_UP, SP_DN, SP_BKSP, SP_ENT, SP_SPC };

/* Row 0: PC Linux bar (common across both layers) */
static const struct vkey KB_PC_ROW[10] = {
    {"Ctrl","Ctrl",0,0,15,SP_CTRL}, {"Tab","Tab",0,0,12,SP_TAB}, {"Esc","Esc",0,0,12,SP_ESC},
    {"/","/",'/','/',10,0}, {"-","-",'-','-',10,0}, {"Up","Up",0,0,13,SP_UP},
    {"Dn","Dn",0,0,13,SP_DN}, {"~","~",'~','~',15,0}, {0}
};

/* Layer 0: iOS Letters */
static const struct vkey KB_ALPHA[4][12] = {
    { {"q","Q",'q','Q',10,0},{"w","W",'w','W',10,0},{"e","E",'e','E',10,0},{"r","R",'r','R',10,0},{"t","T",'t','T',10,0},{"y","Y",'y','Y',10,0},{"u","U",'u','U',10,0},{"i","I",'i','I',10,0},{"o","O",'o','O',10,0},{"p","P",'p','P',10,0},{0} },
    { {NULL,NULL,0,0,5,0},{"a","A",'a','A',10,0},{"s","S",'s','S',10,0},{"d","D",'d','D',10,0},{"f","F",'f','F',10,0},{"g","G",'g','G',10,0},{"h","H",'h','H',10,0},{"j","J",'j','J',10,0},{"k","K",'k','K',10,0},{"l","L",'l','L',10,0},{NULL,NULL,0,0,5,0},{0} },
    { {"Shf","SHF",0,0,15,SP_SHIFT},{"z","Z",'z','Z',10,0},{"x","X",'x','X',10,0},{"c","C",'c','C',10,0},{"v","V",'v','V',10,0},{"b","B",'b','B',10,0},{"n","N",'n','N',10,0},{"m","M",'m','M',10,0},{"Del","Del",0,0,15,SP_BKSP},{0} },
    { {"123","123",0,0,18,SP_SYM},{".",".",'.','.',10,0},{"space","space",0,0,42,SP_SPC},{"/","/",'/','/',10,0},{"Ent","Ent",0,0,20,SP_ENT},{0} }
};

/* Layer 1: iOS Numbers & Symbols */
static const struct vkey KB_SYM[4][12] = {
    { {"1","1",'1','1',10,0},{"2","2",'2','2',10,0},{"3","3",'3','3',10,0},{"4","4",'4','4',10,0},{"5","5",'5','5',10,0},{"6","6",'6','6',10,0},{"7","7",'7','7',10,0},{"8","8",'8','8',10,0},{"9","9",'9','9',10,0},{"0","0",'0','0',10,0},{0} },
    { {"-","-",'-','-',10,0},{"/","/",'/','/',10,0},{":",":",':',':',10,0},{";",";",';',';',10,0},{"(","(",'(','(',10,0},{")",")",')',')',10,0},{"$","$",'$','$',10,0},{"&","&",'&','&',10,0},{"@","@",'@','@',10,0},{"\"","\"",'\"','\"',10,0},{0} },
    { {"_","_",'_','_',15,0},{".",".",'.','.',10,0},{",",",",',',',',10,0},{"?","?",'?','?',10,0},{"!","!",'!','!',10,0},{"'","'",'\'','\'',10,0},{"|","|",'|','|',10,0},{"\\","\\",'\\','\\',10,0},{"Del","Del",0,0,15,SP_BKSP},{0} },
    { {"ABC","ABC",0,0,18,SP_SYM},{"=","=",'=','=',10,0},{"space","space",0,0,42,SP_SPC},{"+","+",'+','+',10,0},{"Ent","Ent",0,0,20,SP_ENT},{0} }
};

static const struct vkey *kb_row_ptr(int row) {
    if (row == 0) return KB_PC_ROW;
    return g_term.kb_sym ? KB_SYM[row - 1] : KB_ALPHA[row - 1];
}

static void draw_term(void) {
    fill_rect(0, 0, g_fb.w, g_fb.h, C_BLACK);

    /* Fixed top bar */
    fill_rect(0, 48, g_fb.w, 72, C_CARD);
    draw_border(0, 48, g_fb.w, 72, 2, C_BORDER);
    fill_rect(12, 56, 148, 56, C_KEY_BG);
    draw_border(12, 56, 148, 56, 2, C_BORDER);
    draw_text_center(12, 56, 148, 56, "< Home", 1, C_TEXT);

    char tstr[16], hdr[32];
    format_time_str(tstr, sizeof(tstr));
    snprintf(hdr, sizeof(hdr), "TERM %s", tstr);
    draw_text_center(168, 56, g_fb.w - 308, 56, hdr, 1, C_ACCENT);

    fill_rect(g_fb.w - 132, 56, 120, 56, g_term.kb_visible ? C_ACCENT_DK : C_KEY_BG);
    draw_border(g_fb.w - 132, 56, 120, 56, 2, g_term.kb_visible ? C_ACCENT : C_BORDER);
    draw_text_center(g_fb.w - 132, 56, 120, 56, "KB", 1, g_term.kb_visible ? C_ACCENT : C_TEXT);

    /* Terminal canvas */
    for (int r = 0; r < g_term.rows; r++) {
        struct term_cell *ln = term_line_at(r);
        int py = 128 + r * 32;
        for (int c = 0; c < g_term.cols; c++) {
            if (ln[c].ch != ' ')
                draw_char(16 + c * 16, py, ln[c].ch, 1, ln[c].fg, C_BLACK, 0);
        }
    }
    if (g_term.cur_row < g_term.rows && g_term.cur_col < g_term.cols)
        fill_rect(16 + g_term.cur_col * 16, 128 + g_term.cur_row * 32 + 26, 16, 4, C_ACCENT);

    /* Virtual Keyboard (y = 1060..1580, 5 rows) */
    if (g_term.kb_visible) {
        int ky0 = 1060;
        fill_rect(0, ky0, g_fb.w, g_fb.h - ky0, 0xff141820);
        for (int r = 0; r < 5; r++) {
            const struct vkey *row = kb_row_ptr(r);
            int ry = ky0 + 10 + r * 102;
            int x = 6;
            for (int k = 0; k < 12 && row[k].w_pct > 0; k++) {
                int kw = (g_fb.w - 12) * row[k].w_pct / 100 - 4;
                if (!row[k].lbl) { x += kw + 4; continue; }
                int act = (row[k].special == SP_CTRL && g_term.ctrl_sticky) ||
                          (row[k].special == SP_SHIFT && g_term.shift_sticky);
                uint32_t bg = (row[k].special == SP_ENT) ? C_KEY_ENT :
                              (act ? C_ACCENT_DK : (row[k].special != SP_NONE && row[k].special != SP_SPC ? C_KEY_FN : C_KEY_BG));
                uint32_t bd = act ? C_ACCENT : C_BORDER;
                fill_rect(x, ry, kw, 90, bg);
                draw_border(x, ry, kw, 90, 2, bd);
                const char *txt = (g_term.shift_sticky && row[k].shf) ? row[k].shf : row[k].lbl;
                draw_text_center(x, ry, kw, 90, txt, 1, act ? C_ACCENT : C_TEXT);
                x += kw + 4;
            }
        }
    }
}

static void render_ui(void) {
    if (g_view == VIEW_HOME) draw_home();
    else if (g_view == VIEW_REBOOT) draw_reboot();
    else if (g_view == VIEW_TERM) draw_term();
    fb_present();
}

static void ui_plog(const char *fmt, ...) {
    FILE *f = fopen("/mnt/data/.silex-recovery/boot.log", "a");
    if (!f) f = fopen("/tmp/ui.log", "a");
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    fprintf(f, "[silex-ui] ");
    vfprintf(f, fmt, ap);
    fprintf(f, "\n");
    va_end(ap);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
}

static int write_bcb_label(const char *bcb) {
    const char *paths[] = {
        "/dev/disk/by-partlabel/para",
        "/dev/disk/by-partlabel/misc",
        "/dev/block/by-name/para",
        "/dev/block/by-name/misc",
        NULL
    };
    char dev_path[64] = {0};
    for (int i = 0; paths[i]; i++) {
        if (access(paths[i], W_OK) == 0) {
            snprintf(dev_path, sizeof(dev_path), "%s", paths[i]);
            break;
        }
    }
    if (!dev_path[0]) {
        for (int d = 0; d < 4 && !dev_path[0]; d++) {
            for (int p = 1; p <= 64 && !dev_path[0]; p++) {
                char upath[80], line[128];
                snprintf(upath, sizeof(upath), "/sys/class/block/mmcblk%dp%d/uevent", d, p);
                FILE *f = fopen(upath, "r");
                if (!f) continue;
                while (fgets(line, sizeof(line), f)) {
                    if (strncmp(line, "PARTNAME=", 9) == 0) {
                        line[strcspn(line, "\r\n")] = 0;
                        if (strcmp(line + 9, "para") == 0 || strcmp(line + 9, "misc") == 0) {
                            snprintf(dev_path, sizeof(dev_path), "/dev/mmcblk%dp%d", d, p);
                            break;
                        }
                    }
                }
                fclose(f);
            }
        }
    }
    if (!dev_path[0]) {
        ui_plog("write_bcb(%s): no para/misc device found", bcb);
        return -1;
    }
    int fd = open(dev_path, O_RDWR | O_SYNC);
    if (fd < 0) {
        ui_plog("write_bcb(%s): open(%s) failed errno=%d", bcb, dev_path, errno);
        return -1;
    }
    char buf[512] = {0};
    snprintf(buf, sizeof(buf), "%s", bcb);
    ssize_t w = write(fd, buf, sizeof(buf));
    int werr = errno;
    fsync(fd);
    ioctl(fd, BLKFLSBUF, 0);
    char check[32] = {0};
    lseek(fd, 0, SEEK_SET);
    ssize_t r = read(fd, check, sizeof(check) - 1);
    (void)r;
    close(fd);
    sync();
    ui_plog("write_bcb(%s): dev=%s w=%zd errno=%d readback='%.24s'", bcb, dev_path, w, werr, check);
    return (w == (ssize_t)sizeof(buf)) ? 0 : -1;
}

static void do_power_action(int idx) {
    const char *bcb = NULL;
    const char *msg = "Rebooting...";
    int is_poweroff = 0;
    if (idx == 0) { msg = "Rebooting to System..."; }
    else if (idx == 1) { bcb = "boot-recovery"; msg = "Rebooting to Recovery..."; }
    else if (idx == 2) { bcb = "bootonce-bootloader"; msg = "Rebooting to Bootloader..."; }
    else if (idx == 4) { is_poweroff = 1; msg = "Powering off..."; }
    else return;

    ui_plog("do_power_action: idx=%d bcb=%s poweroff=%d", idx, bcb ? bcb : "none", is_poweroff);

    /* Keep KD_GRAPHICS active so tty0 green kernel/init text never flashes back */
    fill_rect(0, 0, g_fb.w, g_fb.h, C_BG);
    draw_text_center(0, g_fb.h / 2 - 40, g_fb.w, 80, msg, 1, C_TEXT);
    fb_present();

    sync();
    if (bcb) write_bcb_label(bcb);
    sync();
    usleep(300000);
    if (is_poweroff) {
        execl("/sbin/poweroff", "poweroff", "-f", NULL);
        reboot(RB_POWER_OFF);
    } else if (idx == 2) {
        syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2,
                LINUX_REBOOT_CMD_RESTART2, "bootloader");
        execl("/sbin/reboot", "reboot", "-f", NULL);
    } else if (idx == 1) {
        syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2,
                LINUX_REBOOT_CMD_RESTART2, "recovery");
        execl("/sbin/reboot", "reboot", "-f", NULL);
    } else {
        execl("/sbin/reboot", "reboot", "-f", NULL);
        reboot(RB_AUTOBOOT);
    }
}

static void term_send_bytes(const char *s, size_t n) {
    if (g_term.master_fd >= 0) {
        ssize_t w = write(g_term.master_fd, s, n);
        (void)w;
    }
}

static void handle_tap(int x, int y, int epfd) {
    if (g_view == VIEW_HOME) {
        int bw = (g_fb.w - 72) / 2;
        if (y >= 1400 && y <= 1520) {
            if (x >= 24 && x <= 24 + bw) {
                g_home_focus = 0;
                g_view = VIEW_TERM;
                term_start(epfd);
            } else if (x >= 48 + bw && x <= 48 + 2 * bw) {
                g_home_focus = 1;
                g_reboot_focus = 0;
                g_view = VIEW_REBOOT;
            }
        }
    } else if (g_view == VIEW_REBOOT) {
        int mx = 64, my = 320, mw = g_fb.w - 128, mh = 780;
        if (x < mx || x > mx + mw || y < my || y > my + mh) {
            g_view = VIEW_HOME;
            return;
        }
        for (int i = 0; i < 6; i++) {
            int iy = my + 96 + i * 106 + (i >= 4 ? 18 : 0);
            if (x >= mx + 28 && x <= mx + mw - 28 && y >= iy && y <= iy + 86) {
                if (i == 3) return;
                if (i == 5) { g_view = VIEW_HOME; return; }
                do_power_action(i);
                return;
            }
        }
    } else if (g_view == VIEW_TERM) {
        if (y >= 48 && y <= 120) {
            if (x <= 168) { g_view = VIEW_HOME; return; }
            if (x >= g_fb.w - 140) {
                g_term.kb_visible = !g_term.kb_visible;
                term_update_winsz();
                return;
            }
        }
        if (g_term.kb_visible && y >= 1060) {
            int r = (y - 1070) / 102;
            if (r < 0 || r >= 5) return;
            const struct vkey *row = kb_row_ptr(r);
            int kx = 6;
            for (int k = 0; k < 12 && row[k].w_pct > 0; k++) {
                int kw = (g_fb.w - 12) * row[k].w_pct / 100 - 4;
                if (row[k].lbl && x >= kx && x <= kx + kw) {
                    int sp = row[k].special;
                    if (sp == SP_CTRL) { g_term.ctrl_sticky = !g_term.ctrl_sticky; return; }
                    if (sp == SP_SHIFT) { g_term.shift_sticky = !g_term.shift_sticky; return; }
                    if (sp == SP_SYM) { g_term.kb_sym = !g_term.kb_sym; g_term.shift_sticky = 0; return; }
                    if (sp == SP_TAB) term_send_bytes("\t", 1);
                    else if (sp == SP_ESC) term_send_bytes("\x1b", 1);
                    else if (sp == SP_UP) term_send_bytes("\x1b[A", 3);
                    else if (sp == SP_DN) term_send_bytes("\x1b[B", 3);
                    else if (sp == SP_BKSP) term_send_bytes("\x7f", 1);
                    else if (sp == SP_ENT) term_send_bytes("\r", 1);
                    else if (sp == SP_SPC) term_send_bytes(" ", 1);
                    else {
                        char c = g_term.shift_sticky ? row[k].shf_ch : row[k].ch;
                        if (g_term.ctrl_sticky) {
                            if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 1);
                            else if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 1);
                            g_term.ctrl_sticky = 0;
                        }
                        if (g_term.shift_sticky) g_term.shift_sticky = 0;
                        term_send_bytes(&c, 1);
                    }
                    return;
                }
                kx += kw + 4;
            }
        }
    }
}

static void handle_key(uint16_t code, int32_t val, int epfd) {
    if (code == KEY_VOLUMEUP) g_vol_up = (val != 0);
    if (code == KEY_VOLUMEDOWN) g_vol_dn = (val != 0);
    if (val != 1) return;

    if (g_view == VIEW_TERM && g_vol_up && g_vol_dn) {
        g_view = VIEW_HOME;
        return;
    }
    if (g_view == VIEW_HOME) {
        if (code == KEY_VOLUMEUP || code == KEY_VOLUMEDOWN) g_home_focus ^= 1;
        else if (code == KEY_POWER) {
            if (g_home_focus == 0) { g_view = VIEW_TERM; term_start(epfd); }
            else { g_reboot_focus = 0; g_view = VIEW_REBOOT; }
        }
    } else if (g_view == VIEW_REBOOT) {
        if (code == KEY_VOLUMEUP) {
            g_reboot_focus = (g_reboot_focus + 5) % 6;
            if (g_reboot_focus == 3) g_reboot_focus = 2;
        } else if (code == KEY_VOLUMEDOWN) {
            g_reboot_focus = (g_reboot_focus + 1) % 6;
            if (g_reboot_focus == 3) g_reboot_focus = 4;
        } else if (code == KEY_POWER) {
            if (g_reboot_focus == 5) g_view = VIEW_HOME;
            else do_power_action(g_reboot_focus);
        }
    }
}

static int g_opened_ev[16] = {0};

static void init_inputs(int epfd) {
    for (int i = 0; i < 8 && g_ninputs < 16; i++) {
        if (g_opened_ev[i]) continue;
        char path[64];
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;
        g_opened_ev[i] = 1;
        unsigned long evbits[4] = {0};
        ioctl(fd, EVIOCGBIT(0, sizeof(evbits)), evbits);
        struct input_dev *d = &g_inputs[g_ninputs++];
        memset(d, 0, sizeof(*d));
        d->fd = fd;
        if (evbits[0] & (1UL << EV_ABS)) {
            struct input_absinfo ax = {0}, ay = {0};
            if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &ax) == 0 && ax.maximum > ax.minimum) {
                ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &ay);
                d->is_touch = 1;
                d->min_x = ax.minimum; d->max_x = ax.maximum;
                d->min_y = ay.minimum; d->max_y = ay.maximum;
            }
        }
        struct epoll_event ev = { .events = EPOLLIN, .data.fd = fd };
        epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev);
    }
}

#define SCREEN_IDLE_TIMEOUT 60
static int g_sleeping = 0;
static int g_idle_sec = 0;
static int g_bl_fd = -1;

static void set_backlight_gpio(int on) {
    if (g_bl_fd < 0) {
        int cfd = open("/dev/gpiochip0", O_RDONLY);
        if (cfd >= 0) {
            struct gpiohandle_request req;
            memset(&req, 0, sizeof(req));
            req.lineoffsets[0] = 154;
            req.flags = GPIOHANDLE_REQUEST_OUTPUT;
            req.default_values[0] = on ? 1 : 0;
            req.lines = 1;
            snprintf(req.consumer_label, sizeof(req.consumer_label), "silex-bl");
            if (ioctl(cfd, GPIO_GET_LINEHANDLE_IOCTL, &req) == 0)
                g_bl_fd = req.fd;
            close(cfd);
        }
    }
    if (g_bl_fd >= 0) {
        struct gpiohandle_data data;
        memset(&data, 0, sizeof(data));
        data.values[0] = on ? 1 : 0;
        ioctl(g_bl_fd, GPIOHANDLE_SET_LINE_VALUES_IOCTL, &data);
    }
}

static void set_screen_sleep(int sleep_on) {
    if (sleep_on == g_sleeping) return;
    g_sleeping = sleep_on;
    if (sleep_on) {
        fill_rect(0, 0, g_fb.w, g_fb.h, 0xff000000U);
        fb_present();
        set_backlight_gpio(0);
        ioctl(g_fb.fd, FBIOBLANK, FB_BLANK_POWERDOWN);
    } else {
        g_idle_sec = 0;
        ioctl(g_fb.fd, FBIOBLANK, FB_BLANK_UNBLANK);
        set_backlight_gpio(1);
        render_ui();
    }
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_IGN);
    g_term.master_fd = -1;

    if (init_fb() < 0) {
        perror("silex-ui: init_fb");
        return 1;
    }

    int epfd = epoll_create1(0);
    init_inputs(epfd);

    int tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK);
    struct itimerspec its = { .it_interval = { .tv_sec = 1, .tv_nsec = 0 }, .it_value = { .tv_sec = 1, .tv_nsec = 0 } };
    timerfd_settime(tfd, 0, &its, NULL);
    struct epoll_event tev = { .events = EPOLLIN, .data.fd = tfd };
    epoll_ctl(epfd, EPOLL_CTL_ADD, tfd, &tev);

    render_ui();

    struct epoll_event events[16];
    for (;;) {
        int n = epoll_wait(epfd, events, 16, -1);
        int need_redraw = 0;
        for (int i = 0; i < n; i++) {
            int fd = events[i].data.fd;
            if (fd == tfd) {
                uint64_t exp;
                ssize_t r = read(tfd, &exp, sizeof(exp));
                (void)r;
                init_inputs(epfd);
                if (!g_sleeping) {
                    g_idle_sec++;
                    if (g_idle_sec >= SCREEN_IDLE_TIMEOUT) {
                        set_screen_sleep(1);
                    } else if (g_view == VIEW_HOME || g_view == VIEW_TERM) {
                        need_redraw = 1;
                    }
                }
            } else if (fd == g_term.master_fd) {
                char buf[4096];
                ssize_t r;
                while ((r = read(fd, buf, sizeof(buf))) > 0) {
                    term_feed(buf, (size_t)r);
                    need_redraw = 1;
                }
                if (r == 0 || (r < 0 && errno != EAGAIN && errno != EINTR)) {
                    epoll_ctl(epfd, EPOLL_CTL_DEL, fd, NULL);
                    close(fd);
                    g_term.master_fd = -1;
                    g_view = VIEW_HOME;
                    need_redraw = 1;
                }
            } else {
                struct input_dev *d = NULL;
                for (int k = 0; k < g_ninputs; k++) if (g_inputs[k].fd == fd) { d = &g_inputs[k]; break; }
                if (!d) continue;
                struct input_event ie[32];
                ssize_t r = read(fd, ie, sizeof(ie));
                int cnt = (r > 0) ? (int)(r / sizeof(ie[0])) : 0;
                for (int j = 0; j < cnt; j++) {
                    if (ie[j].type == EV_KEY && ie[j].code != BTN_TOUCH) {
                        g_idle_sec = 0;
                        if (g_sleeping) {
                            if (ie[j].value == 1) set_screen_sleep(0);
                            continue;
                        }
                        handle_key(ie[j].code, ie[j].value, epfd);
                        need_redraw = 1;
                    } else if (d->is_touch) {
                        if (ie[j].type == EV_ABS && ie[j].code == ABS_MT_POSITION_X)
                            d->cur_x = (ie[j].value - d->min_x) * g_fb.w / (d->max_x - d->min_x);
                        else if (ie[j].type == EV_ABS && ie[j].code == ABS_MT_POSITION_Y)
                            d->cur_y = (ie[j].value - d->min_y) * g_fb.h / (d->max_y - d->min_y);
                        else if (ie[j].type == EV_ABS && ie[j].code == ABS_MT_TRACKING_ID) {
                            g_idle_sec = 0;
                            if (ie[j].value >= 0) d->touching = 1;
                            else if (d->touching) {
                                d->touching = 0;
                                if (g_sleeping) { set_screen_sleep(0); continue; }
                                handle_tap(d->cur_x, d->cur_y, epfd);
                                need_redraw = 1;
                            }
                        } else if (ie[j].type == EV_KEY && ie[j].code == BTN_TOUCH) {
                            g_idle_sec = 0;
                            if (ie[j].value == 1) d->touching = 1;
                            else if (ie[j].value == 0 && d->touching) {
                                d->touching = 0;
                                if (g_sleeping) { set_screen_sleep(0); continue; }
                                handle_tap(d->cur_x, d->cur_y, epfd);
                                need_redraw = 1;
                            }
                        }
                    }
                }
            }
        }
        if (need_redraw && !g_sleeping) render_ui();
    }
    return 0;
}
