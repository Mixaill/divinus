#pragma once

#include "../types.h"

int v5_copy_yuv_pts(int chn, unsigned char *nv21, unsigned width, unsigned height, unsigned long long *pts, unsigned long long target);
int v5_copy_yuv(int chn, unsigned char *nv21, unsigned width, unsigned height);
int v5_snapshot_copy(unsigned char *nv21, unsigned width, unsigned height);
int v5_snapshot_encode(const unsigned char *nv21, unsigned width, unsigned height,
                       unsigned out_width, unsigned out_height, unsigned quality,
                       int gray, hal_jpegdata *jpeg);
