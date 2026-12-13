static struct {
    char type[160], device[520], version[520], targets[520], data[520], trust[520];
    char source[PATH_MAX], identity[160], task_id[80], preflight[80];
} g_package;
static int g_package_focus;

static void ui_paragraph(int x, int y, const char *text, int width, int rows, uint32_t color) {
    while (*text && rows-- > 0) {
        char line[128];
        int length = 0, space = -1;
        while (text[length] && length < (int)sizeof(line) - 1) {
            unsigned char character = text[length];
            line[length] = character < 32 ? ' ' : character > 126 ? '?' : character;
            line[length + 1] = 0;
            if (ui_text_width(&ui_regular, line) > width) break;
            if (line[length] == ' ') space = length;
            length++;
        }
        if (!length) return;
        if (text[length] && space > 0) length = space;
        line[length] = 0;
        ui_text(x, y, line, &ui_regular, color);
        text += length;
        while (*text == ' ') text++;
        y += 40;
    }
}

static int ui_package_unchanged(void) {
    struct stat info;
    if (lstat(g_selected, &info) < 0 || !S_ISREG(info.st_mode)) return 0;
    char identity[160];
    snprintf(identity, sizeof(identity), "%llu:%llu:%lld:%lld", (unsigned long long)info.st_dev,
             (unsigned long long)info.st_ino, (long long)info.st_size,
             (long long)info.st_mtim.tv_sec * 1000000000LL + info.st_mtim.tv_nsec);
    return !strcmp(identity, g_package.identity) && !strcmp(g_selected, g_package.source);
}

static void ui_package_open(void) {
    memset(&g_package, 0, sizeof(g_package));
    FILE *file = fopen("/run/silex-task/package.env", "r");
    if (file) {
        char line[4400];
        while (fgets(line, sizeof(line), file)) {
            line[strcspn(line, "\r\n")] = 0;
            char *value = strchr(line, '=');
            if (!value) continue;
            *value++ = 0;
#define PACKAGE_FIELD(name) if (!strcmp(line, #name)) snprintf(g_package.name, sizeof(g_package.name), "%s", value)
            PACKAGE_FIELD(type);
            else PACKAGE_FIELD(device);
            else PACKAGE_FIELD(version);
            else PACKAGE_FIELD(targets);
            else PACKAGE_FIELD(data);
            else PACKAGE_FIELD(trust);
            else PACKAGE_FIELD(source);
            else PACKAGE_FIELD(identity);
            else PACKAGE_FIELD(task_id);
            else PACKAGE_FIELD(preflight);
#undef PACKAGE_FIELD
        }
        fclose(file);
    }
    g_file_dialog = 0;
    g_package_focus = 0;
    g_notice[0] = 0;
    if (strcmp(g_task.id, g_package.task_id) || !ui_package_unchanged()) {
        snprintf(g_notice, sizeof(g_notice), "Package changed or summary is unavailable; inspect again");
        g_view = VIEW_FILES;
        return;
    }
    if (!strncmp(g_package.type, "Silex", 5)) g_format_data = g_replace_super = 0;
    g_view = VIEW_PACKAGE;
}

static void draw_package(void) {
    fill_rect(0, 0, g_fb.w, g_fb.h, C_BG);
    ui_button(24, 30, 180, 68, "< Files", g_package_focus == 4);
    ui_text(28, 130, "Review package", &ui_title, C_TEXT);
    ui_label(28, 220, g_package.source, 42, C_MUTED);
    ui_label(28, 280, g_package.type, 42, C_ACCENT);
    char text[640];
    snprintf(text, sizeof(text), "Device: %s", g_package.device);
    ui_label(28, 330, text, 42, C_TEXT);
    snprintf(text, sizeof(text), "Version: %s", g_package.version);
    ui_label(28, 380, text, 42, C_TEXT);
    ui_paragraph(28, 440, g_package.targets, g_fb.w - 56, 2, C_TEXT);
    ui_paragraph(28, 545, g_package.data, g_fb.w - 56, 2, C_TEXT);
    ui_paragraph(28, 650, g_package.trust, g_fb.w - 56, 2, C_WARN);
    snprintf(text, sizeof(text), "Preflight: %s", g_package.preflight);
    ui_label(28, 770, text, 42, C_MUTED);
    ui_label(28, 825, g_notice, 42, C_WARN);
    int silex = !strncmp(g_package.type, "Silex", 5);
    const char *actions[] = { "Run preflight only", g_format_data ? "[x] Erase Android userdata" : "[ ] Erase Android userdata",
        g_replace_super ? "[x] Replace Silex super" : "[ ] Replace Silex super", "Preflight then ask to write", "Back to Files" };
    for (int i = 0; i < 5; i++) {
        if (silex && (i == 1 || i == 2)) {
            ui_label(28, 936 + i * 88, i == 1 ? "Android options do not apply to this ZIP" : "Silex data behavior is shown above", 42, C_MUTED);
            continue;
        }
        ui_button(24, 920 + i * 88, g_fb.w - 48, 72, actions[i], g_package_focus == i);
    }
    ui_label(28, 1410, g_format_data && !silex ? "All Android userdata will be erased" : "Final write confirmation follows full preflight", 42, g_format_data && !silex ? C_DANGER : C_MUTED);
}

static void ui_package_activate(int action) {
    if (action == 4) { ui_files_open(g_directory); return; }
    if (!ui_package_unchanged()) { snprintf(g_notice, sizeof(g_notice), "ZIP changed; reopen it before continuing"); return; }
    if ((action == 1 || action == 2) && !strncmp(g_package.type, "Silex", 5)) return;
    if (action == 1) g_format_data ^= 1;
    else if (action == 2) g_replace_super ^= 1;
    else if (action == 0) ui_task_start("check", g_selected);
    else if (action == 3) ui_task_start("install", g_selected);
}

static int ui_package_key(uint16_t code) {
    if (code == KEY_VOLUMEUP || code == KEY_VOLUMEDOWN) {
        do {
            g_package_focus = (g_package_focus + (code == KEY_VOLUMEUP ? 4 : 1)) % 5;
        } while (!strncmp(g_package.type, "Silex", 5) && (g_package_focus == 1 || g_package_focus == 2));
    }
    else if (code == KEY_POWER) ui_package_activate(g_package_focus);
    return 1;
}

static int ui_package_tap(int x, int y) {
    if (x >= 24 && x < g_fb.w - 24) {
        if (y >= 920 && y < 1344 && (y - 920) % 88 < 72) ui_package_activate((y - 920) / 88);
        else if (y >= 30 && y < 98 && x < 204) ui_package_activate(4);
    }
    return 1;
}
