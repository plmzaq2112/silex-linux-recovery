/* Raw image operations deliberately start with no target selected. */
static void ui_image_open(void) {
    g_image_target = g_image_focus = 0;
    g_delete_confirm = 0;
    g_notice[0] = 0;
    if (!S_ISREG(g_file_info.st_mode)) {
        snprintf(g_notice, sizeof(g_notice), "IMG source must be a regular file");
        return;
    }
    g_view = VIEW_IMAGE;
}

static void draw_image(void) {
    fill_rect(0, 0, g_fb.w, g_fb.h, C_BG);
    ui_text(28, 80, "Raw boot image", &ui_title, C_TEXT);
    ui_label(28, 180, g_selected, 42, C_MUTED);
    ui_paragraph(28, 260, "Only boot is enabled for this device. Choose the target explicitly. File names never choose a target.", g_fb.w - 56, 4, C_TEXT);
    ui_paragraph(28, 450, "Requires raw Android boot v0-v2, exactly 64 MiB, and an AVB boot hash footer. Checks the payload digest; does not authenticate its publisher or prove Android compatibility.", g_fb.w - 56, 5, C_WARN);
    ui_button(24, 710, g_fb.w - 48, 80, g_image_target ? "Target: boot (64 MiB)" : "Target: none - tap to choose boot", g_image_focus == 0);
    ui_button(24, 810, g_fb.w - 48, 80, "Validate only (no writes)", g_image_focus == 1);
    ui_button(24, 910, g_fb.w - 48, 80, "Validate, then confirm write...", g_image_focus == 2);
    ui_button(24, 1010, g_fb.w - 48, 80, "Back to properties", g_image_focus == 3);
    ui_paragraph(28, 1160, "Writing boot replaces the current Android kernel and ramdisk. Data and Recovery are preserved. Recovery self-update is unavailable here.", g_fb.w - 56, 4, C_WARN);
    ui_label(28, 1380, g_notice, 42, C_DANGER);
}

static void ui_image_activate(int action) {
    if (action == 3) { ui_file_info_open(); return; }
    if (action == 0) { g_image_target = !g_image_target; g_notice[0] = 0; return; }
    if (!g_image_target) { snprintf(g_notice, sizeof(g_notice), "Choose a target first"); return; }
    ui_task_start(action == 1 ? "image-check" : "image-write", g_selected);
}

static int ui_image_key(uint16_t code) {
    if (code == KEY_VOLUMEUP || code == KEY_VOLUMEDOWN)
        g_image_focus = (g_image_focus + (code == KEY_VOLUMEUP ? 3 : 1)) % 4;
    else if (code == KEY_POWER) ui_image_activate(g_image_focus);
    return 1;
}

static int ui_image_tap(int x, int y) {
    if (x >= 24 && x < g_fb.w - 24 && y >= 710 && y < 1090 && (y - 710) % 100 < 80)
        ui_image_activate((y - 710) / 100);
    return 1;
}
