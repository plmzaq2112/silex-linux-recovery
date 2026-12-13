/* Native application pages shared with the existing terminal renderer. */
#include <limits.h>
#include <sys/file.h>
#include <sys/sysmacros.h>
#include "silex-ui-font.h"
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
static char g_selected[PATH_MAX];
static char g_notice[160];
static char g_delete_identity[160];
static int g_file_count, g_file_page, g_file_focus, g_view_line;
static int g_file_dialog, g_format_data, g_replace_super, g_install_confirm;
static int g_dialog_focus, g_sideload_dialog, g_busy_focus, g_sideload_check;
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

static void ui_button(int x, int y, int width, int height, const char *label, int selected) {
    ui_round_rect(x, y, width, height, 12, selected ? C_ACCENT : C_BORDER);
    ui_round_rect(x + 2, y + 2, width - 4, height - 4, 10, selected ? C_ACCENT_DK : C_CARD);
    ui_text(x + (width - ui_text_width(&ui_regular, label)) / 2,
            y + (height - ui_regular.height) / 2, label, &ui_regular, selected ? C_ACCENT : C_TEXT);
}

static void ui_disabled_button(int x, int y, int width, int height, const char *label, int selected) {
    ui_round_rect(x, y, width, height, 12, selected ? C_ACCENT : C_BORDER);
    ui_round_rect(x + 2, y + 2, width - 4, height - 4, 10, C_BG);
    ui_text(x + (width - ui_text_width(&ui_regular, label)) / 2,
            y + (height - ui_regular.height) / 2, label, &ui_regular, C_MUTED);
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

static int ui_file_compare(const void *left, const void *right) {
    const struct ui_file *a = left, *b = right;
    if (S_ISDIR(a->mode) != S_ISDIR(b->mode)) return S_ISDIR(a->mode) ? -1 : 1;
    return strcasecmp(a->name, b->name);
}

static void ui_files_load(void) {
    DIR *directory = opendir(g_directory);
    g_file_count = 0;
    g_file_focus = 0;
    g_file_page = 0;
    if (!directory) {
        snprintf(g_notice, sizeof(g_notice), "Cannot open directory: %s", strerror(errno));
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
    int rows = (g_fb.h - 450) / 76;
    return rows > 0 ? rows : 1;
}

static void ui_files_open(const char *path) {
    if (path != g_directory) snprintf(g_directory, sizeof(g_directory), "%s", path);
    g_file_dialog = 0;
    g_view_line = -1;
    g_notice[0] = 0;
    ui_files_load();
    g_view = VIEW_FILES;
}

static void ui_files_up(void) {
    char *slash = strrchr(g_directory, '/');
    if (slash && slash != g_directory) *slash = 0;
    else snprintf(g_directory, sizeof(g_directory), "/");
    g_notice[0] = 0;
    ui_files_load();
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
        snprintf(g_directory, sizeof(g_directory), "%s", g_selected);
        ui_files_load();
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
    ui_button(24, 30, 150, 64, "< Home", g_file_focus == g_file_count + 1);
    ui_button(g_fb.w - 174, 30, 150, 64, "Up", g_file_focus == g_file_count);
    if (access("/dev/mapper/silex-files-system", F_OK) == 0)
        ui_button((g_fb.w - 220) / 2, 30, 220, 64, "Unmount OS", g_file_focus == g_file_count + 7);
    ui_label(28, 112, g_directory, (g_fb.w - 56) / 16, C_TEXT);
    const char *places[] = { "Android", "Data", "SD", "Temp", "Root" };
    int width = (g_fb.w - 80) / 5;
    for (int i = 0; i < 5; i++) ui_button(24 + i * (width + 8), 160, width, 60, places[i], g_file_focus == g_file_count + 2 + i);
    int rows = ui_file_rows();
    for (int row = 0; row < rows; row++) {
        int index = g_file_page * rows + row;
        if (index >= g_file_count) break;
        struct ui_file *entry = &g_files[index];
        int y = 245 + row * 76;
        fill_rect(24, y, g_fb.w - 48, 70, index == g_file_focus ? C_ACCENT_DK : C_CARD);
        const char *type = S_ISDIR(entry->mode) ? "DIR" : S_ISLNK(entry->mode) ? "LNK" : "FILE";
        ui_label(36, y + 18, type, 4, S_ISDIR(entry->mode) ? C_ACCENT : C_MUTED);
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
    if (!g_file_count) ui_label(32, 270, "Directory is empty or unavailable", 40, C_MUTED);
    ui_label(28, g_fb.h - 180, g_notice, (g_fb.w - 56) / 16, C_WARN);
    ui_button(24, g_fb.h - 124, 180, 76, "< Previous", 0);
    char count[48];
    snprintf(count, sizeof(count), "%d entries", g_file_count);
    ui_label((g_fb.w - (int)strlen(count) * 16) / 2, g_fb.h - 100, count, 18, C_MUTED);
    ui_button(g_fb.w - 204, g_fb.h - 124, 180, 76, "Next >", 0);
    if (g_file_dialog) {
        dim_screen();
        int top = 330;
        ui_round_rect(24, top, g_fb.w - 48, 1040, 16, C_BG);
        ui_label(44, top + 24, strrchr(g_selected, '/') + 1, (g_fb.w - 88) / 16, C_TEXT);
        ui_button(44, top + 90, g_fb.w - 88, 72, "View text", g_dialog_focus == 0);
        ui_button(44, top + 178, g_fb.w - 88, 72, "SHA256", g_dialog_focus == 1);
        ui_button(44, top + 266, g_fb.w - 88, 72, "Check ZIP", g_dialog_focus == 2);
        ui_button(44, top + 354, g_fb.w - 88, 72, g_format_data ? "[x] Erase userdata" : "[ ] Erase userdata", g_dialog_focus == 3);
        ui_button(44, top + 442, g_fb.w - 88, 72, g_replace_super ? "[x] Replace Silex super" : "[ ] Replace Silex super", g_dialog_focus == 4);
        ui_button(44, top + 530, g_fb.w - 88, 72, "Review installation...", g_dialog_focus == 5);
        ui_button(44, top + 618, g_fb.w - 88, 72, "Properties / delete...", g_dialog_focus == 6);
        ui_button(44, top + 706, g_fb.w - 88, 72, "Cancel", g_dialog_focus == 7);
        ui_label(44, top + 816, "Check ZIP shows package type and targets", 42, C_MUTED);
        ui_label(44, top + 866, g_format_data ? "Android: all userdata will be erased" : "Android: recovery partition preserved", 42, g_format_data ? C_DANGER : C_MUTED);
        ui_label(44, top + 916, "Silex ZIP runs its own root installer", 42, C_WARN);
    }
}

static void draw_viewer(void) {
    fill_rect(0, 0, g_fb.w, g_fb.h, C_BG);
    ui_button(24, 30, 160, 68, "< Files", 0);
    ui_label(28, 120, g_selected, (g_fb.w - 56) / 16, C_MUTED);
    ui_text_lines(g_selected, g_view_line, 190, g_fb.h - 150);
    ui_button(24, g_fb.h - 124, 200, 76, "< Previous", 0);
    ui_button(g_fb.w - 224, g_fb.h - 124, 200, 76, "Next >", 0);
}

static void draw_busy(void) {
    fill_rect(0, 0, g_fb.w, g_fb.h, C_BG);
    int mounted = !g_task.active && !strcmp(g_task.operation, "system-mount") && !strcmp(g_task.phase, "SUCCEEDED");
    int reviewed = !g_task.active && (!strcmp(g_task.operation, "inspect") || !strcmp(g_task.operation, "check")) && !strcmp(g_task.phase, "SUCCEEDED");
    ui_button(24, 30, 200, 68, mounted ? "Open files" : reviewed ? "Review ZIP" : "< Home", g_busy_focus == 0);
    ui_label(32, 126, "Recovery task", 32, C_TEXT);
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
        fill_rect(32 + offset, 402, span, 8, C_ACCENT);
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
    if (g_task.active && (!strcmp(g_task.phase, "WAITING_SOURCE") || !strcmp(g_task.phase, "PREFLIGHT") || awaiting))
        ui_button(g_fb.w - 238, 30, 214, 68, "Cancel safely", g_busy_focus == 1);
}

static void ui_task_cancel(void) {
    if (!g_task.active || (strcmp(g_task.phase, "PREFLIGHT") && strcmp(g_task.phase, "WAITING_SOURCE") && strcmp(g_task.phase, "AWAITING_CONFIRMATION"))) return;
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

static void draw_sideload_options(void) {
    dim_screen();
    ui_round_rect(24, 330, g_fb.w - 48, 840, 16, C_BG);
    ui_label(44, 356, "USB sideload options", 36, C_TEXT);
    ui_label(44, 414, "Source: adb sideload on computer", 36, C_MUTED);
    ui_label(44, 460, "Target: package-defined partitions", 36, C_MUTED);
    ui_label(44, 506, "Recovery partition is preserved", 36, C_MUTED);
    ui_button(44, 580, g_fb.w - 88, 72, g_sideload_check ? "[x] Check only; no writes" : "[ ] Check only; no writes", g_dialog_focus == 0);
    ui_button(44, 668, g_fb.w - 88, 72, g_format_data ? "[x] Erase userdata" : "[ ] Erase userdata", g_dialog_focus == 1);
    ui_button(44, 756, g_fb.w - 88, 72, g_replace_super ? "[x] Replace Silex super" : "[ ] Replace Silex super", g_dialog_focus == 2);
    ui_button(44, 844, g_fb.w - 88, 72, g_install_confirm ? "Confirm and wait for package" : "Start sideload...", g_dialog_focus == 3);
    ui_button(44, 960, g_fb.w - 88, 72, "Cancel", g_dialog_focus == 4);
    if (g_format_data && !g_sideload_check) ui_label(44, 1070, "All userdata will be erased", 36, C_DANGER);
}

static void ui_dialog_activate(int row) {
    if (g_sideload_dialog) {
        if (row == 0) { g_sideload_check ^= 1; g_install_confirm = 0; }
        else if (row == 1) { g_format_data ^= 1; g_install_confirm = 0; }
        else if (row == 2) { g_replace_super ^= 1; g_install_confirm = 0; }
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
    if (access("/dev/mapper/silex-files-system", F_OK) == 0) ui_files_open("/mnt/android");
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
    if (g_view == VIEW_FILES) {
        /* The final two focus positions are Up and Home, so all navigation
           remains reachable on devices without a working touchscreen. */
        int count = g_file_count + 8;
        if (direction) {
            g_file_focus = (g_file_focus + direction + count) % count;
            if (g_file_focus < g_file_count) g_file_page = g_file_focus / ui_file_rows();
        } else if (code == KEY_POWER) {
            if (g_file_focus < g_file_count) ui_file_select(g_file_focus);
            else if (g_file_focus == g_file_count) ui_files_up();
            else if (g_file_focus == g_file_count + 1) g_view = VIEW_HOME;
            else if (g_file_focus == g_file_count + 2) ui_android_files();
            else if (g_file_focus == g_file_count + 7) ui_task_start("system-unmount", NULL);
            else {
                const char *paths[] = { "/mnt/data", "/mnt/sd", "/tmp", "/" };
                ui_files_open(paths[g_file_focus - g_file_count - 3]);
            }
        }
        return 1;
    }
    if (g_view == VIEW_BUSY) {
        int count = g_task.active && !strcmp(g_task.phase, "AWAITING_CONFIRMATION") ? 6 : 5;
        if (g_busy_focus >= count) g_busy_focus = 0;
        if (direction) g_busy_focus = (g_busy_focus + direction + count) % count;
        else if (code == KEY_POWER) {
            if (g_busy_focus == 0) ui_busy_back();
            else if (g_busy_focus == 1) ui_task_cancel();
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
        else if (y < 110 && x > g_fb.w - 238) ui_task_cancel();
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
    if (g_view != VIEW_FILES) return 0;
    if (g_file_dialog) {
        if (x < 44 || x > g_fb.w - 44) { g_file_dialog = 0; return 1; }
        int row = (y - 420) / 88;
        if (y < 420) return 1;
        if (row < 8 && (y - 420) % 88 >= 72) return 1;
        ui_dialog_activate(row);
        return 1;
    }
    if (y < 100) {
        if (x < 200) g_view = VIEW_HOME;
        else if (x > g_fb.w - 200) ui_files_up();
        else if (access("/dev/mapper/silex-files-system", F_OK) == 0) ui_task_start("system-unmount", NULL);
    } else if (y >= 160 && y <= 220) {
        const char *paths[] = { "/mnt/data", "/mnt/sd", "/tmp", "/" };
        int column = (x - 24) / ((g_fb.w - 80) / 5 + 8);
        if (column == 0) ui_android_files();
        else if (column > 0 && column < 5) ui_files_open(paths[column - 1]);
    } else if (y >= 245 && y < g_fb.h - 200) {
        ui_file_select(g_file_page * ui_file_rows() + (y - 245) / 76);
    } else if (y > g_fb.h - 140) {
        if (x < 224 && g_file_page > 0) g_file_page--;
        else if (x > g_fb.w - 224 && (g_file_page + 1) * ui_file_rows() < g_file_count) g_file_page++;
    }
    return 1;
}
