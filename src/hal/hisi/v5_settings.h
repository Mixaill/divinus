#pragma once

#include <stdbool.h>

struct v5_settings {
    unsigned bitrate, gop;
    bool mirror, flip;
};

enum v5_result {
    V5_OK, V5_INVALID, V5_IO_ERROR, V5_DRIVER_ERROR, V5_ROLLBACK_ERROR
};

enum v5_result v5_update_video(const struct v5_settings *next);
enum v5_result v5_settings_write(char *form);
bool v5_settings_saved(void);
bool v5_settings_volatile(void);
