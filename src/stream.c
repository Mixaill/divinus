#include "stream.h"
#include "fmt/nal.h"
#include "hal/tools.h"

/* Configure at startup, send from the video thread, close after its join.
 * Only explicit destinations may receive camera data. */
static struct {
    int fd;
    struct sockaddr_in dest[UDP_MAX_CLIENTS];
    unsigned count;
    uint32_t ssrc;
    uint16_t sequence;
} output = {.fd = -1};

int udp_stream_init(unsigned short port)
{
    struct sockaddr_in addr = {.sin_family = AF_INET,
        .sin_port = htons(port ? port : UDP_DEFAULT_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY)};
    if (output.fd >= 0) return EXIT_FAILURE;
    output.fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (output.fd < 0) return EXIT_FAILURE;
    if (bind(output.fd, (struct sockaddr *)&addr, sizeof(addr))) {
        udp_stream_close();
        return EXIT_FAILURE;
    }
    output.ssrc = rand();
    output.sequence = rand();
    return EXIT_SUCCESS;
}

void udp_stream_close(void)
{
    if (output.fd >= 0) close(output.fd);
    output.fd = -1;
    output.count = 0;
}

int udp_stream_add_client(const char *url)
{
    if (output.fd < 0 || !url || strncmp(url, "udp://", 6)) return -1;
    const char *host = url + 6, *sep = strchr(host, ':');
    size_t len = sep ? (size_t)(sep - host) : strlen(host);
    char ip[INET_ADDRSTRLEN];
    if (!len || len >= sizeof(ip)) return -1;
    memcpy(ip, host, len);
    ip[len] = 0;
    unsigned long port = UDP_DEFAULT_PORT;
    if (sep) {
        const char *p = sep + 1;
        if (!*p || p[strspn(p, "0123456789")]) return -1;
        port = strtoul(p, NULL, 10);
        if (!port || port > UINT16_MAX) return -1;
    }
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(port)};
    if (inet_pton(AF_INET, ip, &addr.sin_addr) != 1 || !addr.sin_addr.s_addr ||
        addr.sin_addr.s_addr == INADDR_BROADCAST) return -1;
    for (unsigned i = 0; i < output.count; ++i)
        if (output.dest[i].sin_addr.s_addr == addr.sin_addr.s_addr &&
            output.dest[i].sin_port == addr.sin_port) return i;
    if (output.count >= UDP_MAX_CLIENTS) return -1;
    output.dest[output.count] = addr;
    return output.count++;
}

static int send_packet(unsigned char *packet, size_t size, uint32_t stamp, bool last)
{
    uint16_t seq = htons(output.sequence++);
    uint32_t ts = htonl(stamp), id = htonl(output.ssrc);
    packet[0] = 0x80;
    packet[1] = 96 | (last ? 0x80 : 0);
    memcpy(packet + 2, &seq, 2);
    memcpy(packet + 4, &ts, 4);
    memcpy(packet + 8, &id, 4);
    int rc = 0;
    for (unsigned i = 0; i < output.count; ++i) {
        struct sockaddr_in *dest = &output.dest[i];
        if (sendto(output.fd, packet, size, MSG_DONTWAIT,
                   (struct sockaddr *)dest, sizeof(*dest)) != (ssize_t)size)
            rc = EXIT_FAILURE;
    }
    return rc;
}

/* RFC 6184 FU-A and RFC 7798 FU. The NAL header is represented by the FU
 * headers and must not also appear at the start of the fragment body. */
static int send_nal(const unsigned char *data, size_t size, int hevc, uint32_t ts, bool last)
{
    unsigned char packet[MAX_UDP_PACKET_SIZE];
    unsigned char *p = packet + RTP_HEADER_SIZE;
    const size_t capacity = sizeof(packet) - RTP_HEADER_SIZE;
    if (size < (hevc ? 2U : 1U)) return EXIT_FAILURE;
    if (size <= capacity) {
        memcpy(p, data, size);
        return send_packet(packet, RTP_HEADER_SIZE + size, ts, last);
    }
    size_t header = hevc ? 3 : 2;
    unsigned type;
    if (hevc) {
        p[0] = (data[0] & 0x81) | (49 << 1);
        p[1] = data[1];
        type = (data[0] >> 1) & 63;
    } else {
        p[0] = (data[0] & 0xe0) | 28;
        type = data[0] & 31;
    }
    size -= header - 1;
    data += header - 1;
    int rc = 0;
    for (bool first = true; size; first = false) {
        size_t bytes = size > capacity - header ? capacity - header : size;
        p[header - 1] = type | (first ? 0x80 : 0) | (size == bytes ? 0x40 : 0);
        memcpy(p + header, data, bytes);
        rc |= send_packet(packet, RTP_HEADER_SIZE + header + bytes, ts, last && size == bytes);
        size -= bytes;
        data += bytes;
    }
    return rc;
}

int udp_stream_send_frame(const hal_vidstream *stream, int hevc)
{
    if (!output.count || !stream || !stream->count || !stream->pack) return EXIT_FAILURE;
    uint64_t pts = stream->pack[0].timestamp;
    uint32_t ts = pts ? (uint32_t)(pts * 9 / 100) : millis() * 90U;
    unsigned char *pending = NULL;
    size_t length = 0;
    int rc = 0;
    for (unsigned i = 0; i < stream->count; ++i) {
        const hal_vidpack *pack = &stream->pack[i];
        if (!pack->data || pack->offset >= pack->length) continue;
        unsigned char *buf = pack->data + pack->offset, *nal = buf;
        size_t len = 0;
        while (!nal_split(buf, &nal, &len, pack->length - pack->offset)) {
            if (pending) rc |= send_nal(pending, length, hevc, ts, false);
            pending = nal;
            length = len;
        }
    }
    if (!pending) return EXIT_FAILURE;
    return rc | send_nal(pending, length, hevc, ts, true);
}
