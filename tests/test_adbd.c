/* Native regression checks for ADB transport and shell flow control. */
#define main silex_adbd_main
#include "../src/silex-adbd.c"
#undef main
#include <assert.h>
#include <sys/socket.h>

static struct adb_msg receive(int peer, void *payload, size_t capacity) {
    struct adb_msg msg;
    assert(read_exact(peer, &msg, sizeof(msg)) == 0);
    assert(msg.data_length <= capacity);
    assert(read_exact(peer, payload, msg.data_length) == 0);
    return msg;
}

static void host_packet(uint32_t cmd, uint32_t arg0, uint32_t arg1,
                        const void *payload, uint32_t length) {
    struct adb_msg msg = { cmd, arg0, arg1, length, 0, cmd ^ UINT32_MAX };
    assert(write_exact(g_ep2_pipe[1], &msg, sizeof(msg)) == 0);
    assert(write_exact(g_ep2_pipe[1], payload, length) == 0);
    handle_ep2_packet();
}

static int new_test_transport(void) {
    int pair[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) == 0);
    assert(pipe2(g_ep2_pipe, O_CLOEXEC) == 0);
    g_ep1 = pair[0];
    g_transport_failed = 0;
    return pair[1];
}

static void check_fragmented_packets(void) {
    int peer = new_test_transport();
    struct adb_msg header = { .command=A_CNXN, .arg0=A_VERSION, .arg1=64,
        .data_length=4, .magic=A_CNXN ^ UINT32_MAX };
    assert(write_exact(g_ep2_pipe[1], &header, 8) == 0);
    long long started = adb_monotonic_ms();
    handle_ep2_packet();
    assert(adb_monotonic_ms() - started < 200);
    assert(g_receive.header_have == 8 && !g_version);
    assert(write_exact(g_ep2_pipe[1], (uint8_t *)&header + 8, sizeof(header) - 8) == 0);
    assert(write_exact(g_ep2_pipe[1], "ab", 2) == 0);
    handle_ep2_packet();
    assert(g_receive.payload_have == 2 && !g_version);
    expire_received_packet(g_receive.last_activity + PACKET_IDLE_TIMEOUT_MS - 1);
    assert(!g_transport_failed);
    assert(write_exact(g_ep2_pipe[1], "c\0", 2) == 0);
    handle_ep2_packet();
    uint8_t data[128];
    assert(receive(peer, data, sizeof(data)).command == A_CNXN);
    assert(g_version && !g_receive.header_have && !g_receive.payload);
    expire_received_packet(adb_monotonic_ms() + 2 * PACKET_IDLE_TIMEOUT_MS);
    assert(!g_transport_failed); /* Idle connections do not time out. */
    close_endpoints(); close(peer);

    for (int partial_payload = 0; partial_payload <= 1; partial_payload++) {
        peer = new_test_transport();
        header.data_length = 100;
        assert(write_exact(g_ep2_pipe[1], &header, partial_payload ? sizeof(header) : 8) == 0);
        if (partial_payload) assert(write_exact(g_ep2_pipe[1], "short", 5) == 0);
        started = adb_monotonic_ms();
        handle_ep2_packet();
        assert(adb_monotonic_ms() - started < 200 && !g_transport_failed);
        expire_received_packet(g_receive.last_activity + PACKET_IDLE_TIMEOUT_MS);
        assert(g_transport_failed && g_ep1 < 0 && !g_receive.payload);
        close(peer);
    }
}

int main(void) {
    int transport[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, transport) == 0);
    assert(pipe2(g_ep2_pipe, O_CLOEXEC) == 0);
    g_ep1 = transport[0];
    int peer = transport[1];
    uint8_t data[128];
    const char open[] = "shell,v2,raw:printf out; printf err >&2; exit 42";

    host_packet(A_OPEN, 7, 0, open, sizeof(open));
    assert(!g_streams[0].active);
    host_packet(A_CNXN, A_VERSION, 64, NULL, 0);
    struct adb_msg msg = receive(peer, data, sizeof(data));
    assert(msg.command == A_CNXN && g_host_maxdata == 64);
    host_packet(A_OPEN, 7, 0, open, sizeof(open));
    msg = receive(peer, data, sizeof(data));
    assert(msg.command == A_OKAY && msg.arg1 == 7);
    uint32_t local = msg.arg0;
    struct adb_stream *stream = find_stream(local, 7);
    assert(stream && stream->fd_err >= 0);

    for (int channel = ID_STDOUT; channel <= ID_STDERR; channel++) {
        int *fd = channel == ID_STDOUT ? &stream->fd_out : &stream->fd_err;
        struct pollfd event = { .fd = *fd, .events = POLLIN };
        assert(poll(&event, 1, 2000) == 1);
        forward_stream_output(stream, fd, channel);
        msg = receive(peer, data, sizeof(data));
        assert(msg.command == A_WRTE && msg.data_length == 8);
        assert(stream->awaiting_okay && data[0] == channel);
        assert(memcmp(data + 5, channel == ID_STDOUT ? "out" : "err", 3) == 0);
        host_packet(A_OKAY, 8, local, NULL, 0);
        assert(stream->awaiting_okay);
        host_packet(A_OKAY, 7, local, NULL, 0);
        assert(!stream->awaiting_okay);
    }
    for (int i = 0; !stream->child_exited && i < 200; i++) {
        usleep(10000);
        reap_children();
    }
    assert(stream->child_exited);
    forward_stream_output(stream, &stream->fd_out, ID_STDOUT);
    forward_stream_output(stream, &stream->fd_err, ID_STDERR);
    msg = receive(peer, data, sizeof(data));
    assert(msg.command == A_WRTE && data[0] == ID_EXIT && data[5] == 42);
    assert(stream->active && stream->awaiting_okay);
    host_packet(A_OKAY, 7, local, NULL, 0);
    assert(receive(peer, data, sizeof(data)).command == A_CLSE);
    assert(!stream->active);

    int input[2];
    assert(pipe2(input, O_NONBLOCK | O_CLOEXEC) == 0);
    uint8_t buffer[4096] = { 0 };
    while (write(input[1], buffer, sizeof(buffer)) == sizeof(buffer)) {}
    assert(errno == EAGAIN);
    *stream = (struct adb_stream){ .active = 1, .kind = STREAM_EXEC,
        .fd_in = input[1], .fd_out = -1, .fd_err = -1,
        .local_id = local, .remote_id = 7 };
    host_packet(A_WRTE, 7, local, "input", 5);
    assert(stream->pending_input && stream->input_offset == 0);
    while (read(input[0], buffer, sizeof(buffer)) > 0) {}
    forward_stream_input(stream);
    assert(!stream->pending_input && receive(peer, data, sizeof(data)).command == A_OKAY);
    assert(read_exact(input[0], data, 5) == 0 && memcmp(data, "input", 5) == 0);
    close(input[0]);

    struct adb_msg invalid = { .command = A_OPEN, .magic = 0 };
    assert(write_exact(g_ep2_pipe[1], &invalid, sizeof(invalid)) == 0);
    handle_ep2_packet();
    assert(!g_version && g_ep1 < 0 && g_ep2_pipe[0] < 0);
    close(peer);
    check_fragmented_packets();
    return 0;
}
