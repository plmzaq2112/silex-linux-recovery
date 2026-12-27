/* Native application pages shared with the existing terminal renderer. */
#include <limits.h>
#include <sys/file.h>
#include <sys/sysmacros.h>
#include <sys/statvfs.h>
#include "silex-ui-mount-info.h"

#define UI_SYSTEM_ROOT "/mnt/android"
#define UI_SYSTEM_MAPPER "/dev/mapper/silex-files-system"
#define UI_SYSTEM_LUKS_MAPPER "/dev/mapper/silex-files-luks-system"

static int ui_system_mapping_exists(void) {
    return access(UI_SYSTEM_MAPPER, F_OK) == 0 || access(UI_SYSTEM_LUKS_MAPPER, F_OK) == 0;
}

static int ui_system_mount(struct ui_mount_info *mount) {
    struct stat device, target;
    const char *path = UI_SYSTEM_ROOT "/system";
    if ((stat(UI_SYSTEM_MAPPER, &device) < 0 && stat(UI_SYSTEM_LUKS_MAPPER, &device) < 0) ||
        !S_ISBLK(device.st_mode) ||
        lstat(path, &target) < 0 || !S_ISDIR(target.st_mode) || target.st_dev != device.st_rdev)
        return 0;
    FILE *file = fopen("/proc/self/mountinfo", "r");
    if (!file) return 0;
    ui_find_mount(file, path, target.st_dev, mount);
    fclose(file);
    return mount->found && !strcmp(mount->path, path);
}

#include "silex-operation-lock.h"
#include "silex-task-protocol.h"
#include "silex-task-json.h"

static int ui_storage_key(uint16_t code);
static int ui_storage_tap(int x, int y);
static void ui_file_info_open(void);
static int ui_file_info_key(uint16_t code);
static int ui_file_info_tap(int x, int y);
static void ui_package_open(void);
static int ui_package_key(uint16_t code);
static int ui_package_tap(int x, int y);
static void ui_image_open(void);
static int ui_image_key(uint16_t code);
static int ui_image_tap(int x, int y);

#define UI_FILES 1024
static char g_directory[PATH_MAX] = "/tmp";
static char g_file_history[16][PATH_MAX] = {"/tmp"};
static int g_history_index, g_history_count = 1;
static char g_selected[PATH_MAX];
static char g_notice[160];
static char g_delete_identity[160];
static int g_file_count, g_file_page, g_file_focus, g_view_line;
static int g_file_dialog, g_format_data, g_replace_super, g_install_confirm;
static int g_dialog_focus, g_sideload_dialog, g_busy_focus, g_sideload_check;
static int g_sideload_wipe_cache;
static int g_image_target, g_image_focus;
static struct ui_file { char name[NAME_MAX + 1]; mode_t mode; off_t size; } g_files[UI_FILES];
static struct silex_task_snapshot g_task;
static struct silex_task_snapshot g_last_valid_task;

static void ui_label(int x, int y, const char *text, int columns, uint32_t color) {
    char clipped[128];
    int n = 0;
    int available = columns * 16;
    if (available > g_fb.w - x - 24) available = g_fb.w - x - 24;
    while (text[n] && n < (int)sizeof(clipped) - 4) {
        clipped[n] = (unsigned char)text[n] < 32 ? ' ' : text[n];
        clipped[n + 1] = 0;
        if (ui_text_width(&ui_regular, clipped) > available) break;
        n++;
    }
    clipped[n] = 0;
    if (text[n]) {
        while (n > 0) {
            memcpy(clipped + n, "...", 4);
            if (ui_text_width(&ui_regular, clipped) <= available) break;
            n--;
        }
        if (!n) clipped[0] = 0;
    }
    ui_text(x, y, clipped, &ui_regular, color);
}

enum button_style { TONAL, PRIMARY, DISABLED };

static void ui_action(int x, int y, int w, int h, const char *label, int focus, enum button_style style) {
    int radius = (w < h ? w : h) / 2;
    uint32_t surface = style == PRIMARY ? C_ACCENT : style == DISABLED ? C_CARD :
                       focus ? C_ACCENT_DK : C_HIGH;
    uint32_t ink = style == PRIMARY ? C_ON_PRIMARY : style == DISABLED ? 0xff938f99 : C_TEXT;
    if (focus) {
        ui_round_rect(x, y, w, h, radius, C_ACCENT);
        ui_round_rect(x + 3, y + 3, w - 6, h - 6, radius - 3, C_BG);
        x += 6;
        y += 6;
        w -= 12;
        h -= 12;
        radius -= 6;
    }
    ui_round_rect(x, y, w, h, radius, surface);
    ui_text(x + (w - ui_text_width(&ui_regular, label)) / 2,
            y + (h - ui_regular.height) / 2, label, &ui_regular, ink);
}

static void ui_button(int x, int y, int w, int h, const char *label, int focus) {
    ui_action(x, y, w, h, label, focus, TONAL);
}

static void ui_primary_button(int x, int y, int w, int h, const char *label, int focus) {
    ui_action(x, y, w, h, label, focus, PRIMARY);
}

static void ui_disabled_button(int x, int y, int w, int h, const char *label, int focus) {
    ui_action(x, y, w, h, label, focus, DISABLED);
}

static void ui_switch_row(int y, const char *label, int enabled, int focus) {
    ui_round_rect(44, y, g_fb.w - 88, 72, 22, focus ? C_ACCENT_DK : C_CARD);
    ui_text(68, y + (72 - ui_regular.height) / 2, label, &ui_regular, C_TEXT);
    int x = g_fb.w - 150;
    ui_round_rect(x, y + 12, 82, 48, 24, enabled ? C_ACCENT : C_MUTED);
    if (!enabled) ui_round_rect(x + 3, y + 15, 76, 42, 21, C_HIGH);
    if (enabled) ui_round_rect(x + 40, y + 18, 36, 36, 18, C_ON_PRIMARY);
    else ui_round_rect(x + 12, y + 24, 24, 24, 12, C_MUTED);
}

static const char *ui_block_mount_mode(const char *path) {
    struct stat info;
    if (stat(path, &info) < 0 || !S_ISBLK(info.st_mode)) return "unavailable";
    FILE *file = fopen("/proc/self/mountinfo", "r");
    if (!file) return "unknown";
    char line[4096], options[256];
    const char *mode = "not mounted";
    while (fgets(line, sizeof(line), file)) {
        unsigned device_major, device_minor;
        if (sscanf(line, "%*d %*d %u:%u %*s %*s %255s", &device_major, &device_minor, options) != 3) continue;
        if (device_major == major(info.st_rdev) && device_minor == minor(info.st_rdev)) {
            mode = !strncmp(options, "rw,", 3) || !strcmp(options, "rw") ? "RW" : "RO";
            break;
        }
    }
    fclose(file);
    return mode;
}

static void ui_task_read_files(const char *state_path, const char *json_path) {
    typeof(g_task) previous = g_task;
    FILE *file = fopen(state_path, "r");
    if (!file) {
        int state_error = errno;
        if (g_task.active && !strcmp(g_task.phase, "STARTING") &&
            kill((pid_t)g_task.pid, 0) < 0 && errno == ESRCH) {
            g_task.active = 0;
            snprintf(g_task.phase, sizeof(g_task.phase), "FAILED");
            snprintf(g_task.error, sizeof(g_task.error), "Task service exited before creating a state record");
        } else if (g_task.active && strlen(g_task.id) == 32 && strcmp(g_task.phase, "PROTOCOL_ERROR") &&
                   !silex_task_owner_alive(&g_task)) {
            g_task.active = 0;
            snprintf(g_task.phase, sizeof(g_task.phase), "INTERRUPTED");
            snprintf(g_task.error, sizeof(g_task.error), "Task state is unavailable and its owner exited; inspect logs");
        } else if (state_error != ENOENT) {
            g_task.active = 1;
            g_task.progress_known = 0;
            snprintf(g_task.phase, sizeof(g_task.phase), "PROTOCOL_ERROR");
            snprintf(g_task.error, sizeof(g_task.error), "Cannot read task state; inspect from Terminal");
        } else if (json_path && access(json_path, F_OK) == 0 && strcmp(g_task.phase, "STARTING")) {
            g_task.active = 1;
            g_task.progress_known = 0;
            snprintf(g_task.phase, sizeof(g_task.phase), "PROTOCOL_ERROR");
            snprintf(g_task.error, sizeof(g_task.error), "Task projection is missing; inspect from Terminal");
        }
        return;
    }
    struct silex_task_snapshot candidate;
    const char *protocol_error = silex_task_parse(file, &candidate);
    fclose(file);
    if (!protocol_error && json_path) {
        /* JSON is published first. Retry brief publication skew without accepting it. */
        for (int attempt = 0; attempt < 3; attempt++) {
            FILE *authority = fopen(json_path, "r");
            protocol_error = authority ? silex_task_json_matches(authority, &candidate) : "Authoritative task JSON is unavailable";
            if (authority) fclose(authority);
            if (!protocol_error || attempt == 2) break;
            usleep(1000);
            file = fopen(state_path, "r");
            if (!file) { protocol_error = "Task projection disappeared"; break; }
            protocol_error = silex_task_parse(file, &candidate);
            fclose(file);
            if (protocol_error) break;
        }
    }
    if (!protocol_error && !silex_task_consistent(&g_last_valid_task, &candidate))
        protocol_error = "Task result or identity changed under the same ID";
    if (!protocol_error && g_last_valid_task.active && strcmp(g_last_valid_task.id, candidate.id) && silex_task_owner_alive(&g_last_valid_task))
        protocol_error = "Another result cannot replace the running task";
    if (protocol_error) {
        g_task = previous;
        g_task.active = 1;
        g_task.progress_known = 0;
        snprintf(g_task.phase, sizeof(g_task.phase), "PROTOCOL_ERROR");
        snprintf(g_task.error, sizeof(g_task.error), "%s; inspect from Terminal", protocol_error);
        return;
    }
    g_task = candidate;
    if (previous.active && !strcmp(previous.phase, "STARTING") && previous.pid != g_task.pid) {
        g_task = previous;
        if (kill((pid_t)g_task.pid, 0) < 0 && errno == ESRCH) {
            g_task.active = 0;
            snprintf(g_task.phase, sizeof(g_task.phase), "FAILED");
            snprintf(g_task.error, sizeof(g_task.error), "Task could not start; another operation may own the lock");
        }
        return;
    }
    g_last_valid_task = candidate;
    if (g_task.active && g_task.pid > 0) {
        if (!silex_task_owner_alive(&g_task)) {
            g_task.active = 0;
            snprintf(g_task.phase, sizeof(g_task.phase), "INTERRUPTED");
            snprintf(g_task.error, sizeof(g_task.error), "Task process exited without a final result; inspect logs");
        }
    }
}

static void ui_task_read(void) {
    ui_task_read_files("/run/silex-task/current.env", "/run/silex-task/current.json");
}

static int g_file_sort;

static int ui_file_compare(const void *left, const void *right) {
    const struct ui_file *a = left, *b = right;
    if (S_ISDIR(a->mode) != S_ISDIR(b->mode)) return S_ISDIR(a->mode) ? -1 : 1;
    if (g_file_sort >= 2 && S_ISREG(a->mode) != S_ISREG(b->mode))
        return S_ISREG(a->mode) ? -1 : 1;
    if (g_file_sort >= 2 && S_ISREG(a->mode) && a->size != b->size)
        return (a->size < b->size) == (g_file_sort == 2) ? -1 : 1;
    const char *first = g_file_sort == 1 ? b->name : a->name;
    const char *second = g_file_sort == 1 ? a->name : b->name;
    int order = strcasecmp(first, second);
    return order ? order : strcmp(first, second);
}

static void ui_files_next_sort(void) {
    g_file_sort = (g_file_sort + 1) % 4;
    qsort(g_files, g_file_count, sizeof(g_files[0]), ui_file_compare);
    g_file_page = 0;
    g_file_focus = g_file_count + 11;
}

#include "silex-fscrypt.h"

static int ui_find_exact_mount(const char *path, struct ui_mount_info *mount) {
    struct stat target;
    if (stat(path, &target) < 0) return 0;
    FILE *mounts = fopen("/proc/self/mountinfo", "r");
    if (!mounts) return 0;
    ui_find_mount(mounts, path, target.st_dev, mount);
    fclose(mounts);
    return mount->found && !strcmp(mount->path, path);
}

static const char *ui_files_mount_error(const char *path) {
    struct ui_mount_info mount;
    if (!strcmp(path, "/mnt/data") && !ui_find_exact_mount(path, &mount))
        return "Userdata is not mounted. Check Storage.";
    return NULL;
}

static void ui_files_load(void) {
    g_file_count = 0;
    g_file_focus = 0;
    g_file_page = 0;
    const char *mount_error = ui_files_mount_error(g_directory);
    if (mount_error) {
        snprintf(g_notice, sizeof(g_notice), "%s", mount_error);
        return;
    }
    DIR *directory = opendir(g_directory);
    if (!directory) {
        if (errno == ENOKEY)
            snprintf(g_notice, sizeof(g_notice), "Encrypted data: unlock required");
        else
            snprintf(g_notice, sizeof(g_notice), "Cannot open directory: %s", strerror(errno));
        return;
    }
    const char *access_error = silex_fscrypt_access_error(dirfd(directory));
    if (access_error) {
        closedir(directory);
        snprintf(g_notice, sizeof(g_notice), "%s", access_error);
        return;
    }
    struct dirent *entry;
    while ((entry = readdir(directory))) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        if (g_file_count == UI_FILES) {
            snprintf(g_notice, sizeof(g_notice), "Showing first %d entries", UI_FILES);
            break;
        }
        struct stat st;
        if (fstatat(dirfd(directory), entry->d_name, &st, AT_SYMLINK_NOFOLLOW) < 0) continue;
        struct ui_file *file = &g_files[g_file_count++];
        snprintf(file->name, sizeof(file->name), "%s", entry->d_name);
        file->mode = st.st_mode;
        file->size = st.st_size;
    }
    closedir(directory);
    qsort(g_files, g_file_count, sizeof(g_files[0]), ui_file_compare);
}

static int ui_file_rows(void) {
    int rows = (g_fb.h - 478) / 76;
    return rows > 0 ? rows : 1;
}

static void ui_files_show(const char *path) {
    if (path != g_directory) snprintf(g_directory, sizeof(g_directory), "%s", path);
    g_file_dialog = 0;
    g_view_line = -1;
    g_notice[0] = 0;
    ui_files_load();
    g_view = VIEW_FILES;
}

static void ui_files_open(const char *path) {
    if (strcmp(path, g_directory)) {
        if (g_history_index == (int)(sizeof(g_file_history) / sizeof(*g_file_history)) - 1) {
            memmove(g_file_history, g_file_history + 1, sizeof(g_file_history) - sizeof(*g_file_history));
            g_history_index--;
        }
        snprintf(g_file_history[++g_history_index], PATH_MAX, "%s", path);
        g_history_count = g_history_index + 1;
    }
    ui_files_show(path);
}

static void ui_files_history(int direction) {
    int next = g_history_index + direction;
    if (next < 0 || next >= g_history_count) return;
    g_history_index = next;
    ui_files_show(g_file_history[next]);
}

static void ui_files_refresh(void) {
    ui_files_show(g_directory);
    g_file_focus = g_file_count + 12;
}

static void ui_files_up(void) {
    char parent[PATH_MAX];
    snprintf(parent, sizeof(parent), "%s", g_directory);
    char *slash = strrchr(parent, '/');
    if (slash && slash != parent) *slash = 0;
    else strcpy(parent, "/");
    ui_files_open(parent);
}

static void ui_busy_open(void) {
    g_notice[0] = 0;
    g_view_line = -1;
    g_busy_focus = 0;
    g_view = VIEW_BUSY;
}

static void ui_task_start(const char *operation, const char *source) {
    if (access("/usr/local/sbin/silex-task", X_OK) < 0) {
        snprintf(g_notice, sizeof(g_notice), "Task service is unavailable");
        return;
    }
    ui_task_read();
    if (g_task.active) {
        snprintf(g_notice, sizeof(g_notice), "Another task is running");
        g_view = VIEW_BUSY;
        return;
    }
    pid_t pid = fork();
    if (pid == 0) {
        signal(SIGCHLD, SIG_DFL);
        setsid();
        int nullfd = open("/dev/null", O_RDWR);
        if (nullfd >= 0) {
            dup2(nullfd, 0); dup2(nullfd, 1); dup2(nullfd, 2);
        }
        char *argv[12] = { "silex-task", (char *)operation };
        int count = 2;
        if (source && *source) argv[count++] = (char *)source;
        int options = !strcmp(operation, "install") || !strcmp(operation, "check") || !strcmp(operation, "sideload");
        if (options && g_format_data) argv[count++] = "--format-data";
        if (options && g_replace_super) argv[count++] = "--replace-super";
        if (!strcmp(operation, "sideload") && g_sideload_check) argv[count++] = "--check";
        if (!strcmp(operation, "sideload") && g_sideload_wipe_cache) argv[count++] = "--wipe-cache";
        if (!strcmp(operation, "install") || (!strcmp(operation, "sideload") && !g_sideload_check)) argv[count++] = "--require-confirm";
        if (!strcmp(operation, "delete") || !strcmp(operation, "export")) { argv[count++] = "--file-identity"; argv[count++] = g_delete_identity; }
        if (!strncmp(operation, "image-", 6)) {
            argv[count++] = "--target"; argv[count++] = "boot";
            argv[count++] = "--file-identity"; argv[count++] = g_delete_identity;
            if (!strcmp(operation, "image-write")) argv[count++] = "--require-confirm";
        }
        argv[count] = NULL;
        execv("/usr/local/sbin/silex-task", argv);
        _exit(127);
    }
    if (pid < 0) {
        snprintf(g_notice, sizeof(g_notice), "Cannot start task: %s", strerror(errno));
        return;
    }
    snprintf(g_task.phase, sizeof(g_task.phase), "STARTING");
    snprintf(g_task.operation, sizeof(g_task.operation), "%s", operation);
    snprintf(g_task.detail, sizeof(g_task.detail), "Starting Recovery task");
    g_task.active = 1;
    g_task.pid = pid;
    g_task.id[0] = 0;
    g_file_dialog = 0;
    g_view_line = -1;
    g_notice[0] = 0;
    ui_busy_open();
}

static void ui_file_select(int index) {
    if (index < 0 || index >= g_file_count) return;
    struct ui_file *entry = &g_files[index];
    int length = snprintf(g_selected, sizeof(g_selected), "%s%s%s", g_directory,
                          !strcmp(g_directory, "/") ? "" : "/", entry->name);
    if (length < 0 || length >= (int)sizeof(g_selected)) {
        snprintf(g_notice, sizeof(g_notice), "Path is too long");
        return;
    }
    if (S_ISDIR(entry->mode)) {
        ui_files_open(g_selected);
        return;
    }
    if (S_ISLNK(entry->mode)) { ui_file_info_open(); return; }
    if (!S_ISREG(entry->mode)) {
        snprintf(g_notice, sizeof(g_notice), "Only regular files can be opened");
        return;
    }
    g_file_dialog = 1;
    g_dialog_focus = 0;
    g_install_confirm = g_format_data = g_replace_super = 0;
}

static void ui_text_lines(const char *path, int first, int top, int bottom) {
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    struct stat st;
    if (fd >= 0 && (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode))) {
        close(fd);
        fd = -1;
        errno = EINVAL;
    }
    FILE *file = fd >= 0 ? fdopen(fd, "r") : NULL;
    if (!file) {
        ui_label(32, top, strerror(errno), (g_fb.w - 64) / 16, C_WARN);
        return;
    }
    size_t capacity = 256 * 1024;
    char *content = malloc(capacity + 1);
    if (!content) { fclose(file); return; }
    if (first < 0 && st.st_size > (off_t)capacity) fseeko(file, st.st_size - capacity, SEEK_SET);
    size_t length = fread(content, 1, capacity, file);
    content[length] = 0;
    fclose(file);
    for (size_t i = 0; i < length; i++)
        if (!content[i]) content[i] = '?';
    if (first < 0) {
        int lines = 0;
        for (size_t i = 0; i < length; i++) if (content[i] == '\n') lines++;
        first = lines - (bottom - top) / 38;
        if (first < 0) first = 0;
    }
    char *cursor = content;
    int line_number = 0, y = top;
    while (*cursor && y + 32 <= bottom) {
        char *end = strchr(cursor, '\n');
        if (end) *end = 0;
        if (line_number++ >= first) {
            cursor[strcspn(cursor, "\r")] = 0;
            ui_label(32, y, cursor, (g_fb.w - 64) / 16, C_TEXT);
            y += 38;
        }
        if (!end) break;
        cursor = end + 1;
    }
    free(content);
}

static void draw_files(void) {
    fill_rect(0, 0, g_fb.w, g_fb.h, C_BG);
    ui_button(24, 30, 94, 64, "Home", g_file_focus == g_file_count + 1);
    if (g_history_index > 0)
        ui_button(126, 30, 62, 64, "<", g_file_focus == g_file_count + 8);
    else ui_disabled_button(126, 30, 62, 64, "<", 0);
    if (g_history_index + 1 < g_history_count)
        ui_button(196, 30, 62, 64, ">", g_file_focus == g_file_count + 9);
    else ui_disabled_button(196, 30, 62, 64, ">", 0);
    ui_button(g_fb.w - 174, 30, 150, 64, "Up", g_file_focus == g_file_count);
    if (ui_system_mapping_exists())
        ui_button(270, 30, 220, 64, "Unmount OS", g_file_focus == g_file_count + 7);
    ui_round_rect(24, 101, g_fb.w - 214, 52, 26, C_CARD);
    ui_label(40, 113, g_directory, (g_fb.w - 246) / 16, C_TEXT);
    ui_button(g_fb.w - 182, 101, 158, 52, "Refresh", g_file_focus == g_file_count + 12);
    const char *places[] = { "System", "Data", "SD", "Temp", "Root" };
    int width = (g_fb.w - 80) / 5;
    for (int i = 0; i < 5; i++) ui_button(24 + i * (width + 8), 160, width, 60, places[i], g_file_focus == g_file_count + 2 + i);
    fill_rect(24, 269, g_fb.w - 48, 2, C_BORDER);
    int rows = ui_file_rows();
    for (int row = 0; row < rows; row++) {
        int index = g_file_page * rows + row;
        if (index >= g_file_count) break;
        struct ui_file *entry = &g_files[index];
        int y = 273 + row * 76;
        ui_round_rect(24, y, g_fb.w - 48, 74, 24, index == g_file_focus ? C_ACCENT_DK : C_BG);
        if (S_ISDIR(entry->mode)) {
            ui_round_rect(45, y + 20, 22, 12, 3, C_WARN);
            ui_round_rect(45, y + 28, 42, 28, 4, C_WARN);
        } else {
            ui_round_rect(51, y + 18, 29, 38, 4, S_ISLNK(entry->mode) ? C_ACCENT : C_MUTED);
            fill_rect(57, y + 31, 17, 2, C_CARD);
            fill_rect(57, y + 39, 17, 2, C_CARD);
        }
        ui_label(124, y + 18, entry->name, (g_fb.w - (S_ISREG(entry->mode) ? 300 : 160)) / 16, C_TEXT);
        if (S_ISREG(entry->mode)) {
            char size[40];
            if (entry->size >= (1LL << 30)) snprintf(size, sizeof(size), "%.1fG", (double)entry->size / (1LL << 30));
            else if (entry->size >= (1 << 20)) snprintf(size, sizeof(size), "%.1fM", (double)entry->size / (1 << 20));
            else if (entry->size >= 1024) snprintf(size, sizeof(size), "%.1fK", (double)entry->size / 1024);
            else snprintf(size, sizeof(size), "%lldB", (long long)entry->size);
            ui_text(g_fb.w - 40 - ui_text_width(&ui_regular, size), y + 18, size, &ui_regular, C_MUTED);
        }
    }
    if (!g_file_count)
        ui_label(32, 290, g_notice[0] ? g_notice : "This folder is empty", 40,
                 g_notice[0] ? C_WARN : C_MUTED);
    if (g_file_count)
        ui_label(28, g_fb.h - 180, g_notice, (g_fb.w - 56) / 16, C_WARN);
    if (g_file_page > 0) ui_button(24, g_fb.h - 124, 180, 76, "< Previous", 0);
    else ui_disabled_button(24, g_fb.h - 124, 180, 76, "< Previous", 0);
    char count[48];
    snprintf(count, sizeof(count), "%d items | %d / %d", g_file_count, g_file_page + 1,
             g_file_count ? (g_file_count - 1) / rows + 1 : 1);
    ui_label(28, 230, count, 24, C_MUTED);
    const char *sort_labels[] = { "Name A-Z", "Name Z-A", "Size: small", "Size: large" };
    ui_button(g_fb.w - 224, 221, 200, 45, sort_labels[g_file_sort], g_file_focus == g_file_count + 11);
    ui_button(220, g_fb.h - 124, g_fb.w - 440, 76, "USB transfer", g_file_focus == g_file_count + 10);
    if ((g_file_page + 1) * rows < g_file_count)
        ui_button(g_fb.w - 204, g_fb.h - 124, 180, 76, "Next >", 0);
    else ui_disabled_button(g_fb.w - 204, g_fb.h - 124, 180, 76, "Next >", 0);
    if (g_file_dialog) {
        dim_screen();
        int top = 330;
        ui_round_rect(24, top, g_fb.w - 48, 1040, 48, C_HIGH);
        ui_label(44, top + 24, strrchr(g_selected, '/') + 1, (g_fb.w - 88) / 16, C_TEXT);
        ui_button(44, top + 90, g_fb.w - 88, 72, "View text", g_dialog_focus == 0);
        ui_button(44, top + 178, g_fb.w - 88, 72, "SHA256", g_dialog_focus == 1);
        ui_button(44, top + 266, g_fb.w - 88, 72, "Check ZIP", g_dialog_focus == 2);
        ui_switch_row(top + 354, "Erase userdata", g_format_data, g_dialog_focus == 3);
        ui_switch_row(top + 442, "Replace Silex super", g_replace_super, g_dialog_focus == 4);
        ui_primary_button(44, top + 530, g_fb.w - 88, 72, "Review installation...", g_dialog_focus == 5);
        ui_button(44, top + 618, g_fb.w - 88, 72, "Properties / delete...", g_dialog_focus == 6);
        ui_button(44, top + 706, g_fb.w - 88, 72, "Cancel", g_dialog_focus == 7);
        ui_label(44, top + 816, "Check ZIP shows package type and targets", 42, C_MUTED);
        ui_label(44, top + 866, g_format_data ? "Android: all userdata will be erased" : "Android: recovery partition preserved", 42, g_format_data ? C_DANGER : C_MUTED);
        ui_label(44, top + 916, "Silex ZIP runs its own root installer", 42, C_WARN);
    }
}

static void draw_pc_files(void) {
    fill_rect(0, 0, g_fb.w, g_fb.h, C_BG);
    ui_button(24, 30, 180, 68, "< Files", 1);
    ui_text(28, 132, "USB file transfer", &ui_title, C_TEXT);
    char status[64];
    read_net_str(status, sizeof(status));
    ui_text(28, 208, status, &ui_regular, C_ACCENT);
    ui_round_rect(24, 280, g_fb.w - 48, 332, 36, C_CARD);
    ui_text(44, 312, "Current folder", &ui_regular, C_MUTED);
    ui_paragraph(44, 370, g_directory, g_fb.w - 88, 5, C_TEXT);
    const char *access_status = ui_files_mount_error(g_directory);
    if (!access_status) {
        int fd = open(g_directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd < 0) {
            access_status = errno == ENOKEY ? "Encrypted data: unlock required" : "Folder unavailable";
        } else {
            access_status = silex_fscrypt_access_error(fd);
            struct statvfs volume;
            if (!access_status && !fstatvfs(fd, &volume) && (volume.f_flag & ST_RDONLY))
                access_status = "Read-only mount";
            close(fd);
        }
    }
    if (access_status) ui_label(44, 552, access_status, 42, C_WARN);
    ui_round_rect(24, 640, g_fb.w - 48, 520, 36, C_CARD);
    ui_text(44, 672, "On the computer", &ui_regular, C_TEXT);
    ui_paragraph(44, 732, "Connect USB and run adb devices. The phone appears as silex-recovery.", g_fb.w - 88, 3, C_MUTED);
    ui_text(44, 866, "adb -s silex-recovery pull /tmp .", &ui_regular, C_TEXT);
    ui_text(44, 924, "adb -s silex-recovery push FILE /tmp/", &ui_regular, C_TEXT);
    ui_paragraph(44, 990, "Use /tmp for uploads or choose a writable mount. Put paths with spaces in quotes.", g_fb.w - 88, 3, C_MUTED);
}

static void draw_viewer(void) {
    fill_rect(0, 0, g_fb.w, g_fb.h, C_BG);
    ui_button(24, 30, 160, 68, "< Files", 0);
    ui_label(28, 120, g_selected, (g_fb.w - 56) / 16, C_MUTED);
    ui_text_lines(g_selected, g_view_line, 190, g_fb.h - 150);
    ui_button(24, g_fb.h - 124, 200, 76, "< Previous", 0);
    ui_button(g_fb.w - 224, g_fb.h - 124, 200, 76, "Next >", 0);
}

static int ui_install_can_reboot(void) {
    return g_task.id[0] && !g_task.active && !strcmp(g_task.phase, "SUCCEEDED") &&
           (!strcmp(g_task.operation, "install") || !strcmp(g_task.operation, "sideload")) &&
           !strcmp(g_task.result_kind, g_task.operation);
}

static int ui_busy_can_cancel(void) {
    return g_task.active && (!strcmp(g_task.phase, "WAITING_SOURCE") ||
           !strcmp(g_task.phase, "PREFLIGHT") || !strcmp(g_task.phase, "AWAITING_CONFIRMATION"));
}

static void draw_busy(void) {
    fill_rect(0, 0, g_fb.w, g_fb.h, C_BG);
    int mounted = !g_task.active && !strcmp(g_task.operation, "system-mount") && !strcmp(g_task.phase, "SUCCEEDED");
    int reviewed = !g_task.active && (!strcmp(g_task.operation, "inspect") || !strcmp(g_task.operation, "check")) && !strcmp(g_task.phase, "SUCCEEDED");
    ui_button(24, 30, 200, 68, mounted ? "Open files" : reviewed ? "Review ZIP" : "< Home", g_busy_focus == 0);
    ui_text(32, 100, "Recovery task", &ui_title, C_TEXT);
    ui_label(32, 166, g_task.active ? "Auto-dim only; manual sleep runs task" :
             "Auto-sleep 60s; Power / double-tap wakes", (g_fb.w - 64) / 16, C_MUTED);
    ui_label(32, 206, g_task.operation, 32, C_ACCENT);
    const char *phase_label = g_task.phase;
    if (!strcmp(g_task.phase, "SUCCEEDED")) {
        if (!strcmp(g_task.result_kind, "preflight")) phase_label = "Preflight passed (no install)";
        else if (g_task.install_verified) phase_label = "Installation verified";
    }
    ui_label(32, 266, phase_label, 42, !strcmp(g_task.phase, "FAILED") ? C_DANGER : C_ACCENT);
    ui_label(32, 330, g_task.source, (g_fb.w - 64) / 16, C_MUTED);
    ui_label(32, 368, g_task.options, (g_fb.w - 64) / 16, C_MUTED);
    draw_bar(32, 400, g_fb.w - 64, 12, g_task.progress_known ? g_task.progress : 0, C_ACCENT);
    if (g_task.active && !g_task.progress_known) {
        int span = (g_fb.w - 64) / 5;
        int offset = (int)((monotonic_ms() / 15) % (g_fb.w - 64 - span));
        ui_round_rect(32 + offset, 402, span, 8, 4, C_ACCENT);
    }
    if (g_task.progress_known && g_task.bytes_total) {
        char bytes[180];
        snprintf(bytes, sizeof(bytes), "%s: %.1f / %.1f MiB (%d%%)", g_task.partition,
                 (double)g_task.bytes_done / (1 << 20), (double)g_task.bytes_total / (1 << 20), g_task.progress);
        ui_label(32, 450, bytes, (g_fb.w - 64) / 16, C_TEXT);
    } else ui_label(32, 450, g_task.detail, (g_fb.w - 64) / 16, C_TEXT);
    ui_label(32, 506, g_task.error, (g_fb.w - 64) / 16, C_DANGER);
    ui_label(32, 548, g_notice, (g_fb.w - 64) / 16, C_WARN);
    int awaiting = g_task.active && !strcmp(g_task.phase, "AWAITING_CONFIRMATION");
    if (awaiting) ui_button(32, 580, g_fb.w - 64, 76, "Confirm writing partitions", g_busy_focus == 5);
    ui_text_lines(g_task.log[0] ? g_task.log : "/run/silex-sideload/install.log",
                  g_view_line, awaiting ? 680 : 580, g_fb.h - 150);
    ui_button(24, g_fb.h - 124, 200, 76, "< Log", g_busy_focus == 3);
    ui_button(248, g_fb.h - 124, g_fb.w - 496, 76, "Export", g_busy_focus == 2);
    ui_button(g_fb.w - 224, g_fb.h - 124, 200, 76, "Live log", g_busy_focus == 4);
    if (ui_busy_can_cancel())
        ui_button(g_fb.w - 248, 30, 224, 68, "Cancel safely", g_busy_focus == 1);
    else if (ui_install_can_reboot())
        ui_button(g_fb.w - 248, 30, 224, 68, "Reboot system", g_busy_focus == 1);
}

static void ui_task_cancel(void) {
    if (!ui_busy_can_cancel()) return;
    if (strlen(g_task.id) != 32) return;
    FILE *file = fopen("/run/silex-task/cancel.tmp", "w");
    if (!file) return;
    fprintf(file, "%s\n", g_task.id);
    fclose(file);
    if (!rename("/run/silex-task/cancel.tmp", "/run/silex-task/cancel"))
        snprintf(g_notice, sizeof(g_notice), "Cancel requested at next preflight boundary");
}

static void ui_task_confirm(void) {
    if (!g_task.active || strcmp(g_task.phase, "AWAITING_CONFIRMATION") ||
        strlen(g_task.id) != 32 || strspn(g_task.id, "0123456789abcdef") != 32) return;
    FILE *file = fopen("/run/silex-task/confirm.tmp", "w");
    if (!file) return;
    fprintf(file, "%s\n", g_task.id);
    fclose(file);
    if (!rename("/run/silex-task/confirm.tmp", "/run/silex-task/confirm"))
        snprintf(g_notice, sizeof(g_notice), "Write confirmation sent for this task");
}

static int ui_log_task_matches(const char *identity) {
    FILE *file = fopen("/run/silex-task/current.env", "r");
    if (!file) return 0;
    struct silex_task_snapshot snapshot;
    const char *error = silex_task_parse(file, &snapshot);
    fclose(file);
    if (!error) {
        file = fopen("/run/silex-task/current.json", "r");
        if (!file) return 0;
        error = silex_task_json_matches(file, &snapshot);
        fclose(file);
    }
    return !error && !strcmp(snapshot.id, identity);
}

static void ui_export_log(void) {
    /* Export a bounded snapshot into tmpfs, never onto a flashing target. */
    if (strlen(g_task.id) != 32 || strspn(g_task.id, "0123456789abcdef") != 32) return;
    if (!ui_log_task_matches(g_task.id)) {
        snprintf(g_notice, sizeof(g_notice), "Task changed; open its current result before exporting");
        return;
    }
    mkdir("/tmp/silex-logs", 0700);
    char path[128], temporary[160];
    snprintf(path, sizeof(path), "/tmp/silex-logs/%s.log", g_task.id);
    snprintf(temporary, sizeof(temporary), "/tmp/silex-logs/%s-XXXXXX", g_task.id);
    int source = open(g_task.log, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    struct stat st;
    if (source < 0) return;
    if (fstat(source, &st) < 0 || !S_ISREG(st.st_mode)) { close(source); return; }
    int target = mkstemp(temporary);
    if (target < 0) { close(source); return; }
    char buffer[8192];
    size_t remaining = 4 * 1024 * 1024;
    int failed = 0;
    while (remaining) {
        ssize_t count = read(source, buffer, remaining < sizeof(buffer) ? remaining : sizeof(buffer));
        if (count <= 0) { if (count < 0) failed = 1; break; }
        size_t done = 0;
        while (done < (size_t)count) {
            ssize_t wrote = write(target, buffer + done, count - done);
            if (wrote <= 0) { failed = 1; break; }
            done += wrote;
        }
        if (failed) break;
        remaining -= count;
    }
    if (fsync(target) < 0) failed = 1;
    close(source); close(target);
    if (!ui_log_task_matches(g_task.id)) failed = 1;
    if (!failed && rename(temporary, path) < 0) failed = 1;
    if (failed) unlink(temporary);
    snprintf(g_notice, sizeof(g_notice), failed ? "Log export failed" : "adb pull %s", path);
}

static int ui_sideload_has_android(void) {
    int fd = open("/dev/block/by-name/super", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return 0;
    char magic[4];
    int found = (pread(fd, magic, sizeof(magic), 4096) == sizeof(magic) && !memcmp(magic, "gDla", 4)) ||
                (pread(fd, magic, sizeof(magic), 8192) == sizeof(magic) && !memcmp(magic, "gDla", 4));
    close(fd);
    return found;
}

static void draw_sideload_options(void) {
    fill_rect(0, 0, g_fb.w, g_fb.h, C_BG);
    ui_text(28, 76, "ADB sideload", &ui_title, C_TEXT);
    ui_round_rect(24, 330, g_fb.w - 48, 214, 36, C_CARD);
    ui_label(44, 356, "Package source", 36, C_ACCENT);
    ui_label(44, 414, "On PC: adb sideload <package.zip>", 36, C_MUTED);
    ui_label(44, 460, "Target: package-defined partitions", 36, C_MUTED);
    ui_label(44, 506, "Recovery partition is preserved", 36, C_MUTED);
    ui_switch_row(580, "Verify package only", g_sideload_check, g_dialog_focus == 0);
    const char *data_mode = g_sideload_wipe_cache ? "Data and cache: erase both" :
                            g_format_data ? "Data: format userdata" : "Data: keep userdata";
    ui_button(44, 668, g_fb.w - 88, 72, data_mode, g_dialog_focus == 1);
    ui_switch_row(756, "Replace Silex super", g_replace_super, g_dialog_focus == 2);
    ui_primary_button(44, 844, g_fb.w - 88, 72, g_install_confirm ? "Confirm and wait for package" : "Start sideload...", g_dialog_focus == 3);
    ui_button(44, 960, g_fb.w - 88, 72, "Cancel", g_dialog_focus == 4);
    if (g_format_data && !g_sideload_check)
        ui_label(44, 1070, g_sideload_wipe_cache ? "Userdata and cache will be erased" : "All userdata will be erased", 40, C_DANGER);
}

static void ui_dialog_activate(int row) {
    if (g_sideload_dialog) {
        if (row == 0) { g_sideload_check ^= 1; g_sideload_wipe_cache = 0; g_install_confirm = 0; }
        else if (row == 1) {
            if (g_sideload_wipe_cache) g_sideload_wipe_cache = g_format_data = 0;
            else if (g_format_data && !g_sideload_check && !g_replace_super && ui_sideload_has_android())
                g_sideload_wipe_cache = 1;
            else g_format_data ^= 1;
            g_install_confirm = 0;
        }
        else if (row == 2) { g_replace_super ^= 1; g_sideload_wipe_cache = 0; g_install_confirm = 0; }
        else if (row == 3) {
            if (g_install_confirm) { g_sideload_dialog = 0; ui_task_start("sideload", NULL); }
            else g_install_confirm = 1;
        } else { g_sideload_dialog = 0; g_install_confirm = 0; }
        return;
    }
    if (row == 0) { g_view_line = 0; g_view = VIEW_VIEWER; g_file_dialog = 0; }
    else if (row == 1) ui_task_start("sha256", g_selected);
    else if (row == 2) ui_task_start("check", g_selected);
    else if (row == 3) { g_format_data ^= 1; g_install_confirm = 0; }
    else if (row == 4) { g_replace_super ^= 1; g_install_confirm = 0; }
    else if (row == 5) ui_task_start("inspect", g_selected);
    else if (row == 6) ui_file_info_open();
    else g_file_dialog = 0;
}

static void ui_android_files(void) {
    struct ui_mount_info mount;
    if (ui_system_mount(&mount)) ui_files_open(UI_SYSTEM_ROOT);
    else ui_task_start("system-mount", NULL);
}

static void ui_busy_back(void) {
    if (!g_task.active && !strcmp(g_task.operation, "system-mount") && !strcmp(g_task.phase, "SUCCEEDED"))
        ui_files_open("/mnt/android");
    else if (!g_task.active && (!strcmp(g_task.operation, "inspect") || !strcmp(g_task.operation, "check")) && !strcmp(g_task.phase, "SUCCEEDED")) {
        snprintf(g_selected, sizeof(g_selected), "%s", g_task.source);
        ui_package_open();
    }
    else g_view = VIEW_HOME;
}

static int ui_pages_key(uint16_t code) {
    if (g_view == VIEW_IMAGE) return ui_image_key(code);
    if (g_view == VIEW_PACKAGE) return ui_package_key(code);
    if (g_view == VIEW_FILE_INFO) return ui_file_info_key(code);
    if (g_view == VIEW_STORAGE) return ui_storage_key(code);
    int direction = code == KEY_VOLUMEUP ? -1 : code == KEY_VOLUMEDOWN ? 1 : 0;
    if (g_file_dialog || g_sideload_dialog) {
        int count = g_sideload_dialog ? 5 : 8;
        if (direction) g_dialog_focus = (g_dialog_focus + direction + count) % count;
        else if (code == KEY_POWER) ui_dialog_activate(g_dialog_focus);
        return 1;
    }
    if (g_view == VIEW_PC_FILES) {
        if (code == KEY_POWER) ui_files_refresh();
        return 1;
    }
    if (g_view == VIEW_FILES) {
        int count = g_file_count + 13;
        if (direction) {
            do {
                g_file_focus = (g_file_focus + direction + count) % count;
            } while ((g_file_focus == g_file_count + 8 && !g_history_index) ||
                     (g_file_focus == g_file_count + 9 && g_history_index + 1 >= g_history_count));
            if (g_file_focus < g_file_count) g_file_page = g_file_focus / ui_file_rows();
        } else if (code == KEY_POWER) {
            if (g_file_focus < g_file_count) ui_file_select(g_file_focus);
            else if (g_file_focus == g_file_count) ui_files_up();
            else if (g_file_focus == g_file_count + 1) g_view = VIEW_HOME;
            else if (g_file_focus == g_file_count + 2) ui_android_files();
            else if (g_file_focus == g_file_count + 7) ui_task_start("system-unmount", NULL);
            else if (g_file_focus == g_file_count + 8) ui_files_history(-1);
            else if (g_file_focus == g_file_count + 9) ui_files_history(1);
            else if (g_file_focus == g_file_count + 10) g_view = VIEW_PC_FILES;
            else if (g_file_focus == g_file_count + 11) ui_files_next_sort();
            else if (g_file_focus == g_file_count + 12) ui_files_refresh();
            else {
                const char *paths[] = { "/mnt/data", "/mnt/sd", "/tmp", "/" };
                ui_files_open(paths[g_file_focus - g_file_count - 3]);
            }
        }
        return 1;
    }
    if (g_view == VIEW_BUSY) {
        int count = g_task.active && !strcmp(g_task.phase, "AWAITING_CONFIRMATION") ? 6 : 5;
        int top_action = ui_install_can_reboot() || ui_busy_can_cancel();
        if (g_busy_focus >= count || (g_busy_focus == 1 && !top_action)) g_busy_focus = 0;
        if (direction) {
            g_busy_focus = (g_busy_focus + direction + count) % count;
            if (g_busy_focus == 1 && !top_action)
                g_busy_focus += direction;
        }
        else if (code == KEY_POWER) {
            if (g_busy_focus == 0) ui_busy_back();
            else if (g_busy_focus == 1) {
                if (ui_install_can_reboot()) do_power_action(0);
                else ui_task_cancel();
            }
            else if (g_busy_focus == 2) ui_export_log();
            else if (g_busy_focus == 3) g_view_line = g_view_line > 10 ? g_view_line - 10 : 0;
            else if (g_busy_focus == 4) g_view_line = -1;
            else ui_task_confirm();
        }
        return 1;
    }
    if (g_view == VIEW_VIEWER) {
        if (direction) {
            g_view_line += direction * 10;
            if (g_view_line < 0) g_view_line = 0;
        } else if (code == KEY_POWER) g_view = g_view == VIEW_VIEWER ? VIEW_FILES : VIEW_HOME;
        return 1;
    }
    return 0;
}

static int ui_pages_tap(int x, int y) {
    if (g_view == VIEW_IMAGE) return ui_image_tap(x, y);
    if (g_view == VIEW_PACKAGE) return ui_package_tap(x, y);
    if (g_view == VIEW_FILE_INFO) return ui_file_info_tap(x, y);
    if (g_view == VIEW_STORAGE) return ui_storage_tap(x, y);
    if (g_sideload_dialog) {
        if (x >= 44 && x < g_fb.w - 44) {
            if (y >= 580 && y < 916 && (y - 580) % 88 < 72) ui_dialog_activate((y - 580) / 88);
            else if (y >= 960 && y < 1032) ui_dialog_activate(4);
        }
        return 1;
    }
    if (g_view == VIEW_BUSY) {
        if (y < 110 && x < 224) ui_busy_back();
        else if ((ui_install_can_reboot() || ui_busy_can_cancel()) &&
                 y >= 30 && y < 98 && x >= g_fb.w - 248 && x < g_fb.w - 24) {
            if (ui_install_can_reboot()) do_power_action(0);
            else ui_task_cancel();
        }
        else if (y >= 580 && y < 656 && x >= 32 && x < g_fb.w - 32) ui_task_confirm();
        else if (y > g_fb.h - 140) {
            if (x >= 248 && x < g_fb.w - 248) ui_export_log();
            else g_view_line = x < g_fb.w / 2 ? (g_view_line > 10 ? g_view_line - 10 : 0) : -1;
        }
        return 1;
    }
    if (g_view == VIEW_VIEWER) {
        if (y < 110 && x < 200) g_view = VIEW_FILES;
        else if (y > g_fb.h - 140) g_view_line = x < g_fb.w / 2 ? (g_view_line > 10 ? g_view_line - 10 : 0) : g_view_line + 10;
        return 1;
    }
    if (g_view == VIEW_PC_FILES) {
        if (x >= 24 && x < 204 && y >= 30 && y < 98) ui_files_refresh();
        return 1;
    }
    if (g_view != VIEW_FILES) return 0;
    if (g_file_dialog) {
        if (x < 44 || x > g_fb.w - 44) { g_file_dialog = 0; return 1; }
        int row = (y - 420) / 88;
        if (y < 420) return 1;
        if (row < 8 && (y - 420) % 88 >= 72) return 1;
        ui_dialog_activate(row);
        return 1;
    }
    if (y >= 30 && y < 94) {
        if (x >= 24 && x < 118) g_view = VIEW_HOME;
        else if (x >= 126 && x < 188) ui_files_history(-1);
        else if (x >= 196 && x < 258) ui_files_history(1);
        else if (x >= g_fb.w - 174 && x < g_fb.w - 24) ui_files_up();
        else if (x >= 270 && x < 490 && ui_system_mapping_exists())
            ui_task_start("system-unmount", NULL);
    } else if (y >= 101 && y < 153 && x >= g_fb.w - 182 && x < g_fb.w - 24) {
        ui_files_refresh();
    } else if (x >= 24 && y >= 160 && y < 220) {
        const char *paths[] = { "/mnt/data", "/mnt/sd", "/tmp", "/" };
        int width = (g_fb.w - 80) / 5;
        int column = (x - 24) / (width + 8);
        if ((x - 24) % (width + 8) >= width) return 1;
        if (column == 0) ui_android_files();
        else if (column > 0 && column < 5) ui_files_open(paths[column - 1]);
    } else if (y >= 221 && y < 266 && x >= g_fb.w - 224 && x < g_fb.w - 24) {
        ui_files_next_sort();
    } else if (y >= 273 && y < 273 + ui_file_rows() * 76 && x >= 24 && x < g_fb.w - 24) {
        ui_file_select(g_file_page * ui_file_rows() + (y - 273) / 76);
    } else if (y > g_fb.h - 140) {
        if (x >= 220 && x < g_fb.w - 220) g_view = VIEW_PC_FILES;
        else if (x < 204 && g_file_page > 0) g_file_page--;
        else if (x >= g_fb.w - 204 && (g_file_page + 1) * ui_file_rows() < g_file_count) g_file_page++;
    }
    return 1;
}
