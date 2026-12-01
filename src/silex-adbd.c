#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/usb/ch9.h>
#include <linux/usb/functionfs.h>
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
#include <termios.h>
#include <unistd.h>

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
    int want_close;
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
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        p += w;
        len -= (size_t)w;
    }
    return 0;
}

static int read_exact(int fd, void *buf, size_t len) {
    uint8_t *p = buf;
    while (len > 0) {
        ssize_t r = read(fd, p, len);
        if (r <= 0) {
            if (r < 0 && errno == EINTR) continue;
            return -1;
        }
        p += r;
        len -= (size_t)r;
    }
    return 0;
}

static int send_pkt(uint32_t cmd, uint32_t arg0, uint32_t arg1, const void *data, uint32_t len) {
    if (g_ep1 < 0) return -1;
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
            .interface = 1,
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
    int fd = open(ADB_FFS_DIR "/ep0", O_RDWR);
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
    if (s->pid > 0) {
        kill(-s->pid, SIGHUP);
        kill(s->pid, SIGTERM);
        waitpid(s->pid, NULL, WNOHANG);
    }
    if (send_clse) send_pkt(A_CLSE, s->local_id, s->remote_id, NULL, 0);
    memset(s, 0, sizeof(*s));
    s->fd_in = s->fd_out = -1;
}

static void close_endpoints(void) {
    for (int i = 0; i < MAX_STREAMS; i++) close_stream(&g_streams[i], 0);
    if (g_ep2 >= 0) { close(g_ep2); g_ep2 = -1; }
    if (g_ep2_thread_running) {
        pthread_cancel(g_ep2_thread);
        pthread_join(g_ep2_thread, NULL);
        g_ep2_thread_running = 0;
    }
    if (g_ep2_pipe[0] >= 0) { close(g_ep2_pipe[0]); g_ep2_pipe[0] = -1; }
    if (g_ep2_pipe[1] >= 0) { close(g_ep2_pipe[1]); g_ep2_pipe[1] = -1; }
    if (g_ep1 >= 0) { close(g_ep1); g_ep1 = -1; }
}

static void *ep2_reader_fn(void *arg) {
    (void)arg;
    uint8_t buf[65536];
    for (;;) {
        ssize_t r = read(g_ep2, buf, sizeof(buf));
        if (r <= 0) {
            if (r < 0 && errno == EINTR) continue;
            break;
        }
        if (write_exact(g_ep2_pipe[1], buf, (size_t)r) < 0) break;
    }
    if (g_ep2_pipe[1] >= 0) { close(g_ep2_pipe[1]); g_ep2_pipe[1] = -1; }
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

static void write_bcb_and_reboot(const char *target) {
    const char *bcb = NULL;
    if (strcmp(target, "bootloader") == 0 || strcmp(target, "fastboot") == 0)
        bcb = "bootonce-bootloader";
    else if (strcmp(target, "recovery") == 0)
        bcb = "boot-recovery";

    if (bcb) {
        const char *paths[] = { "/dev/disk/by-partlabel/para", "/dev/disk/by-partlabel/misc", NULL };
        for (int i = 0; paths[i]; i++) {
            int fd = open(paths[i], O_WRONLY);
            if (fd >= 0) {
                char buf[64] = {0};
                snprintf(buf, sizeof(buf), "%s", bcb);
                ssize_t w = write(fd, buf, sizeof(buf));
                (void)w;
                fsync(fd);
                close(fd);
                break;
            }
        }
    }
    sync();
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
    fcntl(master, F_SETFL, fcntl(master, F_GETFL, 0) | O_NONBLOCK);
    s->kind = STREAM_SHELL_V2;
    s->pid = pid;
    s->fd_in = master;
    s->fd_out = master;
}

static void spawn_exec(struct adb_stream *s, const char *cmd) {
    int p_in[2], p_out[2];
    if (pipe(p_in) < 0 || pipe(p_out) < 0) {
        close_stream(s, 1);
        return;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(p_in[0]); close(p_in[1]);
        close(p_out[0]); close(p_out[1]);
        close_stream(s, 1);
        return;
    }
    if (pid == 0) {
        setsid();
        dup2(p_in[0], STDIN_FILENO);
        dup2(p_out[1], STDOUT_FILENO);
        dup2(p_out[1], STDERR_FILENO);
        close(p_in[0]); close(p_in[1]);
        close(p_out[0]); close(p_out[1]);
        setenv("HOME", "/root", 1);
        setenv("PATH", "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", 1);
        execl("/bin/sh", "sh", "-c", cmd ? cmd : "", (char *)NULL);
        _exit(127);
    }
    close(p_in[0]);
    close(p_out[1]);
    fcntl(p_out[0], F_SETFL, fcntl(p_out[0], F_GETFL, 0) | O_NONBLOCK);
    s->kind = STREAM_EXEC;
    s->pid = pid;
    s->fd_in = p_in[1];
    s->fd_out = p_out[0];
}

static void handle_open(uint32_t remote_id, const char *svc) {
    if (strncmp(svc, "reboot:", 7) == 0) {
        uint32_t lid = g_next_id++;
        send_pkt(A_OKAY, lid, remote_id, NULL, 0);
        send_pkt(A_CLSE, lid, remote_id, NULL, 0);
        write_bcb_and_reboot(svc + 7);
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
    s->fd_in = s->fd_out = -1;

    if (strncmp(svc, "shell,v2", 8) == 0) {
        const char *colon = strchr(svc, ':');
        spawn_shell_v2(s, colon ? colon + 1 : "");
    } else if (strncmp(svc, "exec:", 5) == 0) {
        spawn_exec(s, svc + 5);
    } else if (strncmp(svc, "shell:", 6) == 0) {
        spawn_exec(s, svc + 6);
    } else {
        close_stream(s, 1);
        return;
    }

    if (s->active) send_pkt(A_OKAY, s->local_id, s->remote_id, NULL, 0);
}

static void handle_shell_v2_wrte(struct adb_stream *s, const uint8_t *buf, size_t len) {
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
                uint8_t eof_ch = 0x04;
                ssize_t w = write(s->fd_in, &eof_ch, 1);
                (void)w;
            }
            if (s->cur_id == ID_WINDOW_SIZE_CHANGE) s->win_len = 0;
            continue;
        }
        size_t chunk = (len - pos < s->cur_rem) ? (len - pos) : s->cur_rem;
        if (s->cur_id == ID_STDIN && s->fd_in >= 0) {
            write_exact(s->fd_in, buf + pos, chunk);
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
}

static void handle_ep2_packet(void) {
    struct adb_msg m;
    if (read_exact(g_ep2_pipe[0], &m, sizeof(m)) < 0) {
        close_endpoints();
        set_adb_state("Disconnected");
        return;
    }

    uint8_t *payload = NULL;
    if (m.data_length > 0) {
        if (m.data_length > MAX_PAYLOAD * 2) return;
        payload = malloc(m.data_length + 1);
        if (!payload) return;
        if (read_exact(g_ep2_pipe[0], payload, m.data_length) < 0) {
            free(payload);
            close_endpoints();
            set_adb_state("Disconnected");
            return;
        }
        payload[m.data_length] = '\0';
    }

    switch (m.command) {
        case A_CNXN: {
            g_host_maxdata = (m.arg1 > 0 && m.arg1 < MAX_PAYLOAD) ? m.arg1 : MAX_PAYLOAD;
            uint32_t ver = (m.arg0 > 0 && m.arg0 < A_VERSION) ? m.arg0 : A_VERSION;
            const char *banner = "recovery::ro.product.name=silex;features=shell_v2,cmd";
            send_pkt(A_CNXN, ver, g_host_maxdata, banner, (uint32_t)strlen(banner) + 1);
            set_adb_state("Connected");
            break;
        }
        case A_OPEN:
            handle_open(m.arg0, payload ? (const char *)payload : "");
            break;
        case A_WRTE: {
            struct adb_stream *s = find_stream(m.arg1, m.arg0);
            if (s && payload && m.data_length > 0) {
                if (s->kind == STREAM_SHELL_V2)
                    handle_shell_v2_wrte(s, payload, m.data_length);
                else if (s->fd_in >= 0)
                    write_exact(s->fd_in, payload, m.data_length);
                send_pkt(A_OKAY, s->local_id, s->remote_id, NULL, 0);
            }
            break;
        }
        case A_OKAY:
            break;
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

static void handle_ep0_events(void) {
    struct usb_functionfs_event ev[8];
    ssize_t r = read(g_ep0, ev, sizeof(ev));
    if (r <= 0) return;
    int n = (int)(r / sizeof(ev[0]));
    for (int i = 0; i < n; i++) {
        switch (ev[i].type) {
            case FUNCTIONFS_ENABLE:
                if (g_ep1 < 0) g_ep1 = open(ADB_FFS_DIR "/ep1", O_WRONLY);
                if (g_ep2 < 0) g_ep2 = open(ADB_FFS_DIR "/ep2", O_RDONLY);
                if (g_ep1 >= 0 && g_ep2 >= 0 && !g_ep2_thread_running) {
                    if (pipe(g_ep2_pipe) == 0 &&
                        pthread_create(&g_ep2_thread, NULL, ep2_reader_fn, NULL) == 0) {
                        g_ep2_thread_running = 1;
                    }
                }
                set_adb_state((g_ep1 >= 0 && g_ep2 >= 0 && g_ep2_thread_running) ? "Ready" : "Error");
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

static void forward_stream_output(struct adb_stream *s) {
    uint8_t buf[16384];
    size_t offset = (s->kind == STREAM_SHELL_V2) ? 5 : 0;
    ssize_t r = read(s->fd_out, buf + offset, sizeof(buf) - offset);
    if (r > 0) {
        if (s->kind == STREAM_SHELL_V2) {
            uint32_t len = (uint32_t)r;
            buf[0] = ID_STDOUT;
            memcpy(buf + 1, &len, 4);
            send_pkt(A_WRTE, s->local_id, s->remote_id, buf, len + 5);
        } else {
            send_pkt(A_WRTE, s->local_id, s->remote_id, buf, (uint32_t)r);
        }
        return;
    }
    if (r < 0 && (errno == EAGAIN || errno == EINTR)) return;

    /* EOF or error: send exit packet for shell_v2 and close stream */
    int status = 0;
    if (s->pid > 0) waitpid(s->pid, &status, 0);
    s->pid = -1;
    if (s->kind == STREAM_SHELL_V2) {
        uint8_t exit_pkt[6];
        uint32_t one = 1;
        exit_pkt[0] = ID_EXIT;
        memcpy(exit_pkt + 1, &one, 4);
        exit_pkt[5] = WIFEXITED(status) ? (uint8_t)WEXITSTATUS(status) : 1;
        send_pkt(A_WRTE, s->local_id, s->remote_id, exit_pkt, 6);
    }
    close_stream(s, 1);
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

    for (;;) {
        struct pollfd pfds[2 + MAX_STREAMS];
        int map_idx[2 + MAX_STREAMS];
        int nfds = 0;

        pfds[nfds] = (struct pollfd){ .fd = g_ep0, .events = POLLIN };
        map_idx[nfds++] = -1;

        if (g_ep2_pipe[0] >= 0) {
            pfds[nfds] = (struct pollfd){ .fd = g_ep2_pipe[0], .events = POLLIN };
            map_idx[nfds++] = -2;
        }
        for (int i = 0; i < MAX_STREAMS; i++) {
            if (g_streams[i].active && g_streams[i].fd_out >= 0) {
                pfds[nfds] = (struct pollfd){ .fd = g_streams[i].fd_out, .events = POLLIN };
                map_idx[nfds++] = i;
            }
        }

        int ret = poll(pfds, (nfds_t)nfds, 1000);
        if (ret < 0) {
            if (errno == EINTR) continue;
            break;
        }
        for (int i = 0; i < nfds; i++) {
            if (!(pfds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            if (map_idx[i] == -1) handle_ep0_events();
            else if (map_idx[i] == -2) handle_ep2_packet();
            else forward_stream_output(&g_streams[map_idx[i]]);
        }
    }
    close_endpoints();
    if (g_ep0 >= 0) close(g_ep0);
    return 0;
}
