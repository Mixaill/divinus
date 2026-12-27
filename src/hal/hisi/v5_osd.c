#ifdef DIVINUS_HISI_V5
#include "v5_osd.h"
#include "../../app_config.h"
#include "../tools.h"
#include <ctype.h>
#include <math.h>

static osd saved[V5_OSD_COUNT];
static bool have_saved[V5_OSD_COUNT];

static bool equal(const osd *a, const osd *b)
{
    return !strcmp(a->img, b->img) && !strcmp(a->text, b->text) && !strcmp(a->font, b->font) &&
        a->posx == b->posx && a->posy == b->posy && a->size == b->size &&
        a->color == b->color && a->outl == b->outl && a->opal == b->opal &&
        a->thick == b->thick;
}

/* ARGB1555 to RGB. Replicate high bits for an exact 5 -> 8 -> 5 round trip. */
static unsigned rgb(unsigned value)
{
    unsigned v = ((value & 0x7c00) << 9) | ((value & 0x3e0) << 6) | ((value & 31) << 3);
    return v | ((v >> 5) & 0x070707);
}

static void escape(char *out, const char *src)
{
    for (; *src; ++src) {
        if (*src == '"' || *src == '\\') *out++ = '\\';
        *out++ = (unsigned char)*src < 32 ? ' ' : *src;
    }
    *out = 0;
}

int v5_osd_status(unsigned id, char *out, size_t size)
{
    if (id >= V5_OSD_COUNT) return -1;
    osd o = region_current(id);
    char text[sizeof(o.text) * 2], font[sizeof(o.font) * 2], img[sizeof(o.img) * 2];
    escape(text, o.text);
    escape(font, o.font);
    escape(img, o.img);
    return snprintf(out, size,
        "\"id\":%u,\"text\":\"%s\",\"font\":\"%s\",\"img\":\"%s\","
        "\"pos\":[%d,%d],\"posx\":%d,\"posy\":%d,\"size\":%.1f,\"opal\":%d,"
        "\"color\":\"#%06x\",\"outl\":\"#%06x\",\"thick\":%.1f,\"saved\":%s",
        id, text, font, img, o.posx, o.posy, o.posx, o.posy, o.size, o.opal,
        rgb(o.color), rgb(o.outl), o.thick, !have_saved[id] || equal(&o, &saved[id]) ? "true" : "false");
}

static bool decode(const char *src, char *out, size_t size)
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

static bool parse_color(const char *str, int *out)
{
    char color[8];
    if (!decode(str, color, sizeof(color)) || color[0] != '#' ||
        strspn(color + 1, "0123456789abcdefABCDEF") != 6) return false;
    *out = color_parse(color);
    return true;
}

static bool decimal(const char *str, double min, double max, double *out)
{
    if (!*str || str[strspn(str, "0123456789.")]) return false;
    char *end;
    double val = strtod(str, &end);
    if (*end || !isfinite(val) || val < min || val > max) return false;
    *out = round(val * 10) / 10;
    return true;
}

/* Keep uploads beside the configuration. The client never supplies a path.
 * Until a successful Save, the previous file is still required on restart. */
static int prefix(unsigned id, char *path, size_t size)
{
    const char *dir = strrchr(app_config_path, '/');
    if (!dir || strcspn(app_config_path, " \t\r\n#;\"") < (size_t)(dir - app_config_path))
        return -1;
    return snprintf(path, size, "%.*s/.osd%u-", (int)(dir - app_config_path), app_config_path, id);
}

static void discard(unsigned id, const char *path)
{
    if (!*path) return;
    char base[sizeof(saved[0].img)];
    int len = prefix(id, base, sizeof(base));
    if (len < 0 || (size_t)len + 10 != strlen(path) || strncmp(path, base, len)) return;
    for (int i = 0; i < 6; i++)
        if (!isalnum((unsigned char)path[len + i])) return;
    if (strcmp(path + len + 6, ".png") && strcmp(path + len + 6, ".bmp")) return;
    unlink(path);
}

void v5_osd_cleanup(void)
{
    for (unsigned i = 0; i < V5_OSD_COUNT; ++i) {
        if (!have_saved[i]) continue;
        osd current = region_current(i);
        if (strcmp(current.img, saved[i].img)) discard(i, current.img);
    }
}

static enum v5_result upload(unsigned id, osd *next, const char *image, size_t length)
{
    bool png = length >= 8 && !memcmp(image, "\211PNG\r\n\032\n", 8);
    if (!png && (length < 2 || memcmp(image, "BM", 2))) return V5_INVALID;
    int len = prefix(id, next->img, sizeof(next->img));
    if (len < 0 || (size_t)len + 10 >= sizeof(next->img)) return V5_IO_ERROR;
    strcpy(next->img + len, png ? "XXXXXX.png" : "XXXXXX.bmp");
    int fd = mkstemps(next->img, 4);
    if (fd < 0) return V5_IO_ERROR;
    bool ok = write(fd, image, length) == (ssize_t)length && !fsync(fd);
    if (close(fd) || !ok) {
        unlink(next->img);
        return V5_IO_ERROR;
    }
    return V5_OK;
}

enum v5_result v5_osd_write(unsigned id, char *form, const char *image, size_t length)
{
    if (id >= V5_OSD_COUNT) return V5_INVALID;
    osd prev = region_current(id), next = prev;
    struct v5_field fields[] = {
        {"osd","text"}, {"osd","font"}, {"osd","posx"}, {"osd","posy"},
        {"osd","size"}, {"osd","opal"}, {"osd","color"}, {"osd","outl"}, {"osd","thick"},
        {"osd","img"}
    };
    enum { COUNT = sizeof(fields) / sizeof(fields[0]) };
    bool save = false, keep = !strncmp(form, "image=keep&", 11);
    if (keep) form += 11;
    unsigned x, y, opacity;
    if (!v5_parse_form(form, fields, COUNT - 1, &save) ||
        !decode(fields[0].value, next.text, sizeof(next.text)) ||
        strpbrk(next.text, "\"#;") || (*next.text && next.text[strlen(next.text)-1] == ' ') ||
        !decode(fields[1].value, next.font, sizeof(next.font)) || !*next.font ||
        next.font[strspn(next.font, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")] ||
        !v5_number(fields[2].value, 0, app_config.mp4_width - 2, &x) ||
        !v5_number(fields[3].value, 0, app_config.mp4_height - 2, &y) ||
        !decimal(fields[4].value, 8, 160, &next.size) ||
        !v5_number(fields[5].value, 0, 255, &opacity) ||
        !parse_color(fields[6].value, &next.color) || !parse_color(fields[7].value, &next.outl) ||
        !decimal(fields[8].value, 0, 8, &next.thick)) return V5_INVALID;
    next.posx = x & ~1u;
    next.posy = y & ~1u;
    next.opal = opacity;
    if ((keep && (image || !*prev.img)) || ((keep || image) && *next.text)) return V5_INVALID;
    if (!keep) next.img[0] = 0;
    if (image) {
        enum v5_result rc = upload(id, &next, image, length);
        if (rc != V5_OK) return rc;
    }

    char tmp[PATH_MAX + 8];
    if (save) {
        char keys[COUNT][24], text[sizeof(next.text) + 2], values[COUNT][16];
        snprintf(text, sizeof(text), "\"%s\"", next.text);
        snprintf(values[2], 16, "%d", next.posx);
        snprintf(values[3], 16, "%d", next.posy);
        snprintf(values[4], 16, "%.1f", next.size);
        snprintf(values[5], 16, "%d", next.opal);
        snprintf(values[6], 16, "%d", next.color);
        snprintf(values[7], 16, "%d", next.outl);
        snprintf(values[8], 16, "%.1f", next.thick);
        for (unsigned i = 0; i < COUNT; i++) {
            snprintf(keys[i], sizeof(keys[i]), "reg%u_%s", id, fields[i].key);
            fields[i].key = keys[i];
            fields[i].value = i == 0 ? text : i == 1 ? next.font : values[i];
        }
        fields[COUNT - 1].value = *next.img ? next.img : "\"\"";
        if (!v5_prepare_yaml(tmp, fields, COUNT)) {
            if (image) unlink(next.img);
            return V5_IO_ERROR;
        }
    }
    int rc = region_replace(id, &next);
    if (rc) {
        if (save) unlink(tmp);
        if (image) unlink(next.img);
        return rc == -2 ? V5_ROLLBACK_ERROR : V5_DRIVER_ERROR;
    }
    if (save && rename(tmp, app_config_path)) {
        unlink(tmp);
        rc = region_replace(id, &prev);
        if (image && !rc) unlink(next.img);
        return rc ? V5_ROLLBACK_ERROR : V5_IO_ERROR;
    }
    if (!have_saved[id]) saved[id] = prev;
    if (strcmp(prev.img, next.img) && strcmp(prev.img, saved[id].img)) discard(id, prev.img);
    if (save) {
        if (strcmp(saved[id].img, next.img)) discard(id, saved[id].img);
        saved[id] = next;
    }
    have_saved[id] = true;
    return V5_OK;
}
#endif
