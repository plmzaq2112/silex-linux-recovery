#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/usb/ch9.h>
#include <linux/usb/functionfs.h>
#include <linux/aio_abi.h>
#include <linux/reboot.h>
#include <linux/fs.h>
#include <poll.h>
#include <pthread.h>
#include <pty.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/syscall.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include "silex-power.h"

#define ADB_FFS_DIR      "/dev/usb-ffs/adb"
#define ADB_STATE_PATH   "/run/adb_state"

#define A_SYNC 0x434e5953U
#define A_CNXN 0x4e584e43U
#define A_OPEN 0x4e45504fU
#define A_OKAY 0x59414b4fU
#define A_CLSE 0x45534c43U
#define A_WRTE 0x45545257U

#define A_VERSION   0x01000001U
#define MAX_PAYLOAD (256 * 1024U)
#define MAX_STREAMS 16

enum {
    ID_STDIN = 0,
    ID_STDOUT = 1,
    ID_STDERR = 2,
    ID_EXIT = 3,
    ID_CLOSE_STDIN = 4,
    ID_WINDOW_SIZE_CHANGE = 5,
};

struct adb_msg {
    uint32_t command;
    uint32_t arg0;
    uint32_t arg1;
    uint32_t data_length;
    uint32_t data_check;
    uint32_t magic;
};

enum stream_kind {
    STREAM_NONE = 0,
    STREAM_SHELL_V2,
    STREAM_EXEC,
};

struct adb_stream {
    int active;
    enum stream_kind kind;
    uint32_t local_id;
    uint32_t remote_id;
    pid_t pid;
    int fd_in;   /* write to child */
    int fd_out;  /* read from child */
    int fd_err;
    uint8_t *pending_input;
    size_t input_offset;
    size_t input_length;
    int awaiting_okay;
    int exit_sent;
    int child_status;
    int child_exited;
    /* shell_v2 incoming subprotocol parser */
    uint8_t hdr_buf[5];
    size_t hdr_have;
    uint8_t cur_id;
    uint32_t cur_rem;
    char win_buf[64];
    size_t win_len;
};

static int g_ep0 = -1, g_ep1 = -1, g_ep2 = -1;
static int g_ep2_pipe[2] = { -1, -1 };
static pthread_t g_ep2_thread;
static int g_ep2_thread_running = 0;
static struct adb_stream g_streams[MAX_STREAMS];
static uint32_t g_next_id = 1;
static uint32_t g_host_maxdata = MAX_PAYLOAD;
static uint32_t g_version;
static int g_transport_failed;
static struct {
    struct adb_msg header;
    size_t header_have, payload_have;
    uint8_t *payload;
    long long last_activity;
} g_receive;
#define PACKET_IDLE_TIMEOUT_MS 5000

static long long adb_monotonic_ms(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void reset_receive(void) {
    free(g_receive.payload);
    memset(&g_receive, 0, sizeof(g_receive));
}

static void set_adb_state(const char *state) {
    int fd = open(ADB_STATE_PATH ".tmp", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        size_t n = strlen(state);
        ssize_t w = write(fd, state, n);
        (void)w;
        close(fd);
        rename(ADB_STATE_PATH ".tmp", ADB_STATE_PATH);
    }
}

static int write_exact(int fd, const void *buf, size_t len) {
    const uint8_t *p = buf;
    while (len > 0) {
        ssize_t w = write(fd, p, len);
        if (w <= 0) {
            if (w < 0 && errno == EINTR) continue;
            return -1;
        }
        p += w;
        len -= (size_t)w;
    }
    return 0;
}

/* Blocking reads are confined to per-service workers, never the USB event loop. */
static int read_exact(int fd, void *buf, size_t len) {
    uint8_t *p = buf;
    while (len > 0) {
        ssize_t count = read(fd, p, len);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return -1;
        p += count;
        len -= (size_t)count;
    }
    return 0;
}

static int read_packet_part(int fd, void *buf, size_t *have, size_t length) {
    if (*have == length) return 1;
    struct pollfd event = { .fd = fd, .events = POLLIN };
    int ready = poll(&event, 1, 0);
    if (!ready || (ready < 0 && errno == EINTR)) return 0;
    if (ready < 0) return -1;
    /* A pipe read returns available bytes, not necessarily the entire frame.
       There is exactly one reader, so readiness cannot be consumed elsewhere. */
    ssize_t count = read(fd, (uint8_t *)buf + *have, length - *have);
    if (count < 0 && (errno == EAGAIN || errno == EINTR)) return 0;
    if (count <= 0) return -1;
    *have += (size_t)count;
    g_receive.last_activity = adb_monotonic_ms();
    return *have == length ? 1 : 0;
}

static int send_pkt(uint32_t cmd, uint32_t arg0, uint32_t arg1, const void *data, uint32_t len) {
    if (g_ep1 < 0 || len > g_host_maxdata) return -1;
    uint32_t sum = 0;
    if (len > 0 && data) {
        const uint8_t *p = data;
        for (uint32_t i = 0; i < len; i++) sum += p[i];
    }
    struct adb_msg m = {
        .command = cmd,
        .arg0 = arg0,
        .arg1 = arg1,
        .data_length = len,
        .data_check = sum,
        .magic = cmd ^ 0xffffffffU,
    };
    if (write_exact(g_ep1, &m, sizeof(m)) < 0) return -1;
    if (len > 0 && data && write_exact(g_ep1, data, len) < 0) return -1;
    return 0;
}

/* FunctionFS descriptors (FS + HS + SS + MS OS WINUSB) */
#define STR_INTERFACE "ADB Interface"

struct ffs_descs {
    struct usb_functionfs_descs_head_v2 header;
    uint32_t fs_count;
    uint32_t hs_count;
    uint32_t ss_count;
    uint32_t os_count;
    struct {
        struct usb_interface_descriptor intf;
        struct usb_endpoint_descriptor_no_audio source;
        struct usb_endpoint_descriptor_no_audio sink;
    } __attribute__((packed)) fs_descs, hs_descs;
    struct {
        struct usb_interface_descriptor intf;
        struct usb_endpoint_descriptor_no_audio source;
        struct usb_ss_ep_comp_descriptor source_comp;
        struct usb_endpoint_descriptor_no_audio sink;
        struct usb_ss_ep_comp_descriptor sink_comp;
    } __attribute__((packed)) ss_descs;
    struct {
        struct usb_os_desc_header header;
        struct usb_ext_compat_desc compat;
    } __attribute__((packed)) os_descs;
} __attribute__((packed));

static const struct ffs_descs g_descs = {
    .header = {
        .magic = FUNCTIONFS_DESCRIPTORS_MAGIC_V2,
        .length = sizeof(struct ffs_descs),
        .flags = FUNCTIONFS_HAS_FS_DESC | FUNCTIONFS_HAS_HS_DESC |
                 FUNCTIONFS_HAS_SS_DESC | FUNCTIONFS_HAS_MS_OS_DESC,
    },
    .fs_count = 3,
    .hs_count = 3,
    .ss_count = 5,
    .os_count = 1,
    .fs_descs = {
        .intf = {
            .bLength = sizeof(struct usb_interface_descriptor),
            .bDescriptorType = USB_DT_INTERFACE,
            .bInterfaceNumber = 0,
            .bNumEndpoints = 2,
            .bInterfaceClass = 0xff,
            .bInterfaceSubClass = 0x42,
            .bInterfaceProtocol = 0x01,
            .iInterface = 1,
        },
        .source = {
            .bLength = sizeof(struct usb_endpoint_descriptor_no_audio),
            .bDescriptorType = USB_DT_ENDPOINT,
            .bEndpointAddress = 1 | USB_DIR_IN,
            .bmAttributes = USB_ENDPOINT_XFER_BULK,
            .wMaxPacketSize = 64,
        },
        .sink = {
            .bLength = sizeof(struct usb_endpoint_descriptor_no_audio),
            .bDescriptorType = USB_DT_ENDPOINT,
            .bEndpointAddress = 2 | USB_DIR_OUT,
            .bmAttributes = USB_ENDPOINT_XFER_BULK,
            .wMaxPacketSize = 64,
        },
    },
    .hs_descs = {
        .intf = {
            .bLength = sizeof(struct usb_interface_descriptor),
            .bDescriptorType = USB_DT_INTERFACE,
            .bInterfaceNumber = 0,
            .bNumEndpoints = 2,
            .bInterfaceClass = 0xff,
            .bInterfaceSubClass = 0x42,
            .bInterfaceProtocol = 0x01,
            .iInterface = 1,
        },
        .source = {
            .bLength = sizeof(struct usb_endpoint_descriptor_no_audio),
            .bDescriptorType = USB_DT_ENDPOINT,
            .bEndpointAddress = 1 | USB_DIR_IN,
            .bmAttributes = USB_ENDPOINT_XFER_BULK,
            .wMaxPacketSize = 512,
        },
        .sink = {
            .bLength = sizeof(struct usb_endpoint_descriptor_no_audio),
            .bDescriptorType = USB_DT_ENDPOINT,
            .bEndpointAddress = 2 | USB_DIR_OUT,
            .bmAttributes = USB_ENDPOINT_XFER_BULK,
            .wMaxPacketSize = 512,
        },
    },
    .ss_descs = {
        .intf = {
            .bLength = sizeof(struct usb_interface_descriptor),
            .bDescriptorType = USB_DT_INTERFACE,
            .bInterfaceNumber = 0,
            .bNumEndpoints = 2,
            .bInterfaceClass = 0xff,
            .bInterfaceSubClass = 0x42,
            .bInterfaceProtocol = 0x01,
            .iInterface = 1,
        },
        .source = {
            .bLength = sizeof(struct usb_endpoint_descriptor_no_audio),
            .bDescriptorType = USB_DT_ENDPOINT,
            .bEndpointAddress = 1 | USB_DIR_IN,
            .bmAttributes = USB_ENDPOINT_XFER_BULK,
            .wMaxPacketSize = 1024,
        },
        .source_comp = {
            .bLength = sizeof(struct usb_ss_ep_comp_descriptor),
            .bDescriptorType = USB_DT_SS_ENDPOINT_COMP,
            .bMaxBurst = 4,
        },
        .sink = {
            .bLength = sizeof(struct usb_endpoint_descriptor_no_audio),
            .bDescriptorType = USB_DT_ENDPOINT,
            .bEndpointAddress = 2 | USB_DIR_OUT,
            .bmAttributes = USB_ENDPOINT_XFER_BULK,
            .wMaxPacketSize = 1024,
        },
        .sink_comp = {
            .bLength = sizeof(struct usb_ss_ep_comp_descriptor),
            .bDescriptorType = USB_DT_SS_ENDPOINT_COMP,
            .bMaxBurst = 4,
        },
    },
    .os_descs = {
        .header = {
            .interface = 0,
            .dwLength = sizeof(struct usb_os_desc_header) + sizeof(struct usb_ext_compat_desc),
            .bcdVersion = 0x0100,
            .wIndex = 4,
            .bCount = 1,
            .Reserved = 0,
        },
        .compat = {
            .bFirstInterfaceNumber = 0,
            .Reserved1 = 1,
            .CompatibleID = { 'W', 'I', 'N', 'U', 'S', 'B', 0, 0 },
        },
    },
};

struct ffs_strings {
    struct usb_functionfs_strings_head header;
    struct {
        uint16_t code;
        char str1[sizeof(STR_INTERFACE)];
    } __attribute__((packed)) lang0;
} __attribute__((packed));

static const struct ffs_strings g_strings = {
    .header = {
        .magic = FUNCTIONFS_STRINGS_MAGIC,
        .length = sizeof(struct ffs_strings),
        .str_count = 1,
        .lang_count = 1,
    },
    .lang0 = {
        .code = 0x0409,
        .str1 = STR_INTERFACE,
    },
};

static int init_ffs_ep0(void) {
    int fd = open(ADB_FFS_DIR "/ep0", O_RDWR | O_CLOEXEC);
    if (fd < 0) return -1;
    if (write(fd, &g_descs, sizeof(g_descs)) < 0) {
        close(fd);
        return -1;
    }
    if (write(fd, &g_strings, sizeof(g_strings)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void close_stream(struct adb_stream *s, int send_clse) {
    if (!s->active) return;
    if (s->fd_in >= 0) close(s->fd_in);
    if (s->fd_out >= 0 && s->fd_out != s->fd_in) close(s->fd_out);
    if (s->fd_err >= 0) close(s->fd_err);
    free(s->pending_input);
    if (s->pid > 0 && !s->child_exited) {
        kill(-s->pid, SIGHUP);
        kill(s->pid, SIGTERM);
        waitpid(s->pid, NULL, WNOHANG);
    }
    if (send_clse) send_pkt(A_CLSE, s->local_id, s->remote_id, NULL, 0);
    memset(s, 0, sizeof(*s));
    s->fd_in = s->fd_out = -1;
}

static void close_endpoints(void) {
    reset_receive();
    for (int i = 0; i < MAX_STREAMS; i++) close_stream(&g_streams[i], 0);
    g_version = 0;
    if (g_ep2_thread_running) {
        pthread_cancel(g_ep2_thread);
        pthread_join(g_ep2_thread, NULL);
        g_ep2_thread_running = 0;
    }
    if (g_ep2_pipe[0] >= 0) { close(g_ep2_pipe[0]); g_ep2_pipe[0] = -1; }
    if (g_ep2_pipe[1] >= 0) { close(g_ep2_pipe[1]); g_ep2_pipe[1] = -1; }
    if (g_ep2 >= 0) { close(g_ep2); g_ep2 = -1; }
    if (g_ep1 >= 0) { close(g_ep1); g_ep1 = -1; }
}

struct usb_reader {
    aio_context_t context;
    uint8_t *buffers;
};

static void close_reader_pipe(void *arg) {
    struct usb_reader *reader = arg;
    if (reader->context) syscall(SYS_io_destroy, reader->context);
    free(reader->buffers);
    close(g_ep2_pipe[1]);
    g_ep2_pipe[1] = -1;
}

static void *ep2_reader_fn(void *arg) {
    (void)arg;
    /* Keep room for a header and payload from every simultaneous stream. */
    enum { REQUESTS = 2 * MAX_STREAMS };
    struct usb_reader reader = {0};
    struct iocb requests[REQUESTS] = {0};
    struct iocb *submitted[REQUESTS];
    ssize_t completed[REQUESTS];
    volatile unsigned next = 0;
    pthread_cleanup_push(close_reader_pipe, &reader);
    for (int i = 0; i < REQUESTS; i++) completed[i] = -1;
    reader.buffers = malloc(REQUESTS * MAX_PAYLOAD);
    if (!reader.buffers || syscall(SYS_io_setup, REQUESTS, &reader.context) < 0) {
        perror("ADB io_setup");
        goto done;
    }
    for (int i = 0; i < REQUESTS; i++) {
        requests[i].aio_data = i;
        requests[i].aio_lio_opcode = IOCB_CMD_PREAD;
        requests[i].aio_fildes = g_ep2;
        requests[i].aio_buf = (uintptr_t)(reader.buffers + i * MAX_PAYLOAD);
        requests[i].aio_nbytes = MAX_PAYLOAD;
        submitted[i] = &requests[i];
    }
    if (syscall(SYS_io_submit, reader.context, REQUESTS, submitted) != REQUESTS) {
        perror("ADB initial io_submit");
        goto done;
    }
    for (;;) {
        struct io_event event;
        /* Raw io_getevents is not a pthread cancellation point. */
        struct timespec timeout = { .tv_nsec = 100000000 };
        long count = syscall(SYS_io_getevents, reader.context, 1, 1, &event, &timeout);
        pthread_testcancel();
        if (count < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (!count) continue;
        if ((int64_t)event.res < 0 || event.res > MAX_PAYLOAD ||
            event.data >= REQUESTS) {
            fprintf(stderr, "ADB USB completion error: %lld\n", (long long)event.res);
            break;
        }
        completed[event.data] = event.res;
        while (completed[next] >= 0) {
            uint8_t *buffer = reader.buffers + next * MAX_PAYLOAD;
            if (write_exact(g_ep2_pipe[1], buffer, completed[next]) < 0) goto done;
            completed[next] = -1;
            struct iocb *request = &requests[next];
            if (syscall(SYS_io_submit, reader.context, 1, &request) != 1) {
                perror("ADB io_submit");
                goto done;
            }
            next = (next + 1) % REQUESTS;
        }
    }
done:
    pthread_cleanup_pop(1);
    return NULL;
}

static struct adb_stream *find_stream(uint32_t local_id, uint32_t remote_id) {
    for (int i = 0; i < MAX_STREAMS; i++) {
        if (g_streams[i].active && g_streams[i].local_id == local_id &&
            (remote_id == 0 || g_streams[i].remote_id == remote_id))
            return &g_streams[i];
    }
    return NULL;
}

static int prepare_reboot(const char *target) {
    const char *bcb = NULL;
    if (strcmp(target, "bootloader") == 0 || strcmp(target, "fastboot") == 0)
        bcb = "bootonce-bootloader";
    else if (strcmp(target, "recovery") == 0)
        bcb = "boot-recovery";
    if (silex_unmount_storage() < 0) return -1;
    if (bcb) {
        const char *paths[] = { "/dev/disk/by-partlabel/para", "/dev/disk/by-partlabel/misc", NULL };
        for (int i = 0; paths[i]; i++) {
            int fd = open(paths[i], O_RDWR | O_SYNC);
            if (fd >= 0) {
                int result = silex_bcb_write(fd, bcb);
                int saved_errno = errno;
                ioctl(fd, BLKFLSBUF, 0);
                close(fd);
                errno = saved_errno;
                return result;
            }
        }
        errno = ENODEV;
        return -1;
    }
    sync();
    return 0;
}

static void write_bcb_and_reboot(const char *target) {
    const char *mode = NULL;
    if (!strcmp(target, "recovery")) mode = "recovery";
    else if (!strcmp(target, "bootloader") || !strcmp(target, "fastboot")) mode = "bootloader";
    if (mode)
        syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2,
                LINUX_REBOOT_CMD_RESTART2, mode);
    reboot(RB_AUTOBOOT);
}

static void spawn_shell_v2(struct adb_stream *s, const char *cmd) {
    int master = -1;
    pid_t pid = forkpty(&master, NULL, NULL, NULL);
    if (pid < 0) {
        close_stream(s, 1);
        return;
    }
    if (pid == 0) {
        setenv("TERM", "xterm-256color", 1);
        setenv("HOME", "/root", 1);
        setenv("PATH", "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", 1);
        if (cmd && *cmd) {
            execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        } else {
            execl("/bin/sh", "sh", "-i", (char *)NULL);
        }
        _exit(127);
    }
    fcntl(master, F_SETFD, FD_CLOEXEC);
    fcntl(master, F_SETFL, fcntl(master, F_GETFL, 0) | O_NONBLOCK);
    s->kind = STREAM_SHELL_V2;
    s->pid = pid;
    s->fd_in = master;
    s->fd_out = master;
}

static void spawn_exec(struct adb_stream *s, const char *cmd, enum stream_kind kind) {
    int p_in[2], p_out[2], p_err[2] = { -1, -1 };
    if (pipe2(p_in, O_CLOEXEC) < 0) {
        close_stream(s, 1);
        return;
    }
    if (pipe2(p_out, O_CLOEXEC) < 0) {
        close(p_in[0]); close(p_in[1]);
        close_stream(s, 1);
        return;
    }
    if (kind == STREAM_SHELL_V2 && pipe2(p_err, O_CLOEXEC) < 0) {
        close(p_in[0]); close(p_in[1]);
        close(p_out[0]); close(p_out[1]);
        close_stream(s, 1);
        return;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(p_in[0]); close(p_in[1]);
        close(p_out[0]); close(p_out[1]);
        if (p_err[0] >= 0) { close(p_err[0]); close(p_err[1]); }
        close_stream(s, 1);
        return;
    }
    if (pid == 0) {
        setsid();
        dup2(p_in[0], STDIN_FILENO);
        dup2(p_out[1], STDOUT_FILENO);
        dup2(p_err[1] >= 0 ? p_err[1] : p_out[1], STDERR_FILENO);
        close(p_in[0]); close(p_in[1]);
        close(p_out[0]); close(p_out[1]);
        setenv("HOME", "/root", 1);
        setenv("PATH", "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", 1);
        execl("/bin/sh", "sh", "-c", cmd ? cmd : "", (char *)NULL);
        _exit(127);
    }
    close(p_in[0]);
    close(p_out[1]);
    if (p_err[1] >= 0) close(p_err[1]);
    fcntl(p_out[0], F_SETFL, fcntl(p_out[0], F_GETFL, 0) | O_NONBLOCK);
    fcntl(p_in[1], F_SETFL, fcntl(p_in[1], F_GETFL, 0) | O_NONBLOCK);
    if (p_err[0] >= 0) fcntl(p_err[0], F_SETFL, O_NONBLOCK);
    s->kind = kind;
    s->pid = pid;
    s->fd_in = p_in[1];
    s->fd_out = p_out[0];
    s->fd_err = p_err[0];
}

#include "silex-adb-sync.h"
#include "silex-operation-lock.h"

static void handle_open(uint32_t remote_id, const char *svc) {
    if (strncmp(svc, "reboot:", 7) == 0) {
        const char *target = svc + 7;
        if (*target && strcmp(target, "system") && strcmp(target, "recovery") &&
            strcmp(target, "bootloader") && strcmp(target, "fastboot")) {
            send_pkt(A_CLSE, 0, remote_id, NULL, 0);
            return;
        }
        int power_locks[2];
        if (silex_operation_lock(power_locks) < 0) {
            send_pkt(A_CLSE, 0, remote_id, NULL, 0);
            return;
        }
        if (prepare_reboot(target) < 0) {
            perror("ADB reboot preparation");
            silex_operation_unlock(power_locks);
            send_pkt(A_CLSE, 0, remote_id, NULL, 0);
            return;
        }
        uint32_t lid = g_next_id++;
        send_pkt(A_OKAY, lid, remote_id, NULL, 0);
        send_pkt(A_CLSE, lid, remote_id, NULL, 0);
        write_bcb_and_reboot(svc + 7);
        silex_operation_unlock(power_locks);
        return;
    }

    int slot = -1;
    for (int i = 0; i < MAX_STREAMS; i++) {
        if (!g_streams[i].active) { slot = i; break; }
    }
    if (slot < 0) {
        send_pkt(A_CLSE, 0, remote_id, NULL, 0);
        return;
    }

    struct adb_stream *s = &g_streams[slot];
    memset(s, 0, sizeof(*s));
    s->active = 1;
    s->local_id = g_next_id++;
    s->remote_id = remote_id;
    s->fd_in = s->fd_out = s->fd_err = -1;

    if (strcmp(svc, "sync:") == 0) {
        spawn_sync(s);
    } else if (strcmp(svc, "root:") == 0) {
        spawn_exec(s, "printf 'adbd is already running as root\\n'", STREAM_EXEC);
    } else if (strncmp(svc, "sideload-host:", 14) == 0) {
        unsigned long long size;
        unsigned block;
        int parsed = 0;
        if (sscanf(svc + 14, "%llu:%u%n", &size, &block, &parsed) != 2 ||
            svc[14 + parsed] || !size || size > (128ULL << 30) ||
            block < 4096 || block > (1U << 20) ||
            access("/run/silex-sideload/request.json", R_OK) < 0) {
            close_stream(s, 1);
            return;
        }
        char command[256];
        snprintf(command, sizeof(command),
                 "exec python3 /usr/local/lib/silex/adb_sideload.py %llu %u "
                 "2>>/run/silex-sideload/install.log", size, block);
        spawn_exec(s, command, STREAM_EXEC);
    } else if (strncmp(svc, "shell,v2", 8) == 0) {
        const char *colon = strchr(svc, ':');
        if (!colon) {
            close_stream(s, 1);
            return;
        }
        if (memmem(svc, colon - svc, ",pty", 4))
            spawn_shell_v2(s, colon + 1);
        else
            spawn_exec(s, colon + 1, STREAM_SHELL_V2);
    } else if (strncmp(svc, "exec:", 5) == 0) {
        spawn_exec(s, svc + 5, STREAM_EXEC);
    } else if (strncmp(svc, "shell:", 6) == 0) {
        spawn_exec(s, svc + 6, STREAM_EXEC);
    } else {
        close_stream(s, 1);
        return;
    }

    if (s->active) send_pkt(A_OKAY, s->local_id, s->remote_id, NULL, 0);
}

static ssize_t write_child_input(struct adb_stream *s, const uint8_t *buf, size_t len) {
    if (s->fd_in < 0) return len;
    ssize_t written = write(s->fd_in, buf, len);
    if (written >= 0) return written;
    if (errno == EAGAIN || errno == EINTR) return 0;
    if (s->fd_in != s->fd_out) close(s->fd_in);
    s->fd_in = -1;
    return len;
}

static size_t handle_shell_v2_wrte(struct adb_stream *s, const uint8_t *buf, size_t len) {
    size_t pos = 0;
    while (pos < len) {
        if (s->cur_rem == 0) {
            size_t need = 5 - s->hdr_have;
            size_t take = (len - pos < need) ? (len - pos) : need;
            memcpy(s->hdr_buf + s->hdr_have, buf + pos, take);
            s->hdr_have += take;
            pos += take;
            if (s->hdr_have < 5) break;
            s->cur_id = s->hdr_buf[0];
            memcpy(&s->cur_rem, s->hdr_buf + 1, 4);
            s->hdr_have = 0;
            if (s->cur_id == ID_CLOSE_STDIN && s->cur_rem == 0) {
                if (s->fd_in >= 0 && s->fd_in != s->fd_out) {
                    close(s->fd_in);
                    s->fd_in = -1;
                } else {
                    uint8_t eof_ch = 0x04;
                    write_child_input(s, &eof_ch, 1);
                }
            }
            if (s->cur_id == ID_WINDOW_SIZE_CHANGE) s->win_len = 0;
            continue;
        }
        size_t chunk = (len - pos < s->cur_rem) ? (len - pos) : s->cur_rem;
        if (s->cur_id == ID_STDIN && s->fd_in >= 0) {
            chunk = write_child_input(s, buf + pos, chunk);
            if (!chunk) break;
        } else if (s->cur_id == ID_WINDOW_SIZE_CHANGE) {
            size_t space = sizeof(s->win_buf) - 1 - s->win_len;
            size_t cp = chunk < space ? chunk : space;
            memcpy(s->win_buf + s->win_len, buf + pos, cp);
            s->win_len += cp;
            if (chunk == s->cur_rem) {
                s->win_buf[s->win_len] = '\0';
                unsigned rows = 24, cols = 80, xp = 0, yp = 0;
                if (sscanf(s->win_buf, "%ux%u,%ux%u", &rows, &cols, &xp, &yp) >= 2 && s->fd_in >= 0) {
                    struct winsize ws = { .ws_row = rows, .ws_col = cols, .ws_xpixel = xp, .ws_ypixel = yp };
                    ioctl(s->fd_in, TIOCSWINSZ, &ws);
                }
            }
        }
        pos += chunk;
        s->cur_rem -= (uint32_t)chunk;
    }
    return pos;
}

static void forward_stream_input(struct adb_stream *s) {
    const uint8_t *buf = s->pending_input + s->input_offset;
    size_t len = s->input_length - s->input_offset;
    size_t consumed = s->kind == STREAM_SHELL_V2
        ? handle_shell_v2_wrte(s, buf, len) : (size_t)write_child_input(s, buf, len);
    s->input_offset += consumed;
    if (s->input_offset == s->input_length) {
        free(s->pending_input);
        s->pending_input = NULL;
        send_pkt(A_OKAY, s->local_id, s->remote_id, NULL, 0);
    }
}

static void dispatch_ep2_packet(struct adb_msg m, uint8_t *payload) {
    if (!g_version && m.command != A_CNXN) {
        free(payload);
        return;
    }
    if (m.command == A_CNXN ? m.arg0 < A_VERSION : g_version < A_VERSION) {
        uint32_t sum = 0;
        for (uint32_t i = 0; i < m.data_length; i++) sum += payload[i];
        if (sum != m.data_check) {
            free(payload);
            g_transport_failed = 1;
            close_endpoints();
            set_adb_state("Disconnected");
            return;
        }
    }

    switch (m.command) {
        case A_CNXN: {
            const char banner[] = "recovery::ro.product.name=silex;features=shell_v2;";
            if (m.arg0 < 0x01000000U || m.arg1 < sizeof(banner)) break;
            for (int i = 0; i < MAX_STREAMS; i++) close_stream(&g_streams[i], 0);
            g_host_maxdata = m.arg1 < MAX_PAYLOAD ? m.arg1 : MAX_PAYLOAD;
            g_version = m.arg0 < A_VERSION ? m.arg0 : A_VERSION;
            if (send_pkt(A_CNXN, g_version, MAX_PAYLOAD, banner, sizeof(banner) - 1) == 0)
                set_adb_state("Connected");
            break;
        }
        case A_OPEN:
            if (m.arg0 && m.arg1 == 0 && payload && payload[m.data_length - 1] == '\0')
                handle_open(m.arg0, (const char *)payload);
            break;
        case A_WRTE: {
            struct adb_stream *s = find_stream(m.arg1, m.arg0);
            if (m.arg0 && s && s->pending_input) {
                close_stream(s, 1);
            } else if (m.arg0 && s && payload) {
                s->pending_input = payload;
                s->input_offset = 0;
                s->input_length = m.data_length;
                payload = NULL;
                forward_stream_input(s);
            } else if (m.arg0 && s) {
                send_pkt(A_OKAY, s->local_id, s->remote_id, NULL, 0);
            }
            break;
        }
        case A_OKAY: {
            struct adb_stream *s = m.arg0 ? find_stream(m.arg1, m.arg0) : NULL;
            if (s && s->awaiting_okay) {
                s->awaiting_okay = 0;
                if (s->exit_sent) close_stream(s, 1);
            }
            break;
        }
        case A_CLSE: {
            struct adb_stream *s = find_stream(m.arg1, m.arg0);
            if (s) close_stream(s, 1);
            break;
        }
        default:
            break;
    }
    free(payload);
}

static void fail_received_packet(const char *reason) {
    fprintf(stderr, "ADB transport frame rejected: %s\n", reason);
    g_transport_failed = 1;
    close_endpoints();
    set_adb_state("Disconnected");
}

static void expire_received_packet(long long now) {
    if (g_receive.header_have && now - g_receive.last_activity >= PACKET_IDLE_TIMEOUT_MS)
        fail_received_packet("incomplete frame timed out");
}

static void handle_ep2_packet(void) {
    int status = read_packet_part(g_ep2_pipe[0], &g_receive.header,
                                  &g_receive.header_have, sizeof(g_receive.header));
    if (status < 0) { fail_received_packet("header pipe closed"); return; }
    if (!status) return;
    struct adb_msg m = g_receive.header;
    if (m.magic != (m.command ^ UINT32_MAX) || m.data_length > MAX_PAYLOAD) {
        fail_received_packet("invalid header");
        return;
    }
    if (m.data_length) {
        if (!g_receive.payload) g_receive.payload = malloc((size_t)m.data_length + 1);
        if (!g_receive.payload) { fail_received_packet("out of memory"); return; }
        status = read_packet_part(g_ep2_pipe[0], g_receive.payload,
                                  &g_receive.payload_have, m.data_length);
        if (status < 0) { fail_received_packet("payload pipe closed"); return; }
        if (!status) return;
        g_receive.payload[m.data_length] = '\0';
    }
    /* Transfer ownership before dispatch: dispatch can close the transport. */
    uint8_t *payload = g_receive.payload;
    memset(&g_receive, 0, sizeof(g_receive));
    dispatch_ep2_packet(m, payload);
}

static void handle_ep0_events(void) {
    struct usb_functionfs_event ev[8];
    ssize_t r = read(g_ep0, ev, sizeof(ev));
    if (r <= 0) return;
    int n = (int)(r / sizeof(ev[0]));
    for (int i = 0; i < n; i++) {
        switch (ev[i].type) {
            case FUNCTIONFS_ENABLE:
                if (g_ep1 < 0) g_ep1 = open(ADB_FFS_DIR "/ep1", O_WRONLY | O_CLOEXEC);
                if (g_ep2 < 0) g_ep2 = open(ADB_FFS_DIR "/ep2", O_RDONLY | O_CLOEXEC);
                if (g_ep1 >= 0 && g_ep2 >= 0 && !g_ep2_thread_running) {
                    if (pipe2(g_ep2_pipe, O_CLOEXEC) == 0 &&
                        pthread_create(&g_ep2_thread, NULL, ep2_reader_fn, NULL) == 0) {
                        g_ep2_thread_running = 1;
                    }
                }
                if (g_ep2_thread_running) {
                    set_adb_state("Ready");
                } else {
                    close_endpoints();
                    set_adb_state("Error");
                }
                break;
            case FUNCTIONFS_DISABLE:
            case FUNCTIONFS_UNBIND:
                close_endpoints();
                set_adb_state("Disconnected");
                break;
            case FUNCTIONFS_SETUP: {
                ssize_t sr = read(g_ep0, NULL, 0);
                (void)sr;
                break;
            }
            default:
                break;
        }
    }
}

static void forward_stream_output(struct adb_stream *s, int *fd, uint8_t channel) {
    uint8_t buf[16384];
    size_t offset = (s->kind == STREAM_SHELL_V2) ? 5 : 0;
    size_t packet_size = g_host_maxdata < sizeof(buf) ? g_host_maxdata : sizeof(buf);
    ssize_t r = *fd >= 0 ? read(*fd, buf + offset, packet_size - offset) : 0;
    if (r > 0) {
        if (s->kind == STREAM_SHELL_V2) {
            uint32_t len = (uint32_t)r;
            buf[0] = channel;
            memcpy(buf + 1, &len, 4);
        }
        if (send_pkt(A_WRTE, s->local_id, s->remote_id, buf, (uint32_t)r + offset) == 0)
            s->awaiting_okay = 1;
        else
            close_endpoints();
        return;
    }
    if (r < 0 && (errno == EAGAIN || errno == EINTR)) return;

    if (*fd >= 0) {
        if (*fd == s->fd_in) s->fd_in = -1;
        close(*fd);
        *fd = -1;
    }
    if (!s->child_exited || s->fd_out >= 0 || s->fd_err >= 0) return;
    if (s->kind == STREAM_SHELL_V2) {
        uint8_t exit_pkt[6];
        uint32_t one = 1;
        exit_pkt[0] = ID_EXIT;
        memcpy(exit_pkt + 1, &one, 4);
        exit_pkt[5] = WIFEXITED(s->child_status) ? WEXITSTATUS(s->child_status)
            : 128 + WTERMSIG(s->child_status);
        if (send_pkt(A_WRTE, s->local_id, s->remote_id, exit_pkt, sizeof(exit_pkt)) < 0) {
            close_endpoints();
            return;
        }
        s->awaiting_okay = 1;
        s->exit_sent = 1;
        return;
    }
    close_stream(s, 1);
}

static void reap_children(void) {
    int status;
    pid_t pid;
    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        for (int i = 0; i < MAX_STREAMS; i++) {
            struct adb_stream *s = &g_streams[i];
            if (s->active && s->pid == pid) {
                s->child_status = status;
                s->child_exited = 1;
                break;
            }
        }
    }
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    for (int i = 0; i < MAX_STREAMS; i++) g_streams[i].fd_in = g_streams[i].fd_out = -1;

    set_adb_state("Waiting");
    g_ep0 = init_ffs_ep0();
    if (g_ep0 < 0) {
        perror("silex-adbd: init_ffs_ep0");
        set_adb_state("Error");
        return 1;
    }
    set_adb_state("Listening");

    while (!g_transport_failed) {
        struct pollfd pfds[2 + 3 * MAX_STREAMS];
        int map_idx[2 + 3 * MAX_STREAMS];
        int channel[2 + 3 * MAX_STREAMS];
        int nfds = 0;

        pfds[nfds] = (struct pollfd){ .fd = g_ep0, .events = POLLIN };
        map_idx[nfds++] = -1;

        if (g_ep2_pipe[0] >= 0) {
            pfds[nfds] = (struct pollfd){ .fd = g_ep2_pipe[0], .events = POLLIN };
            map_idx[nfds++] = -2;
        }
        for (int i = 0; i < MAX_STREAMS; i++) {
            struct adb_stream *s = &g_streams[i];
            if (!s->active) continue;
            if (s->pending_input && s->fd_in >= 0) {
                pfds[nfds] = (struct pollfd){ .fd = s->fd_in, .events = POLLOUT };
                channel[nfds] = ID_STDIN;
                map_idx[nfds++] = i;
            }
            if (s->awaiting_okay) continue;
            if (s->fd_out >= 0) {
                pfds[nfds] = (struct pollfd){ .fd = s->fd_out, .events = POLLIN };
                channel[nfds] = ID_STDOUT;
                map_idx[nfds++] = i;
            }
            if (s->fd_err >= 0) {
                pfds[nfds] = (struct pollfd){ .fd = s->fd_err, .events = POLLIN };
                channel[nfds] = ID_STDERR;
                map_idx[nfds++] = i;
            }
        }

        int ret = poll(pfds, (nfds_t)nfds, 1000);
        if (ret < 0) {
            if (errno == EINTR) continue;
            break;
        }
        reap_children();
        expire_received_packet(adb_monotonic_ms());
        if (g_transport_failed) continue;
        for (int i = 0; i < nfds; i++) {
            if (!(pfds[i].revents & (POLLIN | POLLOUT | POLLHUP | POLLERR))) continue;
            if (map_idx[i] == -1) {
                handle_ep0_events();
                break;
            }
            if (map_idx[i] == -2) {
                handle_ep2_packet();
                break;
            }
            struct adb_stream *s = &g_streams[map_idx[i]];
            if (!s->active) continue;
            if (channel[i] == ID_STDIN && s->pending_input)
                forward_stream_input(s);
            else if (!s->awaiting_okay && channel[i] == ID_STDOUT)
                forward_stream_output(s, &s->fd_out, ID_STDOUT);
            else if (!s->awaiting_okay && channel[i] == ID_STDERR)
                forward_stream_output(s, &s->fd_err, ID_STDERR);
            if (!g_version) break;
        }
        for (int i = 0; g_version && i < MAX_STREAMS; i++) {
            struct adb_stream *s = &g_streams[i];
            if (s->active && s->pending_input && s->fd_in < 0)
                forward_stream_input(s);
            if (s->active && !s->awaiting_okay && s->child_exited && s->fd_out < 0 && s->fd_err < 0)
                forward_stream_output(s, &s->fd_out, ID_STDOUT);
        }
    }
    close_endpoints();
    if (g_ep0 >= 0) close(g_ep0);
    return g_transport_failed ? 1 : 0;
}
