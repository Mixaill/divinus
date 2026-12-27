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
    return !strcmp(a->text, b->text) && !strcmp(a->font, b->font) &&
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

enum v5_result v5_osd_write(unsigned id, char *form)
{
    if (id >= V5_OSD_COUNT) return V5_INVALID;
    osd prev = region_current(id), next = prev;
    struct v5_field fields[] = {
        {"osd","text"}, {"osd","font"}, {"osd","posx"}, {"osd","posy"},
        {"osd","size"}, {"osd","opal"}, {"osd","color"}, {"osd","outl"}, {"osd","thick"}
    };
    enum { COUNT = sizeof(fields) / sizeof(fields[0]) };
    bool save = false;
    unsigned x, y, opacity;
    if (!v5_parse_form(form, fields, COUNT, &save) ||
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
        if (!v5_prepare_yaml(tmp, fields, COUNT)) return V5_IO_ERROR;
    }
    int rc = region_replace(id, &next);
    if (rc) {
        if (save) unlink(tmp);
        return rc == -2 ? V5_ROLLBACK_ERROR : V5_DRIVER_ERROR;
    }
    if (save && rename(tmp, app_config_path)) {
        unlink(tmp);
        return region_replace(id, &prev) ? V5_ROLLBACK_ERROR : V5_IO_ERROR;
    }
    if (save || !have_saved[id]) saved[id] = save ? next : prev;
    have_saved[id] = true;
    return V5_OK;
}
#endif
