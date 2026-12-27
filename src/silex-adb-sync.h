/* Legacy ADB sync protocol. Keep each transfer in its own worker process. */
#include <dirent.h>
#include <sys/socket.h>
#include <utime.h>
#include "silex-fscrypt.h"

static char *sync_temporary;

static void sync_interrupted(int signal_number) {
    (void)signal_number;
    if (sync_temporary) unlink(sync_temporary);
    _exit(1);
}

static int sync_reply(const char id[4], const void *data, uint32_t size) {
    uint8_t header[8];
    memcpy(header, id, 4);
    memcpy(header + 4, &size, 4);
    if (write_exact(STDOUT_FILENO, header, sizeof(header)) < 0) return -1;
    return write_exact(STDOUT_FILENO, data, size);
}

static int sync_fail(const char *reason) {
    sync_reply("FAIL", reason, strlen(reason));
    return -1;
}

static int sync_parents(char *path) {
    for (char *p = path + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        int result = mkdir(path, 0755);
        *p = '/';
        if (result < 0 && errno != EEXIST) return -1;
    }
    return 0;
}

static int sync_send(char *path) {
    char *mode_text = strrchr(path, ',');
    if (!mode_text) return sync_fail("Missing file mode");
    *mode_text++ = 0;
    char *end;
    unsigned long mode = strtoul(mode_text, &end, 10);
    if (!*path || *end || (mode & S_IFMT) != S_IFREG)
        return sync_fail("Only regular file uploads are supported");
    if (sync_parents(path) < 0) return sync_fail(strerror(errno));
    char *temporary;
    if (asprintf(&temporary, "%s.silex-XXXXXX", path) < 0)
        return sync_fail("Out of memory");
    sync_temporary = temporary;
    int fd = mkostemp(temporary, O_CLOEXEC);
    if (fd < 0) {
        sync_temporary = NULL;
        free(temporary);
        return sync_fail(strerror(errno));
    }
    uint8_t buffer[65536];
    int result = -1;
    const char *access_error = silex_fscrypt_access_error(fd);
    if (access_error) sync_fail(access_error);
    while (!access_error) {
        struct { char id[4]; uint32_t size; } header;
        if (read_exact(STDIN_FILENO, &header, sizeof(header)) < 0) break;
        if (memcmp(header.id, "DONE", 4) == 0) {
            access_error = silex_fscrypt_access_error(fd);
            if (access_error) {
                sync_fail(access_error);
                break;
            }
            struct timespec times[2] = {
                { .tv_sec = header.size }, { .tv_sec = header.size }
            };
            if (fchmod(fd, mode & 0777) < 0 || futimens(fd, times) < 0 ||
                fsync(fd) < 0 || rename(temporary, path) < 0) {
                sync_fail(strerror(errno));
                break;
            }
            result = sync_reply("OKAY", NULL, 0);
            break;
        }
        if (memcmp(header.id, "DATA", 4) || header.size > sizeof(buffer)) {
            sync_fail("Invalid sync data packet");
            break;
        }
        if (read_exact(STDIN_FILENO, buffer, header.size) < 0) break;
        if (write_exact(fd, buffer, header.size) < 0) {
            sync_fail(strerror(errno));
            break;
        }
    }
    close(fd);
    unlink(temporary);
    sync_temporary = NULL;
    free(temporary);
    return result;
}

static int sync_receive(const char *path) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return sync_fail(strerror(errno));
    struct stat st;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return sync_fail("Only regular file downloads are supported");
    }
    const char *access_error = silex_fscrypt_access_error(fd);
    if (access_error) {
        close(fd);
        return sync_fail(access_error);
    }
    uint8_t buffer[65536];
    ssize_t count;
    int result = 0;
    while ((count = read(fd, buffer, sizeof(buffer))) != 0) {
        if (count < 0) {
            if (errno == EINTR) continue;
            result = sync_fail(strerror(errno));
            break;
        }
        if (sync_reply("DATA", buffer, count) < 0) {
            result = -1;
            break;
        }
    }
    close(fd);
    return result ? result : sync_reply("DONE", NULL, 0);
}

static int sync_list(const char *path) {
    DIR *directory = opendir(path);
    if (!directory) return sync_fail(strerror(errno));
    const char *access_error = silex_fscrypt_access_error(dirfd(directory));
    if (access_error) {
        closedir(directory);
        return sync_fail(access_error);
    }
    struct dirent *entry;
    int result = 0;
    while ((entry = readdir(directory))) {
        struct stat st;
        if (fstatat(dirfd(directory), entry->d_name, &st, AT_SYMLINK_NOFOLLOW) < 0)
            continue;
        struct { char id[4]; uint32_t mode, size, time, length; } reply = {
            {'D','E','N','T'}, st.st_mode, st.st_size, st.st_mtime, strlen(entry->d_name)
        };
        if (write_exact(STDOUT_FILENO, &reply, sizeof(reply)) < 0 ||
            write_exact(STDOUT_FILENO, entry->d_name, reply.length) < 0) {
            result = -1;
            break;
        }
    }
    closedir(directory);
    const uint32_t done[5] = { 0x454e4f44, 0, 0, 0, 0 };
    return result ? result : write_exact(STDOUT_FILENO, done, sizeof(done));
}

static void run_sync(void) {
    signal(SIGHUP, sync_interrupted);
    signal(SIGTERM, sync_interrupted);
    for (;;) {
        struct { char id[4]; uint32_t size; } request;
        char path[4096];
        if (read_exact(STDIN_FILENO, &request, sizeof(request)) < 0 ||
            !memcmp(request.id, "QUIT", 4)) return;
        if (!request.size || request.size >= sizeof(path) ||
            read_exact(STDIN_FILENO, path, request.size) < 0) return;
        if (memchr(path, 0, request.size)) return;
        path[request.size] = 0;
        int result;
        if (!memcmp(request.id, "STAT", 4)) {
            struct stat st;
            struct { char id[4]; uint32_t mode, size, time; } reply = { {'S','T','A','T'}, 0, 0, 0 };
            if (lstat(path, &st) == 0) {
                reply.mode = st.st_mode;
                reply.size = st.st_size;
                reply.time = st.st_mtime;
            }
            result = write_exact(STDOUT_FILENO, &reply, sizeof(reply));
        } else if (!memcmp(request.id, "SEND", 4)) {
            result = sync_send(path);
        } else if (!memcmp(request.id, "RECV", 4)) {
            result = sync_receive(path);
        } else if (!memcmp(request.id, "LIST", 4)) {
            result = sync_list(path);
        } else {
            sync_fail("Unsupported sync request");
            return;
        }
        if (result) return;
    }
}

static void spawn_sync(struct adb_stream *stream) {
    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) < 0) {
        close_stream(stream, 1);
        return;
    }
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        dup2(sockets[1], STDIN_FILENO);
        dup2(sockets[1], STDOUT_FILENO);
        close_range(3, ~0U, 0);
        run_sync();
        _exit(0);
    }
    close(sockets[1]);
    if (pid < 0) {
        close(sockets[0]);
        close_stream(stream, 1);
        return;
    }
    fcntl(sockets[0], F_SETFL, O_NONBLOCK);
    stream->kind = STREAM_EXEC;
    stream->pid = pid;
    stream->fd_in = stream->fd_out = sockets[0];
}
