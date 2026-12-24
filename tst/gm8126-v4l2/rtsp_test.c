#include <assert.h>
#include <sys/socket.h>

static ssize_t no_network(int fd, const void *buf, size_t length, int flags);
#define send no_network
#include "../../src/rtsp/rtp.c"
#undef send

static unsigned int idrs;
void request_idr(void) { idrs++; }
static ssize_t no_network(int fd, const void *buf, size_t length, int flags)
{
    (void)fd; (void)buf; (void)length; (void)flags;
    assert(!"the producer must never send to the network");
    return -1;
}

int main(void)
{
    struct __rtsp_obj_t server = {.nonblocking_video = 1};
    struct connection_item_t clients[2] = {0};
    pthread_mutex_init(&server.mutex, NULL);
    for (int i = 0; i < 2; i++) {
        clients[i].nonblocking_video = 1;
        clients[i].video_wait_idr = 1;
        clients[i].con_state = __CON_S_PLAYING;
        clients[i].trans[0].is_tcp = 1;
        clients[i].trans[0].channel_rtcp = 1;
        list_add(&server.con_list, &clients[i].list_entry);
    }
    unsigned char idr[] = {
        0,0,0,1,0x67,0x42,0,0x1f,0x11,
        0,0,0,1,0x68,0x22,0x33,0x44,
        0,0,0,1,0x65,0x55,0x66,0x77
    };
    unsigned char pframe[] = {0,0,0,1,0x41,0x11,0x22,0x33};
    hal_vidpack pack = {.data = pframe, .length = sizeof(pframe),
        .timestamp = 10033320, .naluCnt = 1, .nalu = {{.type = 1}}};
    hal_vidstream stream = {.pack = &pack, .count = 1};
    assert(rtp_enqueue_h264(&server, &stream) == SUCCESS);
    assert(!clients[0].tx_len && !clients[1].tx_len && idrs);
    pack.data = idr; pack.length = sizeof(idr); pack.nalu[0].type = 5;
    assert(rtp_enqueue_h264(&server, &stream) == SUCCESS);
    assert(clients[0].tx_len && clients[1].tx_len);
    unsigned int offset = 0, reports = 0;
    while (offset < clients[0].tx_len) {
        unsigned char *packet = clients[0].tx_buf + offset;
        assert(packet[0] == '$');
        unsigned int length = (packet[2] << 8) | packet[3];
        if (packet[1] == 1) {
            assert(length == 28 && packet[5] == RTCP_SR);
            assert(packet[6] == 0 && packet[7] == 6);
            reports++;
        }
        offset += 4 + length;
    }
    assert(offset == clients[0].tx_len && reports == 1);
    uint32_t timestamp;
    memcpy(&timestamp, clients[0].tx_buf + 8, 4);
    assert(ntohl(timestamp) == pack.timestamp * 9 / 100);
    clients[0].tx_len = 0;
    pack.data = pframe; pack.length = sizeof(pframe); pack.nalu[0].type = 1;
    assert(rtp_enqueue_h264(&server, &stream) == SUCCESS);
    assert(clients[0].tx_len && clients[1].video_wait_idr);
    clients[0].tx_len = clients[1].tx_len = 0;
    assert(rtp_enqueue_h264(&server, &stream) == SUCCESS);
    assert(clients[0].tx_len && !clients[1].tx_len);
    clients[0].tx_len = 0;
    pack.data = idr; pack.length = sizeof(idr); pack.nalu[0].type = 5;
    assert(rtp_enqueue_h264(&server, &stream) == SUCCESS);
    assert(clients[0].tx_len && clients[1].tx_len && !clients[1].video_wait_idr);
    pthread_mutex_lock(&server.mutex);
    assert(rtp_enqueue_h264(&server, &stream) == SUCCESS);
    pthread_mutex_unlock(&server.mutex);
    assert(server.video_discontinuity);
    for (int i = 0; i < 2; i++) free(clients[i].tx_buf);
    mime_encoded_delete(server.sprop_sps_b64);
    mime_encoded_delete(server.sprop_sps_b16);
    mime_encoded_delete(server.sprop_pps_b64);
    pthread_mutex_destroy(&server.mutex);
    puts("RTSP: new-viewer IDR, capture timestamps, per-client drops and nonblocking producer pass");
}
