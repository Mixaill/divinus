#pragma once

#include "../types.h"

struct AppConfig;
void v5_system_identify(void);
int v5_start(const struct AppConfig *config, int (*deliver)(char, hal_vidstream *));
void v5_video_request_idr(void);
int v5_stop(void);
