#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../src/silex-power.h"

int main(void) {
    char path[] = "/tmp/silex-bcb-test-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    unsigned char before[2048], after[2048];
    for (size_t index = 0; index < sizeof(before); index++) before[index] = (unsigned char)(index * 7 + 1);
    assert(write(fd, before, sizeof(before)) == sizeof(before));
    assert(silex_bcb_write(fd, "boot-recovery") == 0);
    assert(pread(fd, after, sizeof(after), 0) == sizeof(after));
    assert(!strcmp((char *)after, "boot-recovery"));
    for (int index = 32; index < 64; index++) assert(after[index] == 0);
    assert(!memcmp(before + 64, after + 64, sizeof(before) - 64));
    assert(silex_bcb_write(fd, "012345678901234567890123456789012") < 0 && errno == EINVAL);
    close(fd);
    fd = open(path, O_RDONLY);
    assert(fd >= 0 && silex_bcb_write(fd, "boot-recovery") < 0);
    close(fd);
    unlink(path);
    char mounts[3][512] = { "/mnt/data", "/mnt/data/nested", "/mnt/android/system" };
    qsort(mounts, 3, sizeof(mounts[0]), silex_mount_order);
    assert(!strcmp(mounts[2], "/mnt/data"));
    /* Compile the shared unmount helper; never unmount the test host. */
    int (*unmount_storage)(void) = silex_unmount_storage;
    assert(unmount_storage);
    return 0;
}
