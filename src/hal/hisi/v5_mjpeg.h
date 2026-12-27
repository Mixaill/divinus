#pragma once
#include <stdbool.h>

struct AppConfig;
void *v5_mjpeg_run(void *arg);
int v5_mjpeg_orientation(bool mirror, bool flip);
