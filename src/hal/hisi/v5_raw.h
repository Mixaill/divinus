#pragma once

#include "ot_common_video.h"

typedef struct {
    const char *object; /* Legacy INI and RAW metadata identifier. */
    unsigned bits, rate;
    ot_pixel_format format;
    unsigned dol2;
    unsigned width, height, ob_lines;
    unsigned sns_mode;
} v5_profile;

/* Optional, caller-owned companions. sample runs while VI still owns the frames. */
struct v5_companions {
    int (*sample)(struct v5_companions *, td_u64 pts);
    unsigned char *nv21, *hevc;
    unsigned width, height, hevc_size;
    char metadata[640];
};
int v5_raw_bundle(int dir, const v5_profile *profile, unsigned width, unsigned height,
                  struct v5_companions *extra);
int v5_raw_save(int dir, const v5_profile *profile, unsigned width, unsigned height);
