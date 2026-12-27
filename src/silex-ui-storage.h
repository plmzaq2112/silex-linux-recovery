/* The drawer only offers mutations implemented by the device-profile helper. */
#include <sys/sysmacros.h>

static const char *storage_labels[] = { "userdata", "super", "cache", "boot", "recovery", "misc" };
static int g_storage_index, g_storage_focus, g_storage_confirm;
static struct {
    char device[PATH_MAX], fs[80], mountpoint[512], mode[80], encryption[120], private_data[120];
    unsigned long long size;
    int available, mounted;
} g_storage;

static const char *ui_media_encryption_status(int fd) {
    switch (silex_inode_encryption(fd)) {
    case UI_ENCRYPTION_NONE: return "Media folder has no fscrypt policy";
    case UI_ENCRYPTION_KEY_PRESENT: return "Encrypted media: key loaded";
    case UI_ENCRYPTION_KEY_REMOVING: return "Encrypted media: key removal pending";
    case UI_ENCRYPTION_KEY_ABSENT: return "Encrypted media: not decrypted";
    case UI_ENCRYPTION_KEY_UNKNOWN: return "Encrypted media: key status unavailable";
    case UI_ENCRYPTION_PROBE_UNAVAILABLE: return "Media encryption status unavailable";
    }
    return "Media encryption status unavailable";
}

static int ui_open_user_directory(int root, const char *name) {
    int parent = openat(root, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (parent < 0) return -1;
    int fd = openat(parent, "0", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    int open_error = errno;
    close(parent);
    errno = open_error;
    return fd;
}

static const char *ui_private_data_status(int root, dev_t device) {
    int fd = openat(root, "data", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0 && (errno == ENOENT || errno == ENOTDIR))
        fd = ui_open_user_directory(root, "user");
    if (fd < 0)
        return errno == ENOKEY ? "Private apps: not decrypted" : "Private apps: status unavailable";
    struct stat st;
    enum ui_encryption_status status = UI_ENCRYPTION_PROBE_UNAVAILABLE;
    if (fstat(fd, &st) == 0 && st.st_dev == device)
        status = silex_inode_encryption(fd);
    close(fd);
    switch (status) {
    case UI_ENCRYPTION_NONE: return "Private apps: no fscrypt policy";
    case UI_ENCRYPTION_KEY_PRESENT: return "Private apps: key loaded";
    case UI_ENCRYPTION_KEY_ABSENT: return "Private apps: not decrypted";
    case UI_ENCRYPTION_KEY_REMOVING: return "Private apps: key removal pending";
    default: return "Private apps: status unavailable";
    }
}

static const char *ui_storage_format(int fd, int system) {
    unsigned char header[1082];
    unsigned char geometry[4];
    if (system) {
        const off_t offsets[] = { 4096, 8192 };
        for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
            if (pread(fd, geometry, sizeof(geometry), offsets[i]) == sizeof(geometry) &&
                !memcmp(geometry, "gDla", sizeof(geometry)))
                return "liblp dynamic partitions";
        }
    }
    ssize_t length = pread(fd, header, sizeof(header), 0);
    if (length < 0) return "Format probe failed";
    if (length >= 8 && !memcmp(header, "LUKS\xba\xbe", 6)) {
        if (header[6] == 0 && header[7] == 1) return "LUKS1 (encrypted)";
        if (header[6] == 0 && header[7] == 2) return "LUKS2 (encrypted)";
        return "LUKS (unknown version)";
    }
    if (length >= 1082 && !memcmp(header + 1080, "\x53\xef", 2)) return "ext4";
    if (length >= 1028 && !memcmp(header + 1024, "\xe2\xe1\xf5\xe0", 4)) return "EROFS";
    if (length >= 1028 && !memcmp(header + 1024, "\x10\x20\xf5\xf2", 4)) return "F2FS";
    if (length >= 4 && !memcmp(header, "hsqs", 4)) return "SquashFS";
    if (system) {
        unsigned char descriptor[7];
        for (int sector = 16; sector < 32; sector++) {
            if (pread(fd, descriptor, sizeof(descriptor), sector * 2048) != sizeof(descriptor) ||
                memcmp(descriptor + 1, "CD001\x01", 6) || descriptor[0] == 255)
                break;
            if (descriptor[0] == 1) return "ISO 9660";
        }
    }
    return "Unrecognized format";
}

static void ui_storage_read(void) {
    memset(&g_storage, 0, sizeof(g_storage));
    snprintf(g_storage.fs, sizeof(g_storage.fs), "Unrecognized format");
    snprintf(g_storage.mode, sizeof(g_storage.mode), "Not mounted");
    if (g_storage_index == 0)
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
    snprintf(g_storage.fs, sizeof(g_storage.fs), "%s", ui_storage_format(fd, g_storage_index == 1));
    close(fd);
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
    struct ui_mount_info system;
    if (g_storage_index == 1 && ui_system_mount(&system)) {
        g_storage.mounted = 1;
        snprintf(g_storage.mountpoint, sizeof(g_storage.mountpoint), "%s", UI_SYSTEM_ROOT);
        snprintf(g_storage.mode, sizeof(g_storage.mode), "Mapped %s (%.59s)",
                 system.readonly ? "read-only" : "read/write", system.filesystem);
    }
    if (!strncmp(g_storage.fs, "LUKS", 4)) {
        const char *status = "LUKS unlock unavailable in this build";
        if (g_storage_index == 1 && g_storage.mounted)
            status = "LUKS System unlocked";
        else if (g_storage_index == 1 && access("/sbin/cryptsetup", X_OK) == 0)
            status = "Terminal: silex-unlock-system";
        snprintf(g_storage.encryption, sizeof(g_storage.encryption), "%s", status);
        return;
    }
    if (g_storage.mounted > 1) snprintf(g_storage.mode, sizeof(g_storage.mode), "Multiple mounts; inspect in Terminal");
    if (g_storage_index == 0 && !g_storage.mounted) {
        struct ui_mount_info data;
        if (ui_find_exact_mount("/mnt/data", &data))
            snprintf(g_storage.encryption, sizeof(g_storage.encryption), "Data mount uses a different device");
        else
            snprintf(g_storage.encryption, sizeof(g_storage.encryption), "Userdata unmounted; encryption unknown");
    }
    if (g_storage_index == 0 && g_storage.mounted == 1 && !strcmp(g_storage.mountpoint, "/mnt/data")) {
        int root = open("/mnt/data", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        struct stat mounted;
        if (root < 0 || fstat(root, &mounted) < 0 || mounted.st_dev != st.st_rdev) {
            if (root >= 0) close(root);
            snprintf(g_storage.encryption, sizeof(g_storage.encryption), "Userdata mount unavailable");
            return;
        }
        snprintf(g_storage.private_data, sizeof(g_storage.private_data), "%s",
                 ui_private_data_status(root, st.st_rdev));
        fd = ui_open_user_directory(root, "media");
        int media_error = errno;
        close(root);
        if (fd >= 0) {
            struct stat media;
            if (fstat(fd, &media) == 0 && media.st_dev == st.st_rdev)
                snprintf(g_storage.encryption, sizeof(g_storage.encryption), "%s", ui_media_encryption_status(fd));
            else
                snprintf(g_storage.encryption, sizeof(g_storage.encryption), "Media is on another mount");
            close(fd);
        } else
            snprintf(g_storage.encryption, sizeof(g_storage.encryption), "%s",
                     media_error == ENOKEY ? "Encrypted media: not decrypted" : "Media unavailable; encryption unknown");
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
           (!strcmp(g_storage.fs, "ext4") || !strcmp(g_storage.fs, "F2FS"));
}

static int ui_storage_checker(void) {
    if (!strcmp(g_storage.fs, "ext4")) return access("/sbin/e2fsck", X_OK) == 0 || access("/usr/sbin/e2fsck", X_OK) == 0;
    if (!strcmp(g_storage.fs, "F2FS")) return access("/sbin/fsck.f2fs", X_OK) == 0 || access("/usr/sbin/fsck.f2fs", X_OK) == 0;
    return 0;
}

static int ui_storage_enabled(int action) {
    if (action < 2 || action == 8) return 1;
    if (!g_storage.available || g_task.active) return 0;
    if (g_storage_index == 1)
        return (action == 2 && (g_storage.mounted || strncmp(g_storage.fs, "LUKS", 4))) ||
               (action == 3 && !g_storage.mounted && strncmp(g_storage.fs, "LUKS", 4)) ||
               (action == 5 && ui_system_mapping_exists());
    if (action == 2) return g_storage.mounted == 1;
    if (!ui_storage_supported()) return 0;
    if (action == 3 || action == 4) return !g_storage.mounted;
    if (action == 5) return g_storage.mounted != 0;
    return !g_storage.mounted && ui_storage_checker();
}

static void draw_storage(void) {
    fill_rect(0, 0, g_fb.w, g_fb.h, C_BG);
    ui_storage_read();
    ui_text(28, 76, "Storage", &ui_title, C_TEXT);
    ui_round_rect(24, 260, g_fb.w - 48, g_storage.private_data[0] ? 380 : 350, 16, C_CARD);
    ui_button(44, 282, 150, 66, "< Prev", g_storage_focus == 0);
    ui_button(g_fb.w - 194, 282, 150, 66, "Next >", g_storage_focus == 1);
    const char *label = g_storage_index == 1 ? "System (super)" : storage_labels[g_storage_index];
    ui_text((g_fb.w - ui_text_width(&ui_regular, label)) / 2, 300, label, &ui_regular, C_TEXT);
    char text[256];
    ui_label(44, 378, g_storage.device[0] ? g_storage.device : "Partition unavailable", 40, C_MUTED);
    if (g_storage.size >= 1024 * 1024) snprintf(text, sizeof(text), "%llu MB  /  %s", g_storage.size / (1024 * 1024), g_storage.fs);
    else snprintf(text, sizeof(text), "%llu KiB  /  %s", g_storage.size / 1024, g_storage.fs);
    ui_label(44, 430, text, 40, C_TEXT);
    ui_label(44, 480, g_storage.mode, 40, C_TEXT);
    ui_label(44, 530, g_storage.mountpoint, 40, C_MUTED);
    ui_label(44, 574, g_notice[0] ? g_notice : g_storage.encryption, 40, g_notice[0] ? C_WARN : C_MUTED);
    if (g_storage.private_data[0]) ui_label(44, 606, g_storage.private_data, 40, C_MUTED);
    const char *actions[] = { "Browse files", "Mount read-only", "Mount read/write...", "Unmount", "Check filesystem (no writes)", "Repair filesystem..." };
    for (int i = 0; i < 6; i++) {
        const char *text = actions[i];
        if (g_storage_confirm == i + 2) text = i == 2 ? "Confirm read/write mount" : "Confirm filesystem repair";
        if (ui_storage_enabled(i + 2)) ui_button(44, 650 + i * 88, g_fb.w - 88, 72, text, g_storage_focus == i + 2);
        else ui_disabled_button(44, 650 + i * 88, g_fb.w - 88, 72, text, g_storage_focus == i + 2);
    }
    ui_button(44, 1200, g_fb.w - 88, 72, "Back to Home", g_storage_focus == 8);
    if (g_storage_index >= 2)
        ui_label(44, 1280, g_storage_index == 2 ? "Cache: information only here" : "Protected partition: information only", 40, C_WARN);
    else if (g_storage_confirm) ui_label(44, 1280, "This action permits filesystem writes", 40, C_DANGER);
    if (g_storage_index == 0 && g_storage.private_data[0])
        ui_label(44, 1328, "Android screen lock status unavailable", 40, C_MUTED);
}

static void ui_storage_activate(int action) {
    if (action < 2) { ui_storage_open((g_storage_index + (action ? 1 : 5)) % 6); return; }
    if (action == 8) { g_view = VIEW_HOME; return; }
    ui_storage_read();
    if (!g_storage.available) { snprintf(g_notice, sizeof(g_notice), "Partition is unavailable"); return; }
    if (g_task.active) { ui_busy_open(); return; }
    if (g_storage_index == 1) {
        if ((action == 2 || action == 3) && ui_storage_enabled(action)) ui_android_files();
        else if (action == 5) ui_task_start("system-unmount", NULL);
        else snprintf(g_notice, sizeof(g_notice), "System browsing uses read-only mounts");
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
