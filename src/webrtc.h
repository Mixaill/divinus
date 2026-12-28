#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "hal/types.h"

enum { WEBRTC_TOKEN = 33, WEBRTC_SDP = 4096 };

/* The HTTP owner serializes signaling. The preview thread polls both codecs. */
int webrtc_offer(const char *address, bool hevc, unsigned preview_fps,
                 char token[WEBRTC_TOKEN], char sdp[WEBRTC_SDP]);
int webrtc_answer(const char *token, const char *sdp, uint32_t *base);
static inline uint32_t webrtc_ticks(uint32_t base, uint64_t pts_us)
{
    return base + pts_us * 9 / 100;
}
int webrtc_close(const char *token);
bool webrtc_poll(void); /* true only when the AVC preview is needed */
void webrtc_hevc_frame(const hal_vidstream *frame);
bool webrtc_hevc_needs_idr(uint64_t pts_us);
bool webrtc_needs_idr(void);
void webrtc_video(uint64_t pts_us, bool idr, const char *sps, unsigned sps_len,
                  const char *pps, unsigned pps_len, const char *sample, unsigned len);
void webrtc_stop(void);
