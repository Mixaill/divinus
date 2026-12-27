#pragma once
#include <stdbool.h>
#include "../../fmt/bitbuf.h"

/* WebRTC and HLS share VPSS2 and a single AVC encoder. */
#ifdef DIVINUS_WEBRTC
enum { HLS_WIDTH = 1920, HLS_HEIGHT = 1080, HLS_MAX_FPS = 30, HLS_KBPS = 4000 };
#else
enum { HLS_WIDTH = 1280, HLS_HEIGHT = 720, HLS_MAX_FPS = 15, HLS_KBPS = 1500 };
#endif
int v5_hls_orientation(bool mirror, bool flip);
void *v5_hls_run(void *arg);
int v5_hls_get(const char *uri, struct BitBuf *body, const char **mime);
