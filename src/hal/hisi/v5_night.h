#pragma once
#include "v5_settings.h"
#include <stddef.h>

struct IniConfig;
bool v5_night_configure(struct IniConfig *ini);
void v5_night_start(void);
void v5_night_tick(void);
void v5_night_stop(void);
enum v5_result v5_night_write(char *form);
int v5_night_status(char *out, size_t size);
