#pragma once

#include <stddef.h>
#include "v5_raw.h"

enum v5_mode {
    V5_LINEAR, V5_CROP, V5_BIN, V5_HDR12, V5_HDR16, V5_DOL2, V5_RAW10, V5_MODE_COUNT,
    /* The two extra RX configurations share the crop and bin UI modes. */
    V5_CROP60 = V5_MODE_COUNT, V5_BIN60, V5_READOUT_COUNT
};

extern const v5_profile v5_modes[V5_READOUT_COUNT];
extern const char *const v5_mode_names[V5_MODE_COUNT];
int v5_sensor_mode(void);

static inline int v5_mode_index(const v5_profile *p)
{
    int i = (int)(p - v5_modes);
    return i == V5_CROP60 ? V5_CROP : i == V5_BIN60 ? V5_BIN : i;
}

static inline const v5_profile *v5_readout(unsigned mode, unsigned fps)
{
    if (mode >= V5_MODE_COUNT || !fps || fps > 60) return NULL;
    if (mode == V5_DOL2 && fps != 30) return NULL;
    if (fps <= 30) return &v5_modes[mode];
    if (mode == V5_CROP) return &v5_modes[V5_CROP60];
    if (mode == V5_BIN) return &v5_modes[V5_BIN60];
    return NULL;
}

static inline int v5_fits(const v5_profile *p, unsigned width, unsigned height)
{
    return width <= p->width && height <= p->height;
}
