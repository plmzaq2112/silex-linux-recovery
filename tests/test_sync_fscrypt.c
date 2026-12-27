/* Run the sync handlers against a simulated encrypted filesystem. */
#define _GNU_SOURCE
#include <assert.h>
#include <linux/fscrypt.h>
#include <sys/ioctl.h>
#include <string.h>

static int key_checks;
static int present_checks;

static int fixture_ioctl(int fd, unsigned long request, void *arg) {
    assert(fd >= 0);
    if (request == FS_IOC_GET_ENCRYPTION_POLICY_EX) {
        struct fscrypt_get_policy_ex_arg *policy = arg;
        policy->policy.version = FSCRYPT_POLICY_V2;
        return 0;
    }
    assert(request == FS_IOC_GET_ENCRYPTION_KEY_STATUS);
    struct fscrypt_get_key_status_arg *key = arg;
    key->status = key_checks++ < present_checks ? FSCRYPT_KEY_STATUS_PRESENT : FSCRYPT_KEY_STATUS_ABSENT;
    return 0;
}

#define ioctl(fd, request, arg) fixture_ioctl(fd, request, (void *)(arg))
#include "../src/silex-fscrypt.h"
#undef ioctl
#define main silex_adbd_main
#include "../src/silex-adbd.c"
#undef main

int main(void) {
    char path[] = "/tmp/silex-sync-XXXXXX";
    int original = mkstemp(path);
    assert(original >= 0 && write(original, "old", 3) == 3);
    int pair[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
    assert(dup2(pair[0], STDIN_FILENO) >= 0 && dup2(pair[0], STDOUT_FILENO) >= 0);
    assert(sync_receive(path) == -1);
    assert(sync_list("/tmp") == -1);
    char upload[128];
    snprintf(upload, sizeof(upload), "%s,33188", path);
    key_checks = 0;
    present_checks = 1;
    assert(write(pair[1], "DONE\0\0\0\0", 8) == 8);
    assert(sync_send(upload) == -1 && key_checks == 2);
    char content[3];
    assert(pread(original, content, 3, 0) == 3 && !memcmp(content, "old", 3));
    struct stat before, after;
    assert(!fstat(original, &before) && !stat(path, &after) && before.st_ino == after.st_ino);
    close(original);
    assert(!unlink(path));
    return 0;
}
