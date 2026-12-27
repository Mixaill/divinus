#ifdef DIVINUS_HISI_V5
#include "../../app_config.h"
#include "v5_settings.h"
#include <sys/vfs.h>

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

static bool number(const char *text, unsigned min, unsigned max, unsigned *out)
{
    if (!*text || text[strspn(text, "0123456789")]) return false;
    unsigned long n = strtoul(text, NULL, 10);
    if (n < min || n > max) return false;
    *out = n;
    return true;
}

enum field { BITRATE, GOP, MIRROR, FLIP, ACTION, FIELD_COUNT };
static const char *const names[] = {"bitrate", "gop", "mirror", "flip", "action"};
#define BIT_OF(field) (1u << (field))

/* A complete form prevents a partial update if a field is missing.
 * Accept only literal names, decimal digits and true/false. */
static bool parse_form(char *form, struct v5_settings *s, bool *save)
{
    unsigned seen = 0;
    while (form) {
        char *key = strsep(&form, "&");
        char *value = strchr(key, '=');
        if (!value) return false;
        *value++ = 0;
        unsigned i = 0;
        while (i < FIELD_COUNT && strcmp(key, names[i])) i++;
        if (i == FIELD_COUNT || (seen & BIT_OF(i))) return false;
        seen |= BIT_OF(i);
        switch (i) {
        case ACTION:
            *save = !strcmp(value, "save");
            if (!*save && strcmp(value, "apply")) return false;
            break;
        case BITRATE:
            if (!number(value, 32, 100000, &s->bitrate)) return false;
            break;
        case GOP:
            if (!number(value, 1, 65536, &s->gop)) return false;
            break;
        default:
            if (strcmp(value, "true") && strcmp(value, "false")) return false;
            if (i == MIRROR) s->mirror = !strcmp(value, "true");
            else s->flip = !strcmp(value, "true");
        }
    }
    return seen == BIT_OF(FIELD_COUNT) - 1;
}

/* Replace only the four scalars in the two known YAML sections. Preserve
 * comments, credentials, the whitelist and board-specific fields verbatim. */
static bool write_yaml(FILE *in, FILE *out, const struct v5_settings *s)
{
    char bitrate[16], gop[16];
    snprintf(bitrate, sizeof(bitrate), "%u", s->bitrate);
    snprintf(gop, sizeof(gop), "%u", s->gop);
    const char *values[] = {bitrate, gop, s->mirror ? "true" : "false",
                           s->flip ? "true" : "false"};
    char *line = NULL;
    size_t cap = 0;
    unsigned seen = 0;
    enum { OTHER, MP4, ISP } section = OTHER;
    bool ok = false;
    size_t indent = 2;
    bool newline = true;
    for (;;) {
        ssize_t length = getline(&line, &cap, in);
        /* gop defaults to fps in app_config_parse and can be absent. */
        bool boundary = length < 0 || !strchr(" \t#;\r\n", line[0]);
        if (boundary && section == MP4 && !(seen & BIT_OF(GOP))) {
            if (fprintf(out, "%s%*sgop: %s\n", newline ? "" : "\n", (int)indent, "", gop) < 0)
                goto done;
            seen |= BIT_OF(GOP);
        }
        if (length < 0) break;
        newline = line[length - 1] == '\n';
        char *key = line + strspn(line, " \t");
        if (boundary) {
            section = !strncasecmp(key, "mp4:", 4) ? MP4 :
                      !strncasecmp(key, "isp:", 4) ? ISP : OTHER;
        }
        unsigned i;
        for (i = 0; i < ACTION; i++) {
            if (section != (i < MIRROR ? MP4 : ISP)) continue;
            size_t n = strlen(names[i]);
            if (strncasecmp(key, names[i], n)) continue;
            char *value = key + n;
            value += strspn(value, " \t");
            if (*value != ':') continue;
            if (seen & BIT_OF(i)) goto done;
            seen |= BIT_OF(i);
            if (i == BITRATE) indent = key - line;
            value++;
            value += strspn(value, " \t");
            const char *end = value + strcspn(value, " \t;#\r\n");
            if (fprintf(out, "%.*s%s%s", (int)(value - line), line, values[i], end) < 0)
                goto done;
            break;
        }
        if (i == ACTION && fputs(line, out) == EOF) goto done;
    }
    ok = feof(in) && !ferror(in) && seen == BIT_OF(ACTION) - 1;
done:
    free(line);
    return ok;
}

static bool prepare_yaml(char *tmp, const struct v5_settings *s)
{
    FILE *in = fopen(app_config_path, "r");
    if (!in) return false;
    sprintf(tmp, "%s.XXXXXX", app_config_path);
    int fd = mkstemp(tmp);
    FILE *out = fd < 0 ? NULL : fdopen(fd, "w");
    bool ok = out && write_yaml(in, out, s) && !fflush(out) && !fsync(fd);
    if (out) {
        if (fclose(out)) ok = false;
    } else if (fd >= 0) close(fd);
    fclose(in);
    if (!ok && fd >= 0) unlink(tmp);
    return ok;
}

enum v5_result v5_settings_write(char *form)
{
    struct v5_settings next = {0}, prev = current();
    bool save = false;
    char tmp[PATH_MAX + 8];
    if (!parse_form(form, &next, &save)) return V5_INVALID;
    if (save && !prepare_yaml(tmp, &next)) return V5_IO_ERROR;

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
#endif
