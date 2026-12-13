/* The drawer only offers mutations implemented by the device-profile helper. */
#include <sys/sysmacros.h>
#include <linux/fscrypt.h>

static const char *storage_labels[] = { "userdata", "super", "cache", "boot", "recovery", "misc" };
static int g_storage_index, g_storage_focus, g_storage_confirm;
static struct {
    char device[PATH_MAX], fs[80], mountpoint[512], mode[80], encryption[120];
    unsigned long long size;
    int available, mounted;
} g_storage;

static void ui_storage_read(void) {
    memset(&g_storage, 0, sizeof(g_storage));
    snprintf(g_storage.fs, sizeof(g_storage.fs), "Unknown / encrypted / raw");
    snprintf(g_storage.mode, sizeof(g_storage.mode), "Not mounted");
    snprintf(g_storage.encryption, sizeof(g_storage.encryption), "Encryption state not assessed");
    char path[160];
    snprintf(path, sizeof(path), "/dev/disk/by-partlabel/%s", storage_labels[g_storage_index]);
    if (!realpath(path, g_storage.device)) {
        g_storage.device[0] = 0;
        if (g_storage_index == 5 && !realpath("/dev/disk/by-partlabel/para", g_storage.device))
            g_storage.device[0] = 0;
    }
    if (!g_storage.device[0]) return;
    int fd = open(g_storage.device, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    struct stat st;
    if (fd < 0) return;
    if (fstat(fd, &st) < 0 || !S_ISBLK(st.st_mode)) { close(fd); return; }
    g_storage.available = 1;
    unsigned char header[4096] = {0};
    ssize_t length = pread(fd, header, sizeof(header), 1024);
    close(fd);
    if (length == sizeof(header)) {
        if (header[56] == 0x53 && header[57] == 0xef) snprintf(g_storage.fs, sizeof(g_storage.fs), "ext4");
        else if (!memcmp(header, "\x10\x20\xf5\xf2", 4)) snprintf(g_storage.fs, sizeof(g_storage.fs), "f2fs");
        else if (!memcmp(header + 3072, "gDla", 4)) snprintf(g_storage.fs, sizeof(g_storage.fs), "Android logical partitions");
    }
    const char *device = strrchr(g_storage.device, '/');
    g_storage.size = read_block_bytes(device ? device + 1 : g_storage.device);
    FILE *file = fopen("/proc/self/mountinfo", "r");
    if (!file) return;
    char line[4096];
    while (fgets(line, sizeof(line), file)) {
        unsigned major_number, minor_number;
        char mountpoint[512], options[256];
        if (sscanf(line, "%*d %*d %u:%u %*s %511s %255s", &major_number, &minor_number, mountpoint, options) != 4) continue;
        if (major_number != major(st.st_rdev) || minor_number != minor(st.st_rdev)) continue;
        g_storage.mounted++;
        snprintf(g_storage.mountpoint, sizeof(g_storage.mountpoint), "%s", mountpoint);
        snprintf(g_storage.mode, sizeof(g_storage.mode), "%s", !strncmp(options, "rw,", 3) || !strcmp(options, "rw") ? "Mounted read/write" : "Mounted read-only");
    }
    fclose(file);
    if (g_storage.mounted > 1) snprintf(g_storage.mode, sizeof(g_storage.mode), "Multiple mounts; inspect in Terminal");
    if (g_storage_index == 0 && g_storage.mounted == 1) {
        fd = open("/mnt/data/media/0", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (fd >= 0) {
            struct fscrypt_get_policy_ex_arg policy = { .policy_size = sizeof(policy.policy) };
            if (ioctl(fd, FS_IOC_GET_ENCRYPTION_POLICY_EX, &policy) == 0)
                snprintf(g_storage.encryption, sizeof(g_storage.encryption), "Media policy v%u; keys not managed", policy.policy.version);
            else if (errno == ENODATA)
                snprintf(g_storage.encryption, sizeof(g_storage.encryption), "Media directory has no encryption policy");
            close(fd);
        }
    }
}

static void ui_storage_open(int index) {
    g_storage_index = index;
    g_storage_focus = 2;
    g_storage_confirm = 0;
    g_notice[0] = 0;
    ui_storage_read();
    g_view = VIEW_STORAGE;
}

static int ui_storage_supported(void) {
    return g_storage.available && g_storage_index < 2 &&
           (!strcmp(g_storage.fs, "ext4") || !strcmp(g_storage.fs, "f2fs"));
}

static int ui_storage_checker(void) {
    if (!strcmp(g_storage.fs, "ext4")) return access("/sbin/e2fsck", X_OK) == 0 || access("/usr/sbin/e2fsck", X_OK) == 0;
    if (!strcmp(g_storage.fs, "f2fs")) return access("/sbin/fsck.f2fs", X_OK) == 0 || access("/usr/sbin/fsck.f2fs", X_OK) == 0;
    return 0;
}

static int ui_storage_enabled(int action) {
    if (action < 2 || action == 8) return 1;
    if (!g_storage.available || g_task.active) return 0;
    if (g_storage_index == 1 && !strcmp(g_storage.fs, "Android logical partitions"))
        return action == 2 || action == 3 || (action == 5 && access("/dev/mapper/silex-files-system", F_OK) == 0);
    if (action == 2) return g_storage.mounted == 1;
    if (!ui_storage_supported()) return 0;
    if (action == 3 || action == 4) return !g_storage.mounted;
    if (action == 5) return g_storage.mounted != 0;
    return !g_storage.mounted && ui_storage_checker();
}

static void draw_storage(void) {
    draw_home();
    dim_screen();
    ui_storage_read();
    ui_round_rect(24, 260, g_fb.w - 48, 1060, 16, C_BG);
    ui_button(44, 282, 150, 66, "< Prev", g_storage_focus == 0);
    ui_button(g_fb.w - 194, 282, 150, 66, "Next >", g_storage_focus == 1);
    const char *label = storage_labels[g_storage_index];
    ui_text((g_fb.w - ui_text_width(&ui_regular, label)) / 2, 300, label, &ui_regular, C_TEXT);
    char text[256];
    ui_label(44, 378, g_storage.device[0] ? g_storage.device : "Partition unavailable", 40, C_MUTED);
    if (g_storage.size >= 1024 * 1024) snprintf(text, sizeof(text), "%llu MB  /  %s", g_storage.size / (1024 * 1024), g_storage.fs);
    else snprintf(text, sizeof(text), "%llu KiB  /  %s", g_storage.size / 1024, g_storage.fs);
    ui_label(44, 430, text, 40, C_TEXT);
    ui_label(44, 480, g_storage.mode, 40, C_TEXT);
    ui_label(44, 530, g_storage.mountpoint, 40, C_MUTED);
    ui_label(44, 574, g_notice[0] ? g_notice : g_storage.encryption, 40, g_notice[0] ? C_WARN : C_MUTED);
    const char *actions[] = { "Browse files", "Mount read-only", "Mount read/write...", "Unmount", "Check filesystem (no writes)", "Repair filesystem..." };
    for (int i = 0; i < 6; i++) {
        const char *text = actions[i];
        if (g_storage_confirm == i + 2) text = i == 2 ? "Confirm read/write mount" : "Confirm filesystem repair";
        if (ui_storage_enabled(i + 2)) ui_button(44, 650 + i * 88, g_fb.w - 88, 72, text, g_storage_focus == i + 2);
        else ui_disabled_button(44, 650 + i * 88, g_fb.w - 88, 72, text, g_storage_focus == i + 2);
    }
    ui_button(44, 1200, g_fb.w - 88, 72, "Close", g_storage_focus == 8);
    if (g_storage_index >= 2)
        ui_label(44, 1280, g_storage_index == 2 ? "Cache: diagnostic raw writer active" : "Protected partition: information only", 40, C_WARN);
    else if (g_storage_confirm) ui_label(44, 1280, "This action permits filesystem writes", 40, C_DANGER);
}

static void ui_storage_activate(int action) {
    if (action < 2) { ui_storage_open((g_storage_index + (action ? 1 : 5)) % 6); return; }
    if (action == 8) { g_view = VIEW_HOME; return; }
    ui_storage_read();
    if (!g_storage.available) { snprintf(g_notice, sizeof(g_notice), "Partition is unavailable"); return; }
    if (g_task.active) { ui_busy_open(); return; }
    if (g_storage_index == 1 && !strcmp(g_storage.fs, "Android logical partitions")) {
        if (action == 2 || action == 3) ui_android_files();
        else if (action == 5) ui_task_start("system-unmount", NULL);
        else snprintf(g_notice, sizeof(g_notice), "Use Android read-only logical mounts");
        return;
    }
    if (action == 2) {
        if (g_storage.mounted == 1) ui_files_open(g_storage.mountpoint);
        else snprintf(g_notice, sizeof(g_notice), "Mount read-only before browsing");
        return;
    }
    if (!ui_storage_supported()) { snprintf(g_notice, sizeof(g_notice), "No managed filesystem action for this target"); return; }
    if ((action == 6 || action == 7) && (!ui_storage_checker() || g_storage.mounted)) {
        snprintf(g_notice, sizeof(g_notice), g_storage.mounted ? "Unmount before offline check or repair" : "Filesystem checker is not installed");
        return;
    }
    if ((action == 3 || action == 4) && g_storage.mounted) {
        snprintf(g_notice, sizeof(g_notice), "Unmount before choosing a new access mode"); return;
    }
    if ((action == 4 || action == 7) && g_storage_confirm != action) {
        g_storage_confirm = action;
        return;
    }
    const char *operations[] = { "storage-mount-ro", "storage-mount-rw", "storage-unmount", "storage-fs-check", "storage-fs-repair" };
    ui_task_start(operations[action - 3], storage_labels[g_storage_index]);
    g_storage_confirm = 0;
}

static int ui_storage_key(uint16_t code) {
    if (code == KEY_VOLUMEUP || code == KEY_VOLUMEDOWN) {
        g_storage_focus = (g_storage_focus + (code == KEY_VOLUMEUP ? 8 : 1)) % 9;
        g_storage_confirm = 0;
    } else if (code == KEY_POWER) ui_storage_activate(g_storage_focus);
    return 1;
}

static int ui_storage_tap(int x, int y) {
    if (x < 44 || x > g_fb.w - 44) return 1;
    if (y >= 282 && y < 348) {
        if (x < 194) ui_storage_activate(0);
        else if (x > g_fb.w - 194) ui_storage_activate(1);
    } else if (y >= 650 && y < 1162 && (y - 650) % 88 < 72) ui_storage_activate((y - 650) / 88 + 2);
    else if (y >= 1200 && y < 1272) ui_storage_activate(8);
    return 1;
}
