#pragma once
#include "v5_settings.h"
#include <stdint.h>

/* Serialized with ISP startup/shutdown by v5_hal.c. */
void v5_controls_init(int mode, unsigned fps);
int v5_controls_status(char *out, size_t size);
enum v5_result v5_controls_write(char *form);
int v5_camera_isp_status(char *out, size_t size);
enum v5_result v5_camera_isp_write(char *form);

struct v5_reading {
    uint64_t start, end;
    char json[384];
};
int v5_measure(struct v5_reading *out);
