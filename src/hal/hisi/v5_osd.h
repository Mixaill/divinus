#pragma once
#include "v5_settings.h"
#include <stddef.h>

enum { V5_OSD_COUNT = 8 };
enum v5_result v5_osd_write(unsigned id, char *form, const char *image, size_t length);
void v5_osd_cleanup(void);
int v5_osd_status(unsigned id, char *out, size_t size);
