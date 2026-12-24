#include <assert.h>
#include <sys/socket.h>
#include "../../src/rtsp/rtsp.c"

void request_idr(void) {}

static void writable(struct sock_select_t *socks, int fd)
{
    FD_ZERO(&socks->rfds);
    FD_ZERO(&socks->wfds);
    FD_SET(fd, &socks->wfds);
}

int main(void)
{
    int pair[2], size = 4096;
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
    assert(!setsockopt(pair[0], SOL_SOCKET, SO_SNDBUF, &size, sizeof(size)));
    struct __rtsp_obj_t server = {.nonblocking_video = 1};
    struct connection_item_t con = {.nonblocking_video = 1, .client_fd = pair[0],
        .con_state = __CON_S_PLAYING};
    con.trans[0].is_tcp = 1;
    con.tx_len = con.tx_capacity = 100000;
    con.tx_buf = malloc(con.tx_len);
    memset(con.tx_buf, 0x55, con.tx_len);
    struct sock_select_t socks = {.h_rtsp = &server};
    writable(&socks, pair[0]);
    assert(__message_proc_sock(&con.list_entry, &socks) == SUCCESS);
    assert(con.tx_sent > 0 && con.tx_sent < con.tx_len);
    const char reply[] = "RTSP/1.0 200 OK\r\nCSeq: 7\r\n\r\n";
    assert(__rtsp_write(&con, "%s", reply) == sizeof(reply) - 1);
    unsigned char received[100000 + sizeof(reply)];
    size_t total = 0;
    for (int i = 0; i < 1000 && (con.tx_len || con.reply_len); i++) {
        ssize_t got = recv(pair[1], received + total, sizeof(received) - total, MSG_DONTWAIT);
        if (got > 0) total += got;
        writable(&socks, pair[0]);
        assert(__message_proc_sock(&con.list_entry, &socks) == SUCCESS);
    }
    ssize_t got = recv(pair[1], received + total, sizeof(received) - total, MSG_DONTWAIT);
    if (got > 0) total += got;
    assert(total == 100000 + sizeof(reply) - 1);
    for (int i = 0; i < 100000; i++) assert(received[i] == 0x55);
    assert(!memcmp(received + 100000, reply, sizeof(reply) - 1));
    assert(!con.tx_len && !con.reply_len);
    free(con.tx_buf);
    free(con.reply_buf);
    close(pair[0]); close(pair[1]);
    puts("RTSP: partial TCP access units finish before control responses, with no blocking");
}
