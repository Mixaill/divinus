#pragma once
#include "v5_settings.h"

bool v5_profile_ready(void);
bool v5_profile_confirm(void);
bool v5_profile_restore(void);
int v5_profile_status(char *out, size_t size);
enum v5_result v5_profile_write(char *form);
bool v5_jpeg_configured(void);
