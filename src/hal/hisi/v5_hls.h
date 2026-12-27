#pragma once
#include <stdbool.h>
#include "../../fmt/bitbuf.h"

enum { HLS_WIDTH = 1280, HLS_HEIGHT = 720, HLS_FPS = 15 };
int v5_hls_orientation(bool mirror, bool flip);
void *v5_hls_run(void *arg);
int v5_hls_get(const char *uri, struct BitBuf *body, const char **mime);
