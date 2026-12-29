#pragma once
#include "v5_settings.h"

/* Serialized with ISP startup/shutdown by v5_hal.c. */
void v5_controls_init(int mode, unsigned fps);
int v5_controls_status(char *out, size_t size);
enum v5_result v5_controls_write(char *form);
int v5_camera_isp_status(char *out, size_t size);
enum v5_result v5_camera_isp_write(char *form);
int v5_measure(char *out, size_t size);
