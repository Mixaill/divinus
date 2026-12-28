#pragma once

#include "v5_raw.h"

enum v5_mode {
    V5_LINEAR, V5_CROP, V5_BIN, V5_HDR12, V5_HDR16, V5_DOL2, V5_MODE_COUNT
};

extern const v5_profile v5_modes[V5_MODE_COUNT];
extern const char *const v5_mode_names[V5_MODE_COUNT];
int v5_sensor_mode(void);

static inline int v5_valid_rate(const v5_profile *p, unsigned fps)
{
    return p->dol2 ? fps == 30 : fps >= 1 && fps <= 30;
}

static inline int v5_fits(const v5_profile *p, unsigned width, unsigned height)
{
    return width <= p->width && height <= p->height;
}
