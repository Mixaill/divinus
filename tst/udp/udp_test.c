#include "stream.h"
#include <assert.h>
#include <arpa/inet.h>
#include <string.h>
#include <stdio.h>
#include <sys/time.h>
#include <unistd.h>

unsigned millis(void) { return 2000; }

int main(void)
{
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    assert(fd >= 0);
    struct timeval limit = {.tv_sec = 1};
    assert(!setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit)));
    struct sockaddr_in addr = {.sin_family=AF_INET, .sin_addr.s_addr=htonl(INADDR_LOOPBACK)};
    socklen_t len = sizeof(addr);
    assert(!bind(fd, (struct sockaddr *)&addr, len));
    assert(!getsockname(fd, (struct sockaddr *)&addr, &len));
    char url[64];
    snprintf(url, sizeof(url), "udp://127.0.0.1:%u", ntohs(addr.sin_port));
    unsigned port = 35000;
    while (port < 35010 && udp_stream_init(port)) ++port;
    assert(port < 35010);
    assert(udp_stream_add_client("udp://127.0.0.1:65536") == -1);
    assert(udp_stream_add_client("udp://127.0.0.1:5x") == -1);
    assert(udp_stream_add_client("udp://") == -1);
    assert(!udp_stream_add_client(url));
    assert(!udp_stream_add_client(url));
    unsigned char data[3100] = {23,0,0,0,1,64,1,2,0,0,1,40,1};
    memset(data+13, 0x55, sizeof(data)-13);
    hal_vidpack pack = {.data=data, .offset=1, .length=sizeof(data), .timestamp=1000000};
    hal_vidstream stream = {.count=1, .pack=&pack};
    assert(!udp_stream_send_frame(&stream, 1));
    unsigned char buf[1500];
    unsigned short seq;
    unsigned copied = 13;
    for (unsigned i = 0; i < 4; ++i) {
        int n = recv(fd, buf, sizeof(buf), 0);
        assert(n >= 15 && n <= MAX_UDP_PACKET_SIZE && buf[0] == 128);
        assert(buf[1] == (96 | (i == 3 ? 128 : 0)));
        assert(!memcmp(buf + 4, "\0\1\x5f\x90", 4));
        unsigned short current = buf[2]*256 + buf[3];
        if (!i) {
            assert(n == 15 && !memcmp(buf+12, data+5, 3));
        } else {
            assert((unsigned short)(current - seq) == 1);
            assert(buf[12] == 98 && buf[13] == 1);
            assert(buf[14] == (20 | (i == 1 ? 128 : i == 3 ? 64 : 0)));
            assert(!memcmp(buf+15, data+copied, n-15));
            copied += n-15;
        }
        seq = current;
    }
    assert(copied == sizeof(data));
    pack.offset = 8;
    pack.timestamp = 0;
    data[11] = 0x65;
    assert(!udp_stream_send_frame(&stream, 0));
    for (int i = 0; i < 3; i++) {
        assert(recv(fd, buf, sizeof(buf), 0) > 14);
        assert(buf[12] == 0x7c && buf[13] == (5 | (i == 0 ? 128 : i == 2 ? 64 : 0)));
    }
    udp_stream_close();
    close(fd);
}
