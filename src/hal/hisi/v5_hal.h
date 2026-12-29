#pragma once

#include "../types.h"

struct AppConfig;
void v5_system_identify(void);
float v5_system_readtemp(void);
int v5_start(const struct AppConfig *config, int (*deliver)(char, hal_vidstream *));
const char *v5_start_failure(void);
unsigned v5_sensor_fps(void);
void v5_video_request_idr(void);
int v5_video_snapshot_grab(unsigned width, unsigned height, unsigned quality,
                           int gray, hal_jpegdata *jpeg);
int v5_stop(void);
int v5_raw_open(const char *path);
void v5_raw_capture(void);
int v5_audio_init(unsigned rate, int gain, int (*deliver)(hal_audframe *));
void v5_audio_deinit(void);
void *v5_audio_thread(void *unused);
