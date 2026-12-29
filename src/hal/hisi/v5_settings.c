#ifdef DIVINUS_HISI_V5
#include "../../app_config.h"
#include "v5_settings.h"
#include <sys/vfs.h>
#include <ctype.h>

/* All requests run on the single HTTP thread. Keep the saved snapshot
 * independent of temporary Apply operations, including across page reloads. */
static struct v5_settings saved;
static bool have_saved;

static struct v5_settings current(void)
{
    return (struct v5_settings){app_config.mp4_bitrate, app_config.mp4_gop,
                                app_config.mirror, app_config.flip};
}

bool v5_settings_saved(void)
{
    return !have_saved || (saved.bitrate == app_config.mp4_bitrate &&
        saved.gop == app_config.mp4_gop && saved.mirror == app_config.mirror &&
        saved.flip == app_config.flip);
}

bool v5_settings_volatile(void)
{
    struct statfs fs;
    return !statfs(app_config_path, &fs) &&
           (fs.f_type == 0x01021994 /* tmpfs */ || fs.f_type == 0x858458f6 /* ramfs */);
}

bool v5_decode(const char *src, char *out, size_t size)
{
    while (*src) {
        unsigned char c = *src++;
        if (c == '+') c = ' ';
        else if (c == '%') {
            if (!isxdigit((unsigned char)src[0]) || !isxdigit((unsigned char)src[1])) return false;
            char byte[3] = {src[0], src[1], 0};
            c = strtoul(byte, NULL, 16);
            src += 2;
        }
        if (c < 32 || c == 127 || size <= 1) return false;
        --size;
        *out++ = c;
    }
    *out = 0;
    return true;
}

bool v5_number(const char *text, unsigned min, unsigned max, unsigned *out)
{
    if (!*text || (text[0] == '0' && text[1]) || text[strspn(text, "0123456789")]) return false;
    unsigned long n = strtoul(text, NULL, 10);
    if (n < min || n > max) return false;
    *out = n;
    return true;
}

bool v5_parse_form(char *form, struct v5_field *fields, unsigned count, bool *save)
{
    bool action = false;
    unsigned seen = 0;
    while (form) {
        char *key = strsep(&form, "&");
        char *value = strchr(key, '=');
        if (!value || (!value[1] && strncmp(key, "text=", 5))) return false;
        *value++ = 0;
        if (!strcmp(key, "action")) {
            if (action) return false;
            action = true;
            *save = !strcmp(value, "save");
            if (!*save && strcmp(value, "apply")) return false;
        } else {
            unsigned i = 0;
            while (i < count && strcmp(key, fields[i].key)) i++;
            if (i == count || fields[i].value) return false;
            fields[i].value = value;
            seen++;
        }
    }
    return action && seen == count;
}

/* Change only the selected scalars. Keep comments, credentials, the
 * whitelist and unrelated sections intact, even across separate saves. */
static bool write_yaml(FILE *in, FILE *out, const struct v5_field *fields, unsigned count, bool insert)
{
    char *line = NULL;
    size_t cap = 0;
    unsigned seen = 0;
    const char *section = "";
    bool ok = false, newline = true;
    size_t indent = 2;
    if (count > 31) return false;
    for (;;) {
        ssize_t length = getline(&line, &cap, in);
        bool boundary = length < 0 || !strchr(" \t#;\r\n", line[0]);
        /* A startup form can introduce optional settings, including a new
         * section. Preserve the stricter checks for live driver updates. */
        if (boundary && *section) {
            for (unsigned i = 0; i < count; ++i) {
                if (strcmp(fields[i].section, section) || (seen & (1u << i))) continue;
                if (!insert && strcmp(section, "osd") &&
                    (strcmp(section, "mp4") || strcmp(fields[i].key, "gop")) &&
                    (strcmp(section, "isp") || strcmp(fields[i].key, "antiflicker"))) continue;
                if (fprintf(out, "%s%*s%s: %s\n", newline ? "" : "\n", (int)indent, "",
                            fields[i].key, fields[i].value) < 0) goto done;
                newline = true;
                seen |= 1u << i;
            }
        }
        if (length < 0) break;
        newline = line[length - 1] == '\n';
        char *key = line + strspn(line, " \t");
        if (boundary) {
            section = "";
            indent = 2;
            for (unsigned i = 0; i < count; ++i) {
                size_t n = strlen(fields[i].section);
                if (!strncasecmp(key, fields[i].section, n) && key[n] == ':') {
                    section = fields[i].section;
                    break;
                }
            }
        }
        unsigned i;
        for (i = 0; i < count; i++) {
            if (strcmp(section, fields[i].section) || boundary) continue;
            size_t n = strlen(fields[i].key);
            if (strncasecmp(key, fields[i].key, n)) continue;
            char *value = key + n;
            value += strspn(value, " \t");
            if (*value != ':') continue;
            if (seen & (1u << i)) goto done;
            seen |= 1u << i;
            indent = key - line;
            value++;
            value += strspn(value, " \t");
            const char *end = value + strcspn(value, " \t;#\r\n");
            if ((!strcmp(section, "osd") && strstr(fields[i].key, "_text")) ||
                !strcmp(fields[i].key, "time_format")) {
                end = value + strcspn(value, ";#\r\n");
                while (end > value && (end[-1] == ' ' || end[-1] == '\t')) --end;
            }
            if (fprintf(out, "%.*s%s%s", (int)(value - line), line, fields[i].value, end) < 0)
                goto done;
            break;
        }
        if (i == count && fputs(line, out) == EOF) goto done;
    }
    for (unsigned i = 0; insert && i < count; ++i) {
        if (seen & (1u << i)) continue;
        if (fprintf(out, "%s%s:\n", newline ? "" : "\n", fields[i].section) < 0) goto done;
        newline = true;
        for (unsigned j = i; j < count; ++j) {
            if (strcmp(fields[j].section, fields[i].section)) continue;
            if (fprintf(out, "  %s: %s\n", fields[j].key, fields[j].value) < 0) goto done;
            seen |= 1u << j;
        }
    }
    ok = feof(in) && !ferror(in) && seen == (1u << count) - 1;
done:
    free(line);
    return ok;
}

/* Only Media owns this first line. Other editors copy it verbatim, so
 * later password and service changes survive both confirmation and undo. */
#define BACKUP "# Divinus-V5-Media-v1 "
static int read_backup(FILE *in, char *form)
{
    char line[sizeof(BACKUP) + V5_BACKUP_SIZE];
    if (!fgets(line, sizeof(line), in)) return -1;
    if (strncmp(line, BACKUP, sizeof(BACKUP) - 1))
        return fseek(in, 0, SEEK_SET) ? -1 : 0;
    char *start = line + sizeof(BACKUP) - 1;
    char *end = strchr(start, '\n');
    if (!end || end == start || end - start >= V5_BACKUP_SIZE) return -1;
    *end = 0;
    strcpy(form, start);
    return 1;
}

int v5_read_backup(char form[V5_BACKUP_SIZE])
{
    if (!*app_config_path) return 0;
    FILE *in = fopen(app_config_path, "r");
    if (!in) return -1;
    int result = read_backup(in, form);
    fclose(in);
    return result;
}

static bool prepare(char *tmp, const struct v5_field *fields, unsigned count, bool insert,
                    const char *backup)
{
    FILE *in = fopen(app_config_path, "r");
    if (!in) return false;
    sprintf(tmp, "%s.XXXXXX", app_config_path);
    int fd = mkstemp(tmp);
    FILE *out = fd < 0 ? NULL : fdopen(fd, "w");
    char previous[V5_BACKUP_SIZE];
    bool ok = out && (!backup || (read_backup(in, previous) >= 0 &&
              (!*backup || fprintf(out, BACKUP "%s\n", backup) > 0))) &&
              write_yaml(in, out, fields, count, insert) && !fflush(out) && !fsync(fd);
    if (out) {
        if (fclose(out)) ok = false;
    } else if (fd >= 0) close(fd);
    fclose(in);
    if (!ok && fd >= 0) unlink(tmp);
    return ok;
}

bool v5_prepare_yaml(char *tmp, const struct v5_field *fields, unsigned count)
{
    return prepare(tmp, fields, count, false, NULL);
}

enum v5_result v5_save_options(const struct v5_field *fields, unsigned count)
{
    return v5_save_profile(fields, count, NULL);
}

enum v5_result v5_save_profile(const struct v5_field *fields, unsigned count, const char *backup)
{
    char tmp[PATH_MAX + 8];
    if (!prepare(tmp, fields, count, true, backup)) return V5_IO_ERROR;
    if (!rename(tmp, app_config_path)) return V5_OK;
    unlink(tmp);
    return V5_IO_ERROR;
}

enum v5_result v5_settings_write(char *form)
{
    struct v5_settings next = {0}, prev = current();
    bool save = false;
    char tmp[PATH_MAX + 8];
    struct v5_field fields[] = {
        {"mp4", "bitrate", NULL}, {"mp4", "gop", NULL},
        {"isp", "mirror", NULL}, {"isp", "flip", NULL}
    };
    if (!v5_parse_form(form, fields, 4, &save) ||
        !v5_number(fields[0].value, 32, 100000, &next.bitrate) ||
        (app_config.mp4_mode == HAL_VIDMODE_QP && next.bitrate != prev.bitrate) ||
        !v5_number(fields[1].value, 1, 65536, &next.gop)) return V5_INVALID;
    for (unsigned i = 2; i < 4; ++i)
        if (strcmp(fields[i].value, "true") && strcmp(fields[i].value, "false")) return V5_INVALID;
    next.mirror = !strcmp(fields[2].value, "true");
    next.flip = !strcmp(fields[3].value, "true");
    if (save && !v5_prepare_yaml(tmp, fields, 4)) return V5_IO_ERROR;

    enum v5_result rc = v5_update_video(&next);
    if (rc != V5_OK) {
        if (save) unlink(tmp);
        return rc;
    }
    if (save && rename(tmp, app_config_path)) {
        unlink(tmp);
        return v5_update_video(&prev) == V5_OK ? V5_IO_ERROR : V5_ROLLBACK_ERROR;
    }
    if (save || !have_saved) saved = save ? next : prev;
    have_saved = true;
    app_config.mp4_bitrate = next.bitrate;
    app_config.mp4_gop = next.gop;
    app_config.mirror = next.mirror;
    app_config.flip = next.flip;
    return V5_OK;
}

static int saved_hz = -1;

int v5_isp_status(char *out, size_t size)
{
    return snprintf(out, size,
        "\"mirror\":%s,\"flip\":%s,\"antiflicker\":%d,\"saved\":%s",
        app_config.mirror ? "true" : "false", app_config.flip ? "true" : "false",
        app_config.antiflicker, saved_hz < 0 || saved_hz == app_config.antiflicker ?
        "true" : "false");
}

enum v5_result v5_isp_write(char *form)
{
    struct v5_field field = {"isp", "antiflicker", NULL};
    bool save = false;
    char tmp[PATH_MAX + 8];
    unsigned hz;
    if (!v5_parse_form(form, &field, 1, &save) || !v5_number(field.value, 0, 60, &hz) ||
        (hz && hz != 50 && hz != 60)) return V5_INVALID;

    if (save && !v5_prepare_yaml(tmp, &field, 1)) return V5_IO_ERROR;
    int prev = app_config.antiflicker;
    enum v5_result rc = v5_update_flicker(hz);
    if (rc != V5_OK) {
        if (save) unlink(tmp);
        return rc;
    }
    if (save && rename(tmp, app_config_path)) {
        unlink(tmp);
        return v5_update_flicker(prev) == V5_OK ? V5_IO_ERROR : V5_ROLLBACK_ERROR;
    }
    if (save || saved_hz < 0) saved_hz = save ? (int)hz : prev;
    app_config.antiflicker = hz;
    return V5_OK;
}
#endif
