/* Shared preparation for UI and ADB reboot paths. */
#include <sys/mount.h>

static int silex_bcb_write(int fd, const char *command) {
    if (strlen(command) >= 32) { errno = EINVAL; return -1; }
    char desired[64] = {0}, actual[64];
    memcpy(desired, command, strlen(command));
    size_t done = 0;
    while (done < sizeof(desired)) {
        ssize_t count = pwrite(fd, desired + done, sizeof(desired) - done, done);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) { if (!count) errno = EIO; return -1; }
        done += count;
    }
    if (fsync(fd) < 0) return -1;
    done = 0;
    while (done < sizeof(actual)) {
        ssize_t count = pread(fd, actual + done, sizeof(actual) - done, done);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) { errno = EIO; return -1; }
        done += count;
    }
    if (memcmp(desired, actual, sizeof(actual))) { errno = EIO; return -1; }
    return 0;
}

static int silex_mount_order(const void *left, const void *right) {
    return (int)strlen(right) - (int)strlen(left);
}

static int silex_unmount_storage(void) {
    FILE *file = fopen("/proc/self/mountinfo", "r");
    if (!file) return -1;
    char mounts[128][512], line[4096];
    int count = 0;
    while (fgets(line, sizeof(line), file)) {
        char encoded[512];
        if (sscanf(line, "%*d %*d %*s %*s %511s", encoded) != 1 || strncmp(encoded, "/mnt/", 5)) continue;
        if (count == 128) { fclose(file); errno = E2BIG; return -1; }
        int output = 0;
        int encoded_length = (int)strlen(encoded);
        for (int input = 0; encoded[input] && output < 511; input++) {
            if (encoded[input] == '\\' && input + 3 < encoded_length && encoded[input + 1] >= '0' && encoded[input + 1] <= '7' &&
                encoded[input + 2] >= '0' && encoded[input + 2] <= '7' && encoded[input + 3] >= '0' && encoded[input + 3] <= '7') {
                mounts[count][output++] = (encoded[input + 1] - '0') * 64 + (encoded[input + 2] - '0') * 8 + encoded[input + 3] - '0';
                input += 3;
            } else mounts[count][output++] = encoded[input];
        }
        mounts[count++][output] = 0;
    }
    fclose(file);
    qsort(mounts, count, sizeof(mounts[0]), silex_mount_order);
    sync();
    for (int index = 0; index < count; index++)
        if (umount2(mounts[index], 0) < 0 && errno != EINVAL && errno != ENOENT) return -1;
    return 0;
}
