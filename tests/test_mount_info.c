#define _GNU_SOURCE
#include <assert.h>
#include "../src/silex-ui-mount-info.h"

static struct ui_mount_info find(const char *records, const char *path, dev_t device) {
    FILE *file = fmemopen((void *)records, strlen(records), "r");
    assert(file);
    struct ui_mount_info result;
    ui_find_mount(file, path, device, &result);
    fclose(file);
    return result;
}

int main(void) {
    const char *records =
        "1 0 0:1 / / rw - rootfs rootfs rw\n"
        "2 1 179:41 / /mnt/data rw,nosuid - f2fs /dev/mmcblk0p41 rw\n"
        "3 2 179:41 /media /mnt/data/media ro,nosuid - f2fs /dev/mmcblk0p41 rw\n"
        "4 1 253:0 / /mnt/android/system ro,nodev - ext4 /dev/mapper/silex-files-system ro\n"
        "5 1 0:4 / /mnt/my\\040storage rw - tmpfs tmpfs rw\n";
    struct ui_mount_info result = find(records, "/mnt/data/media/0/file", makedev(179, 41));
    assert(result.found && result.readonly && !strcmp(result.path, "/mnt/data/media"));
    assert(!strcmp(result.filesystem, "f2fs") && !strcmp(result.source, "/dev/mmcblk0p41"));
    result = find(records, "/mnt/data/file", makedev(179, 41));
    assert(result.found && !result.readonly && !strcmp(result.path, "/mnt/data"));
    result = find(records, "/mnt/database/file", makedev(179, 41));
    assert(!result.found); /* Prefix must end on a path boundary. */
    result = find(records, "/mnt/android/system/system/build.prop", makedev(253, 0));
    assert(result.found && result.readonly && !strcmp(result.filesystem, "ext4"));
    result = find(records, "/mnt/android/system/file", makedev(179, 41));
    assert(!result.found); /* lstat's device number prevents a false mount match. */
    result = find(records, "/mnt/my storage/log", makedev(0, 4));
    assert(result.found && !strcmp(result.path, "/mnt/my storage"));
    result = find(records, "/tmp/symlink-pointing-at-system", makedev(0, 1));
    assert(result.found && !strcmp(result.path, "/") && !result.readonly);
    char decoded[8];
    assert(ui_mount_decode("a\\134b", decoded, sizeof(decoded)) && !strcmp(decoded, "a\\b"));
    assert(!ui_mount_decode("a\\000", decoded, sizeof(decoded)));
    assert(!ui_mount_decode("a\\777", decoded, sizeof(decoded)));
    assert(!ui_mount_decode("a\\04", decoded, sizeof(decoded)));
    assert(!ui_mount_decode("abcdefgh", decoded, sizeof(decoded)));
    assert(!ui_mount_decode("", decoded, 0));
    result = find("2 1 179:41 / /mnt/data rw - f2fs /dev/mmcblk0p41 rw", "/mnt/data/file", makedev(179, 41));
    assert(!result.found); /* Truncated records do not become valid metadata. */
    return 0;
}
