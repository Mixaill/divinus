#pragma once
#include "v5_settings.h"

int v5_profile_status(char *out, size_t size);
enum v5_result v5_profile_write(char *form);
bool v5_jpeg_configured(void);
