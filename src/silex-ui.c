#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/fs.h>
#include <linux/fscrypt.h>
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
#include "silex-power.h"

/* Colors (ARGB32) */
#define C_ON_PRIMARY 0xff381e72
#define C_HIGH       0xff2b2930
#define C_TERTIARY   0xffefb8c8
#define C_BG        0xff141218
#define C_CARD      0xff211f26
#define C_BORDER    0xff49454f
#define C_ACCENT    0xffd0bcff
#define C_ACCENT_DK 0xff4f378b
#define C_TEXT      0xffe6e0e9
#define C_MUTED     0xffcac4d0
#define C_WARN      0xffefb8c8
#define C_DANGER    0xffffb4ab
#define C_KEY_BG    0xff36343b
#define C_KEY_FN    0xff49454f
#define C_KEY_ENT   0xff4f378b
#define C_BLACK     0xff000000

enum view_state { VIEW_HOME = 0, VIEW_REBOOT, VIEW_TERM, VIEW_FILES, VIEW_VIEWER, VIEW_BUSY, VIEW_STORAGE, VIEW_FILE_INFO, VIEW_PACKAGE, VIEW_IMAGE, VIEW_PC_FILES };

struct fb_ctx {
    int fd, tty_fd;
    uint8_t *back;
    uint8_t *presented;
    int presented_valid;
    unsigned long long frames, bytes_written, last_bytes, render_us;
    size_t mapsz;
    struct fb_var_screeninfo v;
    struct fb_fix_screeninfo f;
    int w, h;
};

struct input_dev {
    int fd;
    int event_index;
    int is_touch;
    int min_x, max_x, min_y, max_y;
    int cur_x, cur_y;
    int touching;
    int slot;
    int dropped;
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
    int scroll_offset, key_focus;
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
static int g_sleeping, g_idle_sec;
static long long g_wake_until, g_last_sleep_tap;
static long long g_volume_up_at, g_volume_down_at;
static int g_last_sleep_x, g_last_sleep_y;
static void set_screen_sleep(int sleep_on);
static void do_power_action(int idx);

static long long monotonic_ms(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static int ui_has_touch(void) {
    for (int i = 0; i < g_ninputs; i++) if (g_inputs[i].is_touch && g_inputs[i].fd >= 0) return 1;
    return 0;
}
static int g_reboot_focus = 0;
static char g_power_error[160];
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
    if (g_fb.fd < 0) return;
    if (!g_fb.presented) g_fb.presented = malloc(g_fb.mapsz);
    g_fb.frames++;
    g_fb.last_bytes = 0;
    int row = 0;
    while (row < g_fb.h) {
        size_t offset = (size_t)row * g_fb.f.line_length;
        if (g_fb.presented && g_fb.presented_valid &&
            !memcmp(g_fb.back + offset, g_fb.presented + offset, (size_t)g_fb.w * 4)) { row++; continue; }
        int first = row++;
        while (row < g_fb.h) {
            size_t next = (size_t)row * g_fb.f.line_length;
            if (g_fb.presented && g_fb.presented_valid &&
                !memcmp(g_fb.back + next, g_fb.presented + next, (size_t)g_fb.w * 4)) break;
            row++;
        }
        offset = (size_t)first * g_fb.f.line_length;
        size_t length = (size_t)(row - first) * g_fb.f.line_length;
        if (lseek(g_fb.fd, (off_t)offset, SEEK_SET) < 0) { g_fb.presented_valid = 0; return; }
        size_t done = 0;
        while (done < length) {
            ssize_t written = write(g_fb.fd, g_fb.back + offset + done, length - done);
            if (written <= 0) {
                if (written < 0 && errno == EINTR) continue;
                if (written < 0 && (errno == ENODEV || errno == EIO || errno == EBADF)) _exit(1);
                g_fb.presented_valid = 0;
                return;
            }
            done += written;
            g_fb.last_bytes += written;
            g_fb.bytes_written += written;
        }
        if (g_fb.presented) memcpy(g_fb.presented + offset, g_fb.back + offset, length);
    }
    g_fb.presented_valid = g_fb.presented != NULL;
    if (g_fb.last_bytes) ioctl(g_fb.fd, FBIOPAN_DISPLAY, &g_fb.v);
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
    if (g_fb.v.bits_per_pixel != 32 || g_fb.w < 320 || g_fb.h < 480 ||
        g_fb.w > 8192 || g_fb.h > 8192 ||
        g_fb.f.line_length < (unsigned)g_fb.w * 4) { errno = EINVAL; return -1; }
    g_fb.mapsz = (size_t)g_fb.f.line_length * (size_t)g_fb.v.yres;
    if (g_fb.f.smem_len && g_fb.mapsz > g_fb.f.smem_len) { errno = EINVAL; return -1; }
    g_fb.back = calloc(1, g_fb.mapsz);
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
    snprintf(out, n, "ADB: unavailable");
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

#include "silex-ui-font.h"

static void draw_bar(int x, int y, int w, int h, int pct, uint32_t fg) {
    ui_round_rect(x, y, w, h, h / 2, C_BORDER);
    int filled = pct >= 100 ? w : w * pct / 100;
    if (filled > 0)
        ui_round_rect(x, y, filled, h, (filled < h ? filled : h) / 2, fg);
}

static unsigned long long read_block_bytes(const char *bname) {
    char szp[256], szs[32] = {0};
    snprintf(szp, sizeof(szp), "/sys/class/block/%s/size", bname);
    FILE *sf = fopen(szp, "r");
    unsigned long long sectors = 0;
    if (sf && fgets(szs, sizeof(szs), sf)) sectors = strtoull(szs, NULL, 10);
    if (sf) fclose(sf);
    return sectors * 512ULL;
}

static void dim_screen(void);
static void ui_paragraph(int x, int y, const char *text, int width, int rows, uint32_t color);
static int update_panel_brightness(int dimmed);
#include "silex-ui-pages.h"

static int ui_saved_logs_available(const char *path) {
    DIR *directory = opendir(path);
    if (!directory) return 0;
    struct dirent *entry;
    int available = 0;
    while ((entry = readdir(directory))) {
        struct stat info;
        if (entry->d_name[0] != '.' && fstatat(dirfd(directory), entry->d_name, &info, AT_SYMLINK_NOFOLLOW) == 0 &&
            S_ISREG(info.st_mode) && info.st_size > 0) { available = 1; break; }
    }
    closedir(directory);
    return available;
}

static int ui_home_items(void) {
    return ui_saved_logs_available("/sys/fs/pstore") ? 8 : 7;
}

static char g_capture_status[80];

static void ui_bmp_u32(unsigned char *field, uint32_t value) {
    for (int i = 0; i < 4; i++) field[i] = value >> (8 * i);
}

static int ui_write_screenshot(FILE *file) {
    if (g_fb.w <= 0 || g_fb.h <= 0) return 0;
    uint64_t stride = ((uint64_t)g_fb.w * 3 + 3) & ~(uint64_t)3;
    if (stride > (UINT32_MAX - 54) / (uint32_t)g_fb.h) return 0;
    uint32_t size = stride * g_fb.h;
    unsigned char header[54] = { 'B', 'M' };
    ui_bmp_u32(header + 2, sizeof(header) + size);
    ui_bmp_u32(header + 10, sizeof(header));
    ui_bmp_u32(header + 14, 40);
    ui_bmp_u32(header + 18, g_fb.w);
    ui_bmp_u32(header + 22, -(uint32_t)g_fb.h); /* Top-down rows. */
    header[26] = 1;
    header[28] = 24;
    ui_bmp_u32(header + 34, size);

    unsigned char *pixels = calloc(1, stride);
    if (!pixels) return 0;
    int ok = fwrite(header, sizeof(header), 1, file) == 1;
    for (int y = 0; ok && y < g_fb.h; y++) {
        const uint32_t *row = (const uint32_t *)(g_fb.presented + (size_t)y * g_fb.f.line_length);
        for (int x = 0; x < g_fb.w; x++) {
            size_t offset = (size_t)x * 3;
            pixels[offset] = row[x];
            pixels[offset + 1] = row[x] >> 8;
            pixels[offset + 2] = row[x] >> 16;
        }
        ok = fwrite(pixels, stride, 1, file) == 1;
    }
    free(pixels);
    return ok;
}

static void ui_capture_screen(void) {
    if (!g_fb.presented_valid || g_sleeping) return;
    char path[] = "/tmp/silex-screen-XXXXXX.bmp";
    int fd = mkstemps(path, 4);
    FILE *file = fd < 0 ? NULL : fdopen(fd, "wb");
    int ok = 0;
    if (file) {
        ok = ui_write_screenshot(file);
        if (fclose(file)) ok = 0;
    } else if (fd >= 0) close(fd);
    if (!ok && fd >= 0) unlink(path);
    snprintf(g_capture_status, sizeof(g_capture_status), ok ? "Saved %s" : "Screenshot failed", path);
}

static void draw_home(void) {
    if (g_home_focus >= ui_home_items()) g_home_focus = 0;
    fill_rect(0, 0, g_fb.w, g_fb.h, C_BG);
    char clock[24], battery[32], network[64], text[160];
    format_time_str(clock, sizeof(clock));
    read_battery_str(battery, sizeof(battery));
    read_net_str(network, sizeof(network));
    ui_label(28, 30, clock, 12, C_MUTED);
    ui_label(g_fb.w - 220, 30, battery, 13, C_TEXT);
    ui_text(28, 108, "Silex Recovery", &ui_title, C_TEXT);
    ui_button(g_fb.w - 180, 104, 156, 64, "Screen off", g_home_focus == 4);
    char version[80] = "development";
    FILE *version_file = fopen("/run/recovery-version", "r");
    if (version_file) {
        if (fgets(version, sizeof(version), version_file)) version[strcspn(version, "\r\n")] = 0;
        fclose(version_file);
    }
    snprintf(text, sizeof(text), "Version %s", version);
    ui_label(30, 186, text, 36, C_MUTED);
    struct utsname uts;
    uname(&uts);
    snprintf(text, sizeof(text), "Linux %s", uts.release);
    ui_label(30, 240, text, (g_fb.w - 60) / 16, C_MUTED);
    int cpu, memory;
    unsigned long used, total;
    update_cpu_mem(&cpu, &memory, &used, &total);
    int width = (g_fb.w - 72) / 2;
    ui_round_rect(24, 320, width, 178, 36, C_CARD);
    ui_round_rect(48 + width, 320, width, 178, 36, C_CARD);
    ui_label(44, 340, "CPU", 12, C_MUTED);
    snprintf(text, sizeof(text), "%d%%", cpu);
    ui_text(44, 390, text, &ui_title, C_TEXT);
    draw_bar(44, 470, width - 40, 8, cpu, C_ACCENT);
    ui_label(68 + width, 340, "Memory", 12, C_MUTED);
    snprintf(text, sizeof(text), "%lu / %lu MB", used, total);
    ui_label(68 + width, 402, text, (width - 40) / 16, C_TEXT);
    draw_bar(68 + width, 470, width - 40, 8, memory, C_TERTIARY);
    ui_round_rect(24, 526, g_fb.w - 48, 470, 40, C_CARD);
    ui_text(g_fb.w - 75, 548, ">", &ui_regular, C_ACCENT);
    ui_label(44, 548, "Storage", 24, g_home_focus == 5 ? C_ACCENT : C_MUTED);
    const char *labels[] = { "userdata", "super", "cache", "boot", "recovery", "para" };
    for (int i = 0; i < 6; i++) {
        char path[160], target[160];
        snprintf(path, sizeof(path), "/dev/disk/by-partlabel/%s", labels[i]);
        ssize_t length = readlink(path, target, sizeof(target) - 1);
        if (length < 0 && i == 5) {
            snprintf(path, sizeof(path), "/dev/disk/by-partlabel/misc");
            length = readlink("/dev/disk/by-partlabel/misc", target, sizeof(target) - 1);
        }
        unsigned long long size = 0;
        if (length > 0) {
            target[length] = 0;
            const char *name = strrchr(target, '/');
            size = read_block_bytes(name ? name + 1 : target);
        }
        ui_label(44, 612 + i * 58, i == 5 ? "misc / para" : labels[i], 16, C_TEXT);
        const char *mode = i >= 3 ? "raw" : i == 1 && ui_system_mapping_exists() ? "mapped RO" : ui_block_mount_mode(path);
        if (size >= 1024 * 1024) snprintf(text, sizeof(text), "%llu MB / %s", size / (1024 * 1024), mode);
        else if (size) snprintf(text, sizeof(text), "%llu KiB / %s", size / 1024, mode);
        else snprintf(text, sizeof(text), "Unavailable");
        ui_text(g_fb.w - 44 - ui_text_width(&ui_regular, text), 612 + i * 58,
                text, &ui_regular, size ? C_TEXT : C_MUTED);
    }
    ui_label(30, 1030, network, (g_fb.w - 60) / 16, C_ACCENT);
    int has_touch = 0;
    for (int i = 0; i < g_ninputs; i++) if (g_inputs[i].is_touch && g_inputs[i].fd >= 0) has_touch = 1;
    ui_label(30, 1078, has_touch ? "Touch / Volume keys / Power confirm" : "KEY-ONLY: Volume select / Power confirm", 42, C_MUTED);
    ui_primary_button(24, 1150, g_fb.w - 48, 100,
              g_task.active ? "View running task" : "Install via ADB sideload", g_home_focus == 3);
    if (ui_saved_logs_available("/sys/fs/pstore"))
        ui_button(24, 1270, g_fb.w - 48, 70, "Saved logs (may be from older boot)", g_home_focus == 6);
    ui_button(24, 1350, 210, 64, "Screenshot", g_home_focus == ui_home_items() - 1);
    ui_label(250, 1365, g_capture_status, (g_fb.w - 274) / 10, C_MUTED);
    fill_rect(0, g_fb.h - 162, g_fb.w, 162, C_CARD);
    int button_width = (g_fb.w - 80) / 3;
    const char *actions[] = { "Files", "Terminal", "Reboot" };
    for (int i = 0; i < 3; i++) {
        int center = 24 + i * (button_width + 16) + button_width / 2;
        int y = g_fb.h - 112;
        int focused = g_home_focus == i;
        uint32_t ink = focused ? C_TEXT : C_MUTED;
        uint32_t surface = focused ? C_ACCENT_DK : C_CARD;
        if (focused) ui_round_rect(center - 66, y - 32, 132, 64, 32, surface);
        if (i == 0) {
            ui_round_rect(center - 21, y - 17, 21, 15, 4, ink);
            ui_round_rect(center - 21, y - 11, 42, 28, 5, ink);
        } else if (i == 1) {
            ui_round_rect(center - 23, y - 17, 46, 34, 6, ink);
            ui_round_rect(center - 19, y - 13, 38, 26, 3, surface);
            for (int k = -7; k <= 7; k++)
                fill_rect(center - 7 - abs(k), y + k, 5, 2, ink);
            fill_rect(center + 1, y + 6, 12, 3, ink);
        } else {
            ui_round_rect(center - 19, y - 17, 38, 38, 19, ink);
            ui_round_rect(center - 15, y - 13, 30, 30, 15, surface);
            fill_rect(center - 8, y - 18, 16, 12, surface);
            ui_round_rect(center - 2, y - 22, 5, 22, 2, ink);
        }
        ui_text(center - ui_text_width(&ui_regular, actions[i]) / 2, y + 40,
                actions[i], &ui_regular, ink);
    }
}

#include "silex-ui-storage.h"
#include "silex-ui-file-info.h"
#include "silex-ui-package.h"
#include "silex-ui-image.h"

static void dim_screen(void) {
    if (!g_fb.back) return;
    for (int y = 0; y < g_fb.h; y++) {
      uint32_t *p = (uint32_t *)(g_fb.back + (size_t)y * g_fb.f.line_length);
      for (int x = 0; x < g_fb.w; x++) {
        uint32_t c = p[x];
        uint32_t r = ((c >> 16) & 0xff) * 3 / 8;
        uint32_t g = ((c >> 8) & 0xff) * 3 / 8;
        uint32_t b = (c & 0xff) * 3 / 8;
        p[x] = 0xff000000U | (r << 16) | (g << 8) | b;
      }
    }
}

static void draw_reboot(void) {
    draw_home();
    dim_screen();
    int mx = 64, my = 320, mw = g_fb.w - 128, mh = 780;
    ui_round_rect(mx, my, mw, mh, 52, C_HIGH);
    ui_text(mx + 28, my + 18, "Reboot to", &ui_title, C_TEXT);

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
        ui_round_rect(mx + 28, iy, mw - 56, 86, 43, bd);
        ui_round_rect(mx + 30, iy + 2, mw - 60, 82, 41, bg);
        ui_text(mx + (mw - ui_text_width(&ui_regular, items[i])) / 2,
                iy + (86 - ui_regular.height) / 2, items[i], &ui_regular, fg);
    }
    ui_label(mx + 28, my + mh - 44, g_power_error, (mw - 56) / 16, C_DANGER);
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
    g_term.scroll_offset = 0;
}

static struct term_cell *term_line_at(int vis_row) {
    int base = (g_term.count > g_term.rows) ? (g_term.count - g_term.rows) : 0;
    int idx = (g_term.head + base + vis_row) % TERM_HIST;
    return g_term.lines[idx];
}

static struct term_cell *term_display_line_at(int row) {
    int base = g_term.count > g_term.rows ? g_term.count - g_term.rows : 0;
    int offset = g_term.scroll_offset < base ? g_term.scroll_offset : base;
    return g_term.lines[(g_term.head + base - offset + row) % TERM_HIST];
}

static void term_scroll(int lines) {
    int maximum = g_term.count > g_term.rows ? g_term.count - g_term.rows : 0;
    g_term.scroll_offset += lines;
    if (g_term.scroll_offset < 0) g_term.scroll_offset = 0;
    if (g_term.scroll_offset > maximum) g_term.scroll_offset = maximum;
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
        if (g_term.scroll_offset) term_scroll(1);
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
    int old_base = g_term.count > g_term.rows ? g_term.count - g_term.rows : 0;
    int cursor = old_base + g_term.cur_row;
    int first_visible = old_base - g_term.scroll_offset;
    int canvas_h = (g_term.kb_visible ? 1056 : 1560) - 128;
    g_term.cols = (g_fb.w - 32) / 16;
    if (g_term.cols > TERM_MAX_COLS) g_term.cols = TERM_MAX_COLS;
    g_term.rows = canvas_h / 32;
    if (g_term.rows < 4) g_term.rows = 4;
    int new_base = g_term.count > g_term.rows ? g_term.count - g_term.rows : 0;
    g_term.cur_row = cursor - new_base;
    if (g_term.cur_row < 0) g_term.cur_row = 0;
    if (g_term.cur_row >= g_term.rows) g_term.cur_row = g_term.rows - 1;
    if (g_term.cur_col >= g_term.cols) g_term.cur_col = g_term.cols - 1;
    if (g_term.scroll_offset) { g_term.scroll_offset = new_base - first_visible; term_scroll(0); }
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
        signal(SIGCHLD, SIG_DFL);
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
enum { SP_NONE = 0, SP_CTRL, SP_SHIFT, SP_SYM, SP_TAB, SP_ESC, SP_UP, SP_DN, SP_BKSP, SP_ENT, SP_SPC, SP_LEFT, SP_RIGHT, SP_HOME, SP_END };

/* Row 0: PC Linux bar (common across both layers) */
static const struct vkey KB_PC_ROW[10] = {
    {"Ctrl","Ctrl",0,0,14,SP_CTRL}, {"Tab","Tab",0,0,10,SP_TAB}, {"Esc","Esc",0,0,10,SP_ESC},
    {"Lf","Lf",0,0,11,SP_LEFT}, {"Rt","Rt",0,0,11,SP_RIGHT}, {"Up","Up",0,0,11,SP_UP},
    {"Dn","Dn",0,0,11,SP_DN}, {"Hm","Hm",0,0,11,SP_HOME}, {"End","End",0,0,11,SP_END}, {0}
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
    fill_rect(0, 0, g_fb.w, g_fb.h, C_BG);

    ui_round_rect(8, 48, g_fb.w - 16, 72, 32, C_CARD);
    int keys = !ui_has_touch();
    ui_text(18, 8, keys ? "Terminal / KEY-ONLY" : "Terminal", &ui_regular, C_TEXT);
    char status[64];
    if (g_term.scroll_offset) snprintf(status, sizeof(status), "History: %d lines", g_term.scroll_offset);
    else snprintf(status, sizeof(status), "Live output");
    ui_label(g_fb.w - 248, 8, status, 16, g_term.scroll_offset ? C_MUTED : C_ACCENT);
    ui_button(12, 56, 148, 56, "< Home", keys && g_term.key_focus == 0);
    ui_button(172, 56, 96, 56, "PgUp", keys && g_term.key_focus == 1);
    ui_button(280, 56, 96, 56, "PgDn", keys && g_term.key_focus == 2);
    ui_button(388, 56, 96, 56, "Live", keys && g_term.key_focus == 3);
    ui_button(g_fb.w - 166, 56, 154, 56, "Keyboard", keys ? g_term.key_focus == 4 : g_term.kb_visible);

    int output_bottom = g_term.kb_visible ? 1060 : g_fb.h;
    ui_round_rect(8, 124, g_fb.w - 16, output_bottom - 128, 24, C_BLACK);
    for (int r = 0; r < g_term.rows; r++) {
        struct term_cell *ln = term_display_line_at(r);
        int py = 128 + r * 32;
        for (int c = 0; c < g_term.cols; c++) {
            if (ln[c].ch != ' ')
                draw_char(16 + c * 16, py, ln[c].ch, 1, ln[c].fg, C_BLACK, 0);
        }
    }
    if (!g_term.scroll_offset && g_term.cur_row < g_term.rows && g_term.cur_col < g_term.cols)
        fill_rect(16 + g_term.cur_col * 16, 128 + g_term.cur_row * 32 + 26, 16, 4, C_ACCENT);

    /* Virtual Keyboard (y = 1060..1580, 5 rows) */
    if (g_term.kb_visible) {
        int ky0 = 1060;
        ui_round_rect(0, ky0, g_fb.w, g_fb.h - ky0, 14, C_CARD);
        int key_index = 5;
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
                int selected = keys && g_term.key_focus == key_index++;
                uint32_t bd = act || selected ? C_ACCENT : bg;
                ui_round_rect(x, ry, kw, 90, 22, bd);
                ui_round_rect(x + 2, ry + 2, kw - 4, 86, 20, bg);
                const char *txt = (g_term.shift_sticky && row[k].shf) ? row[k].shf : row[k].lbl;
                ui_text(x + (kw - ui_text_width(&ui_regular, txt)) / 2, ry + 30,
                        txt, &ui_regular, act ? C_ACCENT : C_TEXT);
                x += kw + 4;
            }
        }
    }
}

static void render_ui(void) {
    static int previous_view = -1;
    struct timespec begin, end;
    clock_gettime(CLOCK_MONOTONIC, &begin);
    ui_task_read();
    if (g_view == VIEW_BUSY && previous_view != VIEW_BUSY) g_view_line = -1;
    previous_view = g_view;
    if (g_view == VIEW_HOME) draw_home();
    else if (g_view == VIEW_REBOOT) draw_reboot();
    else if (g_view == VIEW_TERM) draw_term();
    else if (g_view == VIEW_FILES) draw_files();
    else if (g_view == VIEW_VIEWER) draw_viewer();
    else if (g_view == VIEW_BUSY) draw_busy();
    else if (g_view == VIEW_STORAGE) draw_storage();
    else if (g_view == VIEW_FILE_INFO) draw_file_info();
    else if (g_view == VIEW_PACKAGE) draw_package();
    else if (g_view == VIEW_IMAGE) draw_image();
    else if (g_view == VIEW_PC_FILES) draw_pc_files();
    if (g_sideload_dialog) draw_sideload_options();
    if (g_fb.fd >= 0) {
        int dimmed = g_idle_sec >= 30;
        if (!update_panel_brightness(dimmed) && dimmed) dim_screen();
    }
    fb_present();
    clock_gettime(CLOCK_MONOTONIC, &end);
    g_fb.render_us += (unsigned long long)((end.tv_sec - begin.tv_sec) * 1000000LL + (end.tv_nsec - begin.tv_nsec) / 1000);
    if (g_fb.fd >= 0) {
        FILE *stats = fopen("/run/silex-ui-render.env.tmp", "w");
        if (stats) {
            fprintf(stats, "pid=%ld\nframes=%llu\nbytes_written=%llu\nlast_bytes=%llu\nfull_frame_bytes=%zu\nrender_us=%llu\n",
                    (long)getpid(), g_fb.frames, g_fb.bytes_written, g_fb.last_bytes, g_fb.mapsz, g_fb.render_us);
            int touch_devices = 0, input_devices = 0;
            for (int i = 0; i < g_ninputs; i++) if (g_inputs[i].fd >= 0) {
                input_devices++;
                touch_devices += !!g_inputs[i].is_touch;
            }
            const char *views[] = { "home", "reboot", "terminal", "files", "viewer", "busy", "storage", "properties", "package", "image", "pc-files" };
            fprintf(stats, "view=%s\ntouch_devices=%d\ninput_devices=%d\nhome_focus=%d\nfile_focus=%d\nterminal_key_focus=%d\n",
                    views[g_view], touch_devices, input_devices, g_home_focus, g_file_focus, g_term.key_focus);
            fprintf(stats, "home_items=%d\n", ui_home_items());
            fprintf(stats, "task_id=%s\ntask_phase=%s\ntask_active=%d\n", g_task.id, g_task.phase, g_task.active);
            if (g_view == VIEW_FILE_INFO)
                fprintf(stats, "property_mount_found=%d\nproperty_fs=%s\nproperty_major=%u\nproperty_minor=%u\nproperty_readonly=%d\nproperty_deletable=%d\n",
                        g_file_mount.found, g_file_mount.filesystem, g_file_mount.device_major,
                        g_file_mount.device_minor, g_file_readonly, g_file_deletable);
            fclose(stats);
            if (rename("/run/silex-ui-render.env.tmp", "/run/silex-ui-render.env") < 0) unlink("/run/silex-ui-render.env.tmp");
        }
    }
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
    int result = silex_bcb_write(fd, bcb);
    int saved_errno = errno;
    ioctl(fd, BLKFLSBUF, 0);
    char check[32] = {0};
    lseek(fd, 0, SEEK_SET);
    ssize_t r = read(fd, check, sizeof(check) - 1);
    (void)r;
    close(fd);
    sync();
    ui_plog("write_bcb(%s): dev=%s result=%d readback='%.24s'", bcb, dev_path, result, check);
    if (result < 0) errno = saved_errno;
    return result;
}

static void do_power_action(int idx) {
    char install_id[sizeof(g_task.id)] = "";
    if (g_view == VIEW_BUSY) {
        if (idx != 0 || !ui_install_can_reboot()) return;
        snprintf(install_id, sizeof(install_id), "%s", g_task.id);
    }
    ui_task_read();
    const char *bcb = NULL;
    const char *msg = "Rebooting...";
    int is_poweroff = 0;
    if (idx == 0) { msg = "Rebooting to System..."; }
    else if (idx == 1) { bcb = "boot-recovery"; msg = "Rebooting to Recovery..."; }
    else if (idx == 2) { bcb = "bootonce-bootloader"; msg = "Rebooting to Bootloader..."; }
    else if (idx == 4) { is_poweroff = 1; msg = "Powering off..."; }
    else return;

    int power_locks[2];
    if (g_task.active || silex_operation_lock(power_locks) < 0) {
        g_view = VIEW_BUSY;
        return;
    }
    if (install_id[0]) {
        ui_task_read();
        if (strcmp(install_id, g_task.id) || !ui_install_can_reboot()) {
            silex_operation_unlock(power_locks);
            snprintf(g_notice, sizeof(g_notice), "Install result changed; review the current task");
            return;
        }
    }

    ui_plog("do_power_action: idx=%d bcb=%s poweroff=%d", idx, bcb ? bcb : "none", is_poweroff);

    /* Keep KD_GRAPHICS active so tty0 green kernel/init text never flashes back */
    fill_rect(0, 0, g_fb.w, g_fb.h, C_BG);
    draw_text_center(0, g_fb.h / 2 - 40, g_fb.w, 80, msg, 1, C_TEXT);
    fb_present();

    sync();
    if (silex_unmount_storage() < 0 || (bcb && write_bcb_label(bcb) < 0)) {
        snprintf(g_power_error, sizeof(g_power_error), "Power action failed: %s", strerror(errno));
        g_view = VIEW_REBOOT;
        silex_operation_unlock(power_locks);
        return;
    }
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
    silex_operation_unlock(power_locks);
}

static void term_send_bytes(const char *s, size_t n) {
    g_term.scroll_offset = 0;
    if (g_term.master_fd >= 0) {
        ssize_t w = write(g_term.master_fd, s, n);
        (void)w;
    }
}

static void term_activate_key(const struct vkey *key) {
    int sp = key->special;
    if (sp == SP_CTRL) { g_term.ctrl_sticky = !g_term.ctrl_sticky; return; }
    if (sp == SP_SHIFT) { g_term.shift_sticky = !g_term.shift_sticky; return; }
    if (sp == SP_SYM) {
        g_term.kb_sym = !g_term.kb_sym;
        g_term.shift_sticky = 0;
        g_term.key_focus = 5;
        for (int row = 0; row < 4; row++) {
            const struct vkey *keys = kb_row_ptr(row);
            for (int key = 0; key < 12 && keys[key].w_pct > 0; key++) if (keys[key].lbl) g_term.key_focus++;
        }
        return;
    }
    if (sp == SP_TAB) term_send_bytes("\t", 1);
    else if (sp == SP_ESC) term_send_bytes("\x1b", 1);
    else if (sp == SP_UP) term_send_bytes("\x1b[A", 3);
    else if (sp == SP_DN) term_send_bytes("\x1b[B", 3);
    else if (sp == SP_LEFT) term_send_bytes("\x1b[D", 3);
    else if (sp == SP_RIGHT) term_send_bytes("\x1b[C", 3);
    else if (sp == SP_HOME) term_send_bytes("\x1b[H", 3);
    else if (sp == SP_END) term_send_bytes("\x1b[F", 3);
    else if (sp == SP_BKSP) term_send_bytes("\x7f", 1);
    else if (sp == SP_ENT) term_send_bytes("\r", 1);
    else if (sp == SP_SPC) term_send_bytes(" ", 1);
    else {
        char character = g_term.shift_sticky ? key->shf_ch : key->ch;
        if (g_term.ctrl_sticky) {
            if (character >= 'a' && character <= 'z') character = (char)(character - 'a' + 1);
            else if (character >= 'A' && character <= 'Z') character = (char)(character - 'A' + 1);
            g_term.ctrl_sticky = 0;
        }
        if (g_term.shift_sticky) g_term.shift_sticky = 0;
        term_send_bytes(&character, 1);
    }
}

static void term_toolbar_action(int action) {
    if (action == 0) g_view = VIEW_HOME;
    else if (action == 1) term_scroll(g_term.rows / 2);
    else if (action == 2) term_scroll(-g_term.rows / 2);
    else if (action == 3) g_term.scroll_offset = 0;
    else { g_term.kb_visible = !g_term.kb_visible; term_update_winsz(); }
}

static void term_physical_key(uint16_t code) {
    if (ui_has_touch()) {
        if (code == KEY_VOLUMEUP) term_scroll(g_term.rows / 2);
        else if (code == KEY_VOLUMEDOWN) term_scroll(-g_term.rows / 2);
        else if (code == KEY_POWER) term_toolbar_action(4);
        return;
    }
    int count = 5;
    if (g_term.kb_visible) for (int row = 0; row < 5; row++) {
        const struct vkey *keys = kb_row_ptr(row);
        for (int key = 0; key < 12 && keys[key].w_pct > 0; key++) if (keys[key].lbl) count++;
    }
    if (g_term.key_focus >= count) g_term.key_focus = 0;
    if (code == KEY_VOLUMEUP || code == KEY_VOLUMEDOWN)
        g_term.key_focus = (g_term.key_focus + (code == KEY_VOLUMEUP ? count - 1 : 1)) % count;
    else if (code == KEY_POWER) {
        if (g_term.key_focus < 5) { term_toolbar_action(g_term.key_focus); return; }
        int index = 5;
        for (int row = 0; row < 5; row++) {
            const struct vkey *keys = kb_row_ptr(row);
            for (int key = 0; key < 12 && keys[key].w_pct > 0; key++)
                if (keys[key].lbl && index++ == g_term.key_focus) { term_activate_key(&keys[key]); return; }
        }
    }
}

static void handle_tap(int x, int y, int epfd) {
    if (ui_pages_tap(x, y)) return;
    if (g_view == VIEW_HOME) {
        if (x >= g_fb.w - 180 && y >= 104 && y < 168) { set_screen_sleep(1); return; }
        if (y >= g_fb.h - 140 && y <= g_fb.h - 40) {
            int width = (g_fb.w - 80) / 3;
            int action = (x - 24) / (width + 16);
            if (action == 0) ui_files_open(g_directory);
            else if (action == 1) { g_view = VIEW_TERM; term_start(epfd); }
            else if (action == 2) { g_reboot_focus = 0; g_view = VIEW_REBOOT; }
        } else if (y >= 1150 && y <= 1250) {
            if (g_task.active) ui_busy_open();
            else { g_sideload_wipe_cache = g_sideload_check = g_format_data = g_replace_super = g_install_confirm = g_dialog_focus = 0; g_sideload_dialog = 1; }
        } else if (x >= 24 && x < 234 && y >= 1350 && y < 1414) {
            ui_capture_screen();
        } else if (y >= 1270 && y <= 1340 && ui_saved_logs_available("/sys/fs/pstore")) {
            ui_files_open("/sys/fs/pstore");
        } else if (y >= 526 && y < 996) {
            int partition = y < 600 ? 0 : (y - 600) / 58;
            ui_storage_open(partition < 6 ? partition : 5);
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
            if (x <= 160) term_toolbar_action(0);
            else if (x >= 172 && x < 268) term_toolbar_action(1);
            else if (x >= 280 && x < 376) term_toolbar_action(2);
            else if (x >= 388 && x < 484) term_toolbar_action(3);
            else if (x >= g_fb.w - 166 && x < g_fb.w - 12) term_toolbar_action(4);
            return;
        }
        if (g_term.kb_visible && y >= 1060) {
            int r = (y - 1070) / 102;
            if (r < 0 || r >= 5) return;
            const struct vkey *row = kb_row_ptr(r);
            int kx = 6;
            for (int k = 0; k < 12 && row[k].w_pct > 0; k++) {
                int kw = (g_fb.w - 12) * row[k].w_pct / 100 - 4;
                if (row[k].lbl && x >= kx && x <= kx + kw) {
                    term_activate_key(&row[k]);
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
    if (code == KEY_VOLUMEUP) g_volume_up_at = monotonic_ms();
    if (code == KEY_VOLUMEDOWN) g_volume_down_at = monotonic_ms();

    if (g_vol_up && g_vol_dn && llabs(g_volume_up_at - g_volume_down_at) <= 250) {
        g_view = VIEW_HOME;
        g_notice[0] = 0;
        g_file_dialog = g_sideload_dialog = 0;
        return;
    }
    if (ui_pages_key(code)) return;
    if (g_view == VIEW_TERM) { term_physical_key(code); return; }
    if (g_view == VIEW_HOME) {
        int count = ui_home_items();
        if (code == KEY_VOLUMEUP) g_home_focus = (g_home_focus + count - 1) % count;
        else if (code == KEY_VOLUMEDOWN) g_home_focus = (g_home_focus + 1) % count;
        else if (code == KEY_POWER) {
            if (g_home_focus == 0) ui_files_open(g_directory);
            else if (g_home_focus == 1) { g_view = VIEW_TERM; term_start(epfd); }
            else if (g_home_focus == 2) { g_reboot_focus = 0; g_view = VIEW_REBOOT; }
            else if (g_home_focus == 3) {
                if (g_task.active) ui_busy_open();
                else { g_sideload_dialog = 1; g_sideload_wipe_cache = g_sideload_check = g_dialog_focus = g_install_confirm = g_format_data = g_replace_super = 0; }
            } else if (g_home_focus == 4) set_screen_sleep(1);
            else if (g_home_focus == 5) ui_storage_open(0);
            else if (g_home_focus == count - 1) ui_capture_screen();
            else ui_files_open("/sys/fs/pstore");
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

static int input_scaled_position(int value, int minimum, int maximum, int pixels) {
    if (maximum <= minimum || pixels <= 0) return 0;
    int64_t scaled = ((int64_t)value - minimum) * pixels / ((int64_t)maximum - minimum);
    if (scaled < 0) return 0;
    return scaled >= pixels ? pixels - 1 : (int)scaled;
}

static void input_sync_position(struct input_dev *device) {
    if (!device->is_touch) return;
    struct input_absinfo info;
    if (ioctl(device->fd, EVIOCGABS(ABS_MT_SLOT), &info) == 0) device->slot = info.value;
    for (int axis = 0; axis < 2; axis++) {
        int code = axis ? ABS_MT_POSITION_Y : ABS_MT_POSITION_X;
        int state[2] = { code, 0 }, value = 0, available = 0;
        /* Type-B coordinates live per slot, not necessarily in absinfo.value. */
        if (ioctl(device->fd, EVIOCGMTSLOTS(sizeof(state)), state) == 0) { value = state[1]; available = 1; }
        else if (ioctl(device->fd, EVIOCGABS(code), &info) == 0) { value = info.value; available = 1; }
        if (available) {
            if (axis) device->cur_y = input_scaled_position(value, device->min_y, device->max_y, g_fb.h);
            else device->cur_x = input_scaled_position(value, device->min_x, device->max_x, g_fb.w);
        }
    }
}

static void reset_input_gesture(struct input_dev *device) {
    device->touching = 0;
    device->slot = 0;
    g_vol_up = g_vol_dn = 0;
    g_volume_up_at = g_volume_down_at = 0;
    g_last_sleep_tap = 0;
}

/* Events between SYN_DROPPED and the next report do not describe a gesture. */
static int input_synchronization(struct input_dev *device, const struct input_event *event) {
    if (event->type == EV_SYN && event->code == SYN_DROPPED) {
        reset_input_gesture(device);
        device->dropped = 1;
        return 1;
    }
    if (!device->dropped) return 0;
    if (event->type == EV_SYN && event->code == SYN_REPORT) {
        input_sync_position(device);
        device->dropped = 0;
    }
    return 1;
}

static void init_inputs(int epfd) {
    for (int i = 0; i < 8; i++) {
        if (g_opened_ev[i]) continue;
        int index = 0;
        while (index < g_ninputs && g_inputs[index].fd >= 0) index++;
        if (index == 16) break;
        char path[64];
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;
        g_opened_ev[i] = 1;
        unsigned long evbits[4] = {0};
        ioctl(fd, EVIOCGBIT(0, sizeof(evbits)), evbits);
        if (index == g_ninputs) g_ninputs++;
        struct input_dev *d = &g_inputs[index];
        memset(d, 0, sizeof(*d));
        d->fd = fd;
        d->event_index = i;
        if (evbits[0] & (1UL << EV_ABS)) {
            struct input_absinfo ax = {0}, ay = {0};
            if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &ax) == 0 && ax.maximum > ax.minimum) {
                if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &ay) == 0 && ay.maximum > ay.minimum) {
                    d->is_touch = 1;
                    d->min_x = ax.minimum; d->max_x = ax.maximum;
                    d->min_y = ay.minimum; d->max_y = ay.maximum;
                }
            }
        }
        input_sync_position(d);
        struct epoll_event ev = { .events = EPOLLIN, .data.fd = fd };
        epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev);
    }
}

#define SCREEN_IDLE_TIMEOUT 60

static int screen_auto_sleep_due(void) {
    /* Keep an active task visible at reduced brightness. Manual sleep remains available. */
    return g_idle_sec >= SCREEN_IDLE_TIMEOUT && !(g_view == VIEW_BUSY && g_task.active);
}
static int g_bl_fd = -1;

/* Use the LCD backlight class where the kernel exposes adjustable brightness.
   GPIO-only builds retain software dimming and hardware on/off. */
static int update_panel_brightness(int dimmed) {
    static char brightness[PATH_MAX];
    static int normal, applied = -1;
    if (!brightness[0]) {
        DIR *entries = opendir("/sys/class/backlight");
        if (!entries) return 0;
        struct dirent *entry;
        while ((entry = readdir(entries))) {
            if (entry->d_name[0] == '.') continue;
            char path[PATH_MAX];
            snprintf(path, sizeof(path), "/sys/class/backlight/%s/max_brightness", entry->d_name);
            FILE *file = fopen(path, "r");
            if (!file) continue;
            int maximum = 0;
            int valid = fscanf(file, "%d", &maximum) == 1;
            fclose(file);
            if (!valid || maximum < 2 || maximum > 1000000) continue;
            snprintf(path, sizeof(path), "/sys/class/backlight/%s/brightness", entry->d_name);
            if (access(path, W_OK)) continue;
            normal = maximum * 60 / 100;
            if (normal < 2) normal = 2;
            snprintf(brightness, sizeof(brightness), "%s", path);
            break;
        }
        closedir(entries);
        if (!brightness[0]) return 0;
    }
    if (applied == dimmed) return 1;
    FILE *file = fopen(brightness, "w");
    if (!file) return 0;
    int value = dimmed < 0 ? 0 : dimmed ? (normal + 2) / 3 : normal;
    int written = fprintf(file, "%d\n", value);
    if (fclose(file) || written < 0) return 0;
    applied = dimmed;
    return 1;
}

static void set_backlight_gpio(int on) {
    if (update_panel_brightness(on ? 0 : -1)) return;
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
    } else {
        g_idle_sec = 0;
        g_wake_until = monotonic_ms() + 350;
        g_vol_up = g_vol_dn = 0;
        g_last_sleep_tap = 0;
        set_backlight_gpio(1);
        render_ui();
    }
}

static int touch_wake(int x, int y) {
    long long now = monotonic_ms();
    if (access("/run/silex-ui-trace-input", F_OK) == 0) {
        FILE *trace = fopen("/tmp/ui-input.log", "a");
        if (trace) {
            fprintf(trace, "%lld sleep=%d x=%d y=%d interval=%lld\n", now, g_sleeping, x, y, now - g_last_sleep_tap);
            fclose(trace);
        }
    }
    if (!g_sleeping) return now < g_wake_until;
    if (g_last_sleep_tap && now - g_last_sleep_tap <= 400 &&
        abs(x - g_last_sleep_x) < 80 && abs(y - g_last_sleep_y) < 80) {
        set_screen_sleep(0);
    } else {
        g_last_sleep_tap = now;
        g_last_sleep_x = x; g_last_sleep_y = y;
    }
    return 1;
}

int main(int argc, char **argv) {
    if (argc >= 4 && !strcmp(argv[1], "--preview")) {
        g_fb.fd = -1;
        g_fb.w = 720; g_fb.h = 1600;
        g_fb.f.line_length = 720 * 4;
        g_fb.mapsz = (size_t)g_fb.f.line_length * g_fb.h;
        g_fb.v.bits_per_pixel = 32;
        g_fb.v.red.offset = 16; g_fb.v.green.offset = 8; g_fb.v.blue.offset = 0;
        g_fb.back = calloc(1, g_fb.mapsz);
        if (!g_fb.back) return 1;
        if (!strcmp(argv[2], "files")) ui_files_open(argc > 4 ? argv[4] : "/tmp");
        else if (!strcmp(argv[2], "sideload")) g_sideload_dialog = 1;
        else if (!strcmp(argv[2], "terminal")) g_view = VIEW_TERM;
        else if (!strcmp(argv[2], "reboot")) g_view = VIEW_REBOOT;
        else if (!strcmp(argv[2], "storage")) ui_storage_open(0);
        else if (!strcmp(argv[2], "properties")) {
            snprintf(g_selected, sizeof(g_selected), "%s", argc > 4 ? argv[4] : "/etc/hostname");
            ui_file_info_open();
        }
        else if (!strcmp(argv[2], "zip")) {
            ui_files_open("/tmp");
            snprintf(g_selected, sizeof(g_selected), "/tmp/example-android.zip");
            g_file_dialog = 1;
        }
        else if (!strcmp(argv[2], "busy")) {
            g_view = VIEW_BUSY;
            snprintf(g_task.phase, sizeof(g_task.phase), "VERIFYING");
            snprintf(g_task.operation, sizeof(g_task.operation), "Android installation");
            snprintf(g_task.detail, sizeof(g_task.detail), "Reading back system partition");
        }
        render_ui();
        FILE *preview = fopen(argv[3], "wb");
        if (!preview) return 1;
        fprintf(preview, "P6\n%d %d\n255\n", g_fb.w, g_fb.h);
        for (int y = 0; y < g_fb.h; y++) {
            uint32_t *row = (uint32_t *)(g_fb.back + (size_t)y * g_fb.f.line_length);
            for (int x = 0; x < g_fb.w; x++) {
                unsigned char pixel[3] = { row[x] >> 16, row[x] >> 8, row[x] };
                fwrite(pixel, 1, 3, preview);
            }
        }
        fclose(preview);
        free(g_fb.back);
        return 0;
    }
    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_IGN);
    g_term.master_fd = -1;

    if (init_fb() < 0) {
        perror("silex-ui: init_fb");
        return 1;
    }

    int epfd = epoll_create1(0);
    init_inputs(epfd);
    set_backlight_gpio(1);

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
                    int was_busy = g_view == VIEW_BUSY && g_task.active;
                    if (was_busy) ui_task_read();
                    if (was_busy && !g_task.active) g_idle_sec = 0;
                    if (g_idle_sec < SCREEN_IDLE_TIMEOUT) g_idle_sec++;
                    if (screen_auto_sleep_due()) {
                        set_screen_sleep(1);
                    } else {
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
                if (!r || (r < 0 && errno != EAGAIN && errno != EINTR)) {
                    epoll_ctl(epfd, EPOLL_CTL_DEL, fd, NULL);
                    close(fd);
                    g_opened_ev[d->event_index] = 0;
                    reset_input_gesture(d);
                    d->fd = -1; d->is_touch = 0; d->dropped = 0;
                    need_redraw = 1;
                    continue;
                }
                int cnt = (r > 0) ? (int)(r / sizeof(ie[0])) : 0;
                for (int j = 0; j < cnt; j++) {
                    if (input_synchronization(d, &ie[j])) continue;
                    if (ie[j].type == EV_ABS && ie[j].code == ABS_MT_SLOT) {
                        d->slot = ie[j].value;
                        continue;
                    }
                    if (ie[j].type == EV_ABS && d->slot != 0) continue;
                    if (ie[j].type == EV_KEY && ie[j].code != BTN_TOUCH) {
                        g_idle_sec = 0;
                        if (g_sleeping) {
                            if (ie[j].code == KEY_POWER && ie[j].value == 1) set_screen_sleep(0);
                            continue;
                        }
                        if (monotonic_ms() < g_wake_until) continue;
                        handle_key(ie[j].code, ie[j].value, epfd);
                        need_redraw = 1;
                    } else if (d->is_touch) {
                        if (ie[j].type == EV_ABS && ie[j].code == ABS_MT_POSITION_X)
                            d->cur_x = input_scaled_position(ie[j].value, d->min_x, d->max_x, g_fb.w);
                        else if (ie[j].type == EV_ABS && ie[j].code == ABS_MT_POSITION_Y)
                            d->cur_y = input_scaled_position(ie[j].value, d->min_y, d->max_y, g_fb.h);
                        else if (ie[j].type == EV_ABS && ie[j].code == ABS_MT_TRACKING_ID) {
                            g_idle_sec = 0;
                            if (ie[j].value >= 0) d->touching = 1;
                            else if (d->touching) {
                                d->touching = 0;
                                if (touch_wake(d->cur_x, d->cur_y)) continue;
                                handle_tap(d->cur_x, d->cur_y, epfd);
                                need_redraw = 1;
                            }
                        } else if (ie[j].type == EV_KEY && ie[j].code == BTN_TOUCH) {
                            g_idle_sec = 0;
                            if (ie[j].value == 1) d->touching = 1;
                            else if (ie[j].value == 0 && d->touching) {
                                d->touching = 0;
                                if (touch_wake(d->cur_x, d->cur_y)) continue;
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
