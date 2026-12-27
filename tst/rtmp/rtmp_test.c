#include "rtmp.h"
#include <assert.h>
#include "receiver.h"

static void *sink(void *arg)
{
    receive_video(*(int *)arg);
    return NULL;
}

static void send_nal(unsigned type)
{
    unsigned char data[412] = {7, 0, 0, 0, 1, type << 1, 1, 2, 3};
    unsigned len = type < 32 ? 411 : 8;
    hal_vidpack pack = {.data=data, .offset=1, .length=len+1, .naluCnt=1,
                        .nalu={{.length=len, .offset=0, .type=type}}};
    assert(!rtmp_ingest_video(&pack, 1));
}

volatile char keepRunning = 1;

static void *peer(void *arg)
{
    int fd = accept(*(int *)arg, NULL, NULL);
    assert(fd >= 0);
    unsigned char buf[3073] = {0};
    assert(recv(fd, buf, 1537, MSG_WAITALL) == 1537 && buf[0] == 3);
    assert(send(fd, buf, sizeof(buf), 0) == sizeof(buf));
    assert(recv(fd, buf, 1536, MSG_WAITALL) == 1536);
    while (recv(fd, buf, sizeof(buf), 0) > 0) {}
    close(fd);
    return NULL;
}

int main(void)
{
    alarm(8);
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    assert(listener >= 0);
    struct sockaddr_in addr = {.sin_family=AF_INET, .sin_addr.s_addr=htonl(INADDR_LOOPBACK)};
    socklen_t len = sizeof(addr);
    assert(!bind(listener, (struct sockaddr *)&addr, len));
    assert(!getsockname(listener, (struct sockaddr *)&addr, &len));
    char url[64];
    snprintf(url, sizeof(url), "rtmp://127.0.0.1:%u/app/test", ntohs(addr.sin_port));
    assert(rtmp_init(url) != 0);
    rtmp_close();
    assert(!listen(listener, 1));
    for (int i = 0; i < 2; ++i) {
        pthread_t thread;
        assert(!pthread_create(&thread, NULL, peer, &listener));
        assert(!rtmp_init(url));
        usleep(10000);
        rtmp_close();
        pthread_join(thread, NULL);
    }
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, sink, &listener));
    flv_set_config(3840, 2160, 30, HAL_AUDCODEC_UNSPEC, 0, 0, 0);
    assert(!rtmp_init(url));
    send_nal(32);
    send_nal(33);
    send_nal(34);
    send_nal(20);
    send_nal(1);
    send_nal(0);
    pthread_join(thread, NULL);
    rtmp_close();
    close(listener);
}
