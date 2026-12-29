#pragma once

#include <stdbool.h>
#include <stddef.h>

struct v5_settings {
    unsigned bitrate, gop;
    bool mirror, flip;
};

enum v5_result {
    V5_OK, V5_INVALID, V5_IO_ERROR, V5_DRIVER_ERROR, V5_ROLLBACK_ERROR, V5_BUSY
};

enum v5_result v5_update_video(const struct v5_settings *next);
enum v5_result v5_settings_write(char *form);
bool v5_settings_saved(void);
bool v5_settings_volatile(void);

/* Section and key are supplied by the backend. Values come from a complete
 * form and must be validated by the caller before staging a YAML update. */
struct v5_field {
    const char *section, *key, *value;
};

bool v5_parse_form(char *form, struct v5_field *fields, unsigned count, bool *save);
bool v5_decode(const char *src, char *out, size_t size);
bool v5_number(const char *text, unsigned min, unsigned max, unsigned *out);
bool v5_prepare_yaml(char *tmp, const struct v5_field *fields, unsigned count);

/* A profile trial and its rollback form are one atomic YAML change. */
#define V5_BACKUP_SIZE 512
int v5_read_backup(char form[V5_BACKUP_SIZE]);
enum v5_result v5_save_profile(const struct v5_field *fields, unsigned count, const char *backup);
enum v5_result v5_save_options(const struct v5_field *fields, unsigned count);

enum v5_result v5_update_flicker(int hz);
int v5_isp_status(char *out, size_t size);
enum v5_result v5_isp_write(char *form);
