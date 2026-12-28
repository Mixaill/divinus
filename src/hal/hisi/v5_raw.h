#pragma once

#include "ot_common_video.h"

typedef struct {
    const char *object;
    unsigned bits, rate;
    ot_pixel_format format;
    unsigned dol2;
    unsigned width, height, ob_lines;
} v5_profile;

int v5_raw_save(int dir, const v5_profile *profile, unsigned width, unsigned height);
