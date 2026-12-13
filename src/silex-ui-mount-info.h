/* Mount relationship for an lstat result; never follow a selected link. */
#ifndef SILEX_UI_MOUNT_INFO_H
#define SILEX_UI_MOUNT_INFO_H
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <sys/sysmacros.h>

struct ui_mount_info {
    char path[PATH_MAX], filesystem[80], source[PATH_MAX];
    unsigned device_major, device_minor;
    int found, readonly;
};

static int ui_mount_decode(const char *encoded, char *result, size_t capacity) {
    if (!capacity) return 0;
    size_t length = strlen(encoded);
    size_t written = 0;
    for (size_t i = 0; i < length; i++) {
        unsigned value = (unsigned char)encoded[i];
        if (value == '\\') {
            if (length - i < 4 || encoded[i + 1] < '0' || encoded[i + 1] > '7' ||
                encoded[i + 2] < '0' || encoded[i + 2] > '7' || encoded[i + 3] < '0' || encoded[i + 3] > '7') return 0;
            value = (encoded[i + 1] - '0') * 64 + (encoded[i + 2] - '0') * 8 + encoded[i + 3] - '0';
            if (!value || value > 255) return 0;
            i += 3;
        }
        if (written + 1 >= capacity) return 0;
        result[written++] = (char)value;
    }
    result[written] = 0;
    return 1;
}

static void ui_find_mount(FILE *file, const char *path, dev_t device, struct ui_mount_info *result) {
    memset(result, 0, sizeof(*result));
    if (*path != '/') return;
    char line[65536], encoded[16385], options[512];
    size_t best = 0, path_length = strlen(path);
    while (fgets(line, sizeof(line), file)) {
        size_t length = strlen(line);
        if (!length || line[length - 1] != '\n') {
            int byte;
            while ((byte = fgetc(file)) != EOF && byte != '\n') {}
            continue;
        }
        char *separator = strstr(line, " - ");
        if (!separator) continue;
        *separator = 0;
        struct ui_mount_info candidate = {0};
        if (sscanf(line, "%*u %*u %u:%u %*s %16384s %511s", &candidate.device_major, &candidate.device_minor, encoded, options) != 4 ||
            candidate.device_major != major(device) || candidate.device_minor != minor(device)) continue;
        if (sscanf(separator + 3, "%79s %16384s", candidate.filesystem, encoded) != 2 ||
            !ui_mount_decode(encoded, candidate.source, sizeof(candidate.source))) continue;
        /* Re-read the mountpoint token after decoding the source token. */
        if (sscanf(line, "%*u %*u %*s %*s %16384s", encoded) != 1 ||
            !ui_mount_decode(encoded, candidate.path, sizeof(candidate.path))) continue;
        length = strlen(candidate.path);
        if (!length || length > path_length || length < best || strncmp(path, candidate.path, length) ||
            (length > 1 && path[length] && path[length] != '/')) continue;
        if ((!strncmp(options, "ro", 2) || !strncmp(options, "rw", 2)) && (!options[2] || options[2] == ',')) {
            candidate.readonly = options[1] == 'o';
            candidate.found = 1;
            *result = candidate;
            best = length;
        }
    }
}
#endif
