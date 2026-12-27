/* A P frame queued before the IDR request must not be sent to a new client. */
#include <assert.h>
#include "rtsp/rtp.c"

static void deliver(struct connection_item_t *client, unsigned char nal)
{
    struct transfer_item_t transfer = { .con = client };
    struct nal_rtp_t packet = {
        .packet = { .header = { .pt = 96 }, .payload = { nal, 1, 0x80 } },
        .rtpsize = sizeof(rtp_hdr_t) + 3
    };
    assert(__rtp_send_eachconnection(&transfer.list_entry, &packet) == SUCCESS);
}

int main(void)
{
    unsigned char a[RTSP_TX_BATCH], b[RTSP_TX_BATCH];
    struct connection_item_t active = {
        .trans = {{ .is_tcp = 1 }},
        .write_mutex = PTHREAD_MUTEX_INITIALIZER, .tx_buf = a
    };
    struct connection_item_t joining = {
        .trans = {{ .is_tcp = 1, .wait_header = RTSP_HEVC_VPS }},
        .write_mutex = PTHREAD_MUTEX_INITIALIZER, .tx_buf = b
    };

    deliver(&active, 1);
    deliver(&joining, 1);
    assert(active.tx_len > 0 && active.trans[0].rtp_seq == 1);
    assert(!joining.tx_len && !joining.trans[0].rtp_seq && !joining.trans[0].rtcp_packet_cnt);
    deliver(&joining, H265_NAL_TYPE_VPS << 1);
    assert(!joining.trans[0].wait_header && joining.trans[0].rtp_seq == 1);
    assert(b[0] == '$' && b[4 + sizeof(rtp_hdr_t)] == (H265_NAL_TYPE_VPS << 1));
    deliver(&joining, 1);
    assert(joining.trans[0].rtp_seq == 2 && joining.trans[0].rtcp_packet_cnt == 2);
    assert(active.trans[0].rtp_seq == 1);
    active.trans[0].wait_header = RTSP_AVC_SPS;
    deliver(&active, 0x41);
    deliver(&active, 0x65);
    assert(active.trans[0].rtp_seq == 1);
    deliver(&active, 0x67);
    assert(!active.trans[0].wait_header && active.trans[0].rtp_seq == 2);
    pthread_mutex_destroy(&active.write_mutex);
    pthread_mutex_destroy(&joining.write_mutex);
    return 0;
}
