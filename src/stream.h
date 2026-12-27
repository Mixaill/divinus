#pragma once

#include "hal/types.h"

#define MAX_UDP_PACKET_SIZE 1400
#define UDP_DEFAULT_PORT 5600
#define RTP_HEADER_SIZE 12
#define UDP_MAX_CLIENTS 8

int udp_stream_init(unsigned short port);
void udp_stream_close(void);
int udp_stream_add_client(const char *url);
int udp_stream_send_frame(const hal_vidstream *stream, int hevc);
