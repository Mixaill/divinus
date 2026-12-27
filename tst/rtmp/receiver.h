#pragma once
#include <assert.h>
#include <stdint.h>
#include <sys/socket.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* A loopback sink for the simple handshake and the publisher's format-0
 * messages. Check framing, actual payload bytes and the first sync sample. */
static void read_exact(int fd, void *data, size_t size)
{
    assert(recv(fd, data, size, MSG_WAITALL) == (ssize_t)size);
}

static void receive_video(int listener)
{
    int fd = accept(listener, NULL, NULL);
    assert(fd >= 0);
    uint8_t handshake[3073] = {0};
    read_exact(fd, handshake, 1537);
    assert(handshake[0] == 3);
    assert(send(fd, handshake, sizeof(handshake), 0) == sizeof(handshake));
    read_exact(fd, handshake, 1536);
    int commands = 0, metadata = 0, config = 0, frames = 0;
    while (frames < 3) {
        uint8_t head[12];
        read_exact(fd, head, sizeof(head));
        assert((head[0] >> 6) == 0);
        unsigned size = (head[4] << 16) | (head[5] << 8) | head[6];
        assert(size && size < 8000000);
        uint8_t *body = malloc(size);
        assert(body);
        for (unsigned offset = 0; offset < size; offset += 128) {
            if (offset) {
                uint8_t continuation;
                read_exact(fd, &continuation, 1);
                assert(continuation == (head[0] | 192));
            }
            read_exact(fd, body+offset, size-offset > 128 ? 128 : size-offset);
        }
        if (head[7] == 20) {
            const char *names[] = {"connect", "createStream", "publish"};
            assert(commands < 3 && size >= 3 + strlen(names[commands]));
            assert(!memcmp(body+3, names[commands], strlen(names[commands])));
            ++commands;
        } else if (head[7] == 18) {
            metadata++;
        } else {
            assert(commands == 3 && metadata == 1 && head[7] == 9 && size > 10);
            assert((body[0] & 15) == 12);
            if (!body[1]) {
                assert(body[5] == 1 && size > 30);
                ++config;
            } else {
                assert(config == 1 && body[1] == 1);
                unsigned count = (body[5]<<24) | (body[6]<<16) | (body[7]<<8) | body[8];
                assert(count == size-9);
                int type = (body[9] >> 1) & 63;
                if (!frames) assert((body[0] >> 4) == 1 && (type == 19 || type == 20));
                else assert((body[0] >> 4) == 2 && (type == 0 || type == 1));
                ++frames;
            }
        }
        free(body);
    }
    close(fd);
}
