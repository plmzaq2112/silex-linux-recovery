#include <sys/statvfs.h>
#include "silex-ui-mount-info.h"

static struct stat g_file_info;
static char g_file_link[PATH_MAX];
static struct ui_mount_info g_file_mount;
static int g_file_mode_known;
static int g_file_info_focus, g_delete_confirm, g_file_readonly, g_file_deletable;

static void ui_file_info_open(void) {
    g_file_dialog = 0;
    g_file_info_focus = g_delete_confirm = 0;
    g_notice[0] = g_delete_identity[0] = g_file_link[0] = 0;
    if (lstat(g_selected, &g_file_info) < 0) {
        snprintf(g_notice, sizeof(g_notice), "File is no longer available");
        g_view = VIEW_FILES;
        ui_files_load();
        return;
    }
    if (S_ISLNK(g_file_info.st_mode)) {
        ssize_t length = readlink(g_selected, g_file_link, sizeof(g_file_link) - 1);
        if (length >= 0) g_file_link[length] = 0;
    }
    memset(&g_file_mount, 0, sizeof(g_file_mount));
    FILE *mounts = fopen("/proc/self/mountinfo", "r");
    if (mounts) { ui_find_mount(mounts, g_selected, g_file_info.st_dev, &g_file_mount); fclose(mounts); }
    struct statvfs filesystem;
    g_file_mode_known = g_file_mount.found;
    g_file_readonly = g_file_mount.readonly;
    if (!g_file_mode_known && !S_ISLNK(g_file_info.st_mode) && statvfs(g_selected, &filesystem) == 0) {
        g_file_mode_known = 1;
        g_file_readonly = !!(filesystem.f_flag & ST_RDONLY);
    }
    g_file_deletable = S_ISREG(g_file_info.st_mode) && g_file_mode_known && !g_file_readonly &&
        (!strncmp(g_selected, "/tmp/", 5) || !strncmp(g_selected, "/mnt/", 5));
    snprintf(g_delete_identity, sizeof(g_delete_identity), "%llu:%llu:%lld:%lld",
             (unsigned long long)g_file_info.st_dev, (unsigned long long)g_file_info.st_ino,
             (long long)g_file_info.st_size,
             (long long)g_file_info.st_mtim.tv_sec * 1000000000LL + g_file_info.st_mtim.tv_nsec);
    g_view = VIEW_FILE_INFO;
}

static void draw_file_info(void) {
    fill_rect(0, 0, g_fb.w, g_fb.h, C_BG);
    ui_button(24, 30, 180, 68, "< Files", g_file_info_focus == 4);
    ui_text(28, 135, "File properties", &ui_title, C_TEXT);
    ui_label(28, 230, g_selected, 42, C_MUTED);
    char text[256];
    snprintf(text, sizeof(text), "Type: %s", S_ISREG(g_file_info.st_mode) ? "regular file" : S_ISLNK(g_file_info.st_mode) ? "symbolic link" : S_ISDIR(g_file_info.st_mode) ? "directory" : "special file");
    ui_label(28, 300, text, 42, C_TEXT);
    snprintf(text, sizeof(text), "Size: %lld bytes", (long long)g_file_info.st_size);
    ui_label(28, 355, text, 42, C_TEXT);
    snprintf(text, sizeof(text), "Mode: %04o  /  UID %u  /  GID %u", g_file_info.st_mode & 07777, g_file_info.st_uid, g_file_info.st_gid);
    ui_label(28, 410, text, 42, C_TEXT);
    if (g_file_mount.found)
        snprintf(text, sizeof(text), "FS: %s / %s / %u:%u", g_file_mount.filesystem,
                 g_file_readonly ? "RO" : "RW", g_file_mount.device_major, g_file_mount.device_minor);
    else snprintf(text, sizeof(text), "Filesystem: %s", !g_file_mode_known ? "mode unverified" : g_file_readonly ? "read-only" : "writable");
    ui_label(28, 465, text, 42, C_MUTED);
    struct tm changed;
    if (localtime_r(&g_file_info.st_mtime, &changed)) {
        strftime(text, sizeof(text), "Modified: %Y-%m-%d %H:%M:%S", &changed);
        ui_label(28, 520, text, 42, C_MUTED);
    }
    if (g_file_link[0]) ui_label(28, 575, g_file_link, 42, C_WARN);
    if (g_file_mount.found) {
        char relationship[PATH_MAX + 32];
        snprintf(relationship, sizeof(relationship), "Mount: %s", g_file_mount.path);
        ui_label(28, g_file_link[0] ? 620 : 575, relationship, 42, C_MUTED);
        if (!g_file_link[0]) {
            snprintf(relationship, sizeof(relationship), "Source: %s", g_file_mount.source);
            ui_label(28, 620, relationship, 42, C_MUTED);
        }
    }
    const char *actions[] = { "View text", "SHA256", g_delete_confirm ? "Confirm file deletion" : "Delete file...", "Export copy (up to 32 MiB)", "Back to Files", "Raw boot IMG..." };
    for (int i = 0; i < 6; i++) {
        int enabled = i == 4 || (i == 2 ? g_file_deletable : S_ISREG(g_file_info.st_mode));
        if (i == 3 && g_file_info.st_size > (32 << 20)) enabled = 0;
        if (enabled) ui_button(24, 680 + i * 100, g_fb.w - 48, 80, actions[i], g_file_info_focus == i);
        else ui_disabled_button(24, 680 + i * 100, g_fb.w - 48, 80, actions[i], g_file_info_focus == i);
    }
    ui_label(28, 1320, g_notice, 42, C_WARN);
    if (g_delete_confirm) ui_label(28, 1380, "The selected file will be removed", 42, C_DANGER);
    else if (!g_file_deletable) ui_label(28, 1380, "Delete unavailable for this file", 42, C_MUTED);
}

static void ui_file_info_activate(int action) {
    if (action == 5) { ui_image_open(); return; }
    if (action == 4) { ui_files_open(g_directory); return; }
    if (action == 3) {
        if (!S_ISREG(g_file_info.st_mode) || g_file_info.st_size > (32 << 20)) {
            snprintf(g_notice, sizeof(g_notice), "Export requires a regular file no larger than 32 MiB"); return;
        }
        ui_task_start("export", g_selected);
        return;
    }
    if (action < 2) {
        if (!S_ISREG(g_file_info.st_mode)) {
            snprintf(g_notice, sizeof(g_notice), "Links and device nodes are inspected without following them"); return;
        }
        if (action == 0) { g_view_line = 0; g_view = VIEW_VIEWER; }
        else ui_task_start("sha256", g_selected);
    } else {
        if (!g_file_deletable) { snprintf(g_notice, sizeof(g_notice), "Delete is restricted to writable user or temp files"); return; }
        if (g_task.active) { ui_busy_open(); return; }
        if (!g_delete_confirm) { g_delete_confirm = 1; return; }
        ui_task_start("delete", g_selected);
        g_delete_confirm = 0;
    }
}

static int ui_file_info_key(uint16_t code) {
    if (code == KEY_VOLUMEUP || code == KEY_VOLUMEDOWN) {
        g_file_info_focus = (g_file_info_focus + (code == KEY_VOLUMEUP ? 5 : 1)) % 6;
        g_delete_confirm = 0;
    } else if (code == KEY_POWER) ui_file_info_activate(g_file_info_focus);
    return 1;
}

static int ui_file_info_tap(int x, int y) {
    if (x >= 24 && x < g_fb.w - 24) {
        if (y >= 680 && y < 1260 && (y - 680) % 100 < 80) ui_file_info_activate((y - 680) / 100);
        else if (y >= 30 && y < 98 && x < 204) ui_file_info_activate(4);
    }
    return 1;
}
