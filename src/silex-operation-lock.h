/* Reserve both UI operations and the existing Android installer before power actions. */
#include <sys/file.h>

static void silex_operation_unlock(int fds[2]) {
    for (int i = 0; i < 2; i++) {
        if (fds[i] >= 0) close(fds[i]);
        fds[i] = -1;
    }
}

static int silex_operation_lock(int fds[2]) {
    const char *paths[] = { "/run/silex-task/operation.lock", "/run/silex-flash.lock" };
    fds[0] = fds[1] = -1;
    if (mkdir("/run/silex-task", 0755) < 0 && errno != EEXIST) return -1;
    for (int i = 0; i < 2; i++) {
        fds[i] = open(paths[i], O_RDWR | O_CREAT, 0600);
        if (fds[i] < 0 || flock(fds[i], LOCK_EX | LOCK_NB) < 0) {
            silex_operation_unlock(fds);
            return -1;
        }
    }
    return 0;
}
