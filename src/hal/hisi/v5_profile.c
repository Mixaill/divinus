#ifdef DIVINUS_HISI_V5
#include "../../app_config.h"
#include "v5_hal.h"
#include "../../lib/shine/layer3.h"
#include "v5_profile.h"
#include "v5_sensor.h"
#include "v5_services.h"
#include <stdatomic.h>

/* Configuration for the next process. Never change the live dimensions,
 * buffer sizes, clock rates or codec underneath a producer or muxer. */
enum {
    CODEC, PROFILE, MODE, WIDTH, HEIGHT, FPS,
    JPEG, JW, JH, JQ,
    MJPEG, MW, MH, MFPS, MMODE, MRATE, MQ,
    AUDIO, RATE, GAIN, BITRATE,
    SENSOR, SENSOR_RATE, COUNT
};
struct option {
    const char *section, *name, *key;
    int min, max;
    const char *const *choices;
};
static const char *const codecs[] = {"H264","H265"};
static const char *const profiles[] = {"BP","MP","HP"};
static const char *const modes[] = {"CBR","VBR","QP","ABR","AVBR"};
static const char *const boolean[] = {"false","true"};
static const struct option options[] = {
    {"mp4","codec","codec",0,1,codecs},
    {"mp4","profile","profile",0,2,profiles},
    {"mp4","mode","mode",0,4,modes},
    {"mp4","width","width",256,3840,NULL},
    {"mp4","height","height",144,2160,NULL},
    {"mp4","fps","fps",1,60,NULL},
    {"jpeg","snapshot","enable",0,1,boolean},
    {"jpeg","jw","width",160,3840,NULL},
    {"jpeg","jh","height",120,2160,NULL},
    {"jpeg","jq","qfactor",1,99,NULL},
    {"mjpeg","preview","enable",0,1,boolean},
    {"mjpeg","mw","width",256,3840,NULL},
    {"mjpeg","mh","height",144,2160,NULL},
    {"mjpeg","mfps","fps",1,30,NULL},
    {"mjpeg","mmode","mode",0,2,modes},
    {"mjpeg","mrate","bitrate",32,100000,NULL},
    {"mjpeg","mq","qfactor",1,99,NULL},
    {"audio","audio","enable",0,1,boolean},
    {"audio","rate","srate",8000,48000,NULL},
    {"audio","gain","gain",-60,30,NULL},
    {"audio","bitrate","bitrate",32,320,NULL},
    {"system","sensor_mode","sensor_mode",0,V5_MODE_COUNT-1,v5_mode_names},
    {"system","sensor_rate","sensor_fps",1,60,NULL}
};
_Static_assert(sizeof(options) / sizeof(*options) == COUNT, "incomplete startup form");
static int active[COUNT], saved[COUNT];
static bool initialized;
static atomic_bool ready;
static const char *recovery = "";

static bool parse(const struct option *o, const char *value, int *out)
{
    if (o->choices) {
        for (int i = 0; i <= o->max; ++i)
            if (!strcmp(o->choices[i], value)) {
                *out = i;
                return true;
            }
        return false;
    }
    bool negative = value[0] == '-';
    unsigned n;
    if (negative && o->min >= 0) return false;
    if (!v5_number(value + negative, negative ? 1 : 0, negative ? -o->min : o->max, &n))
        return false;
    *out = negative ? -(int)n : (int)n;
    return *out >= o->min && *out <= o->max;
}

static bool init(void)
{
    if (initialized) return true;
    int mode = v5_sensor_mode();
    if (mode < 0) return false;
    const v5_profile *p = &v5_modes[mode];
    const struct AppConfig *c = &app_config;
    int values[] = {
        c->mp4_codecH265, c->mp4_profile, c->mp4_mode, c->mp4_width, c->mp4_height, c->mp4_fps,
        c->jpeg_enable, c->jpeg_width ?: p->width, c->jpeg_height ?: p->height, c->jpeg_qfactor ?: 90,
        c->mjpeg_enable, c->mjpeg_width, c->mjpeg_height, c->mjpeg_fps, c->mjpeg_mode,
        c->mjpeg_bitrate, c->mjpeg_qfactor,
        c->audio_enable, c->audio_srate ?: 8000, c->audio_gain, c->audio_srate ? c->audio_bitrate : 32,
        mode, v5_sensor_fps()
    };
    _Static_assert(sizeof(values) == sizeof(saved), "startup values");
    /* app_config_parse skips the details of disabled outputs. Read their
     * saved options too so re-enabling one does not reset its settings. */
    if (!values[JPEG] || !values[MJPEG] || !values[AUDIO]) {
        FILE *f = fopen(app_config_path, "r");
        struct IniConfig ini = {0};
        if (open_config(&ini, &f)) {
            if (!find_sections(&ini)) {
                for (unsigned i = JW; i < SENSOR; ++i) {
                    if (i == MJPEG || i == AUDIO ||
                        values[i < MJPEG ? JPEG : i < AUDIO ? MJPEG : AUDIO]) continue;
                    char buf[32];
                    int v;
                    const struct option *o = &options[i];
                    if (!parse_param_value_n(&ini, o->section, o->key, buf, sizeof(buf)) &&
                        parse(o, buf, &v)) values[i] = v;
                }
            }
            free(ini.str);
        }
    }
    if (!values[AUDIO] && shine_check_config(values[RATE], values[BITRATE]) < 0)
        values[BITRATE] = 32;
    memcpy(active, values, sizeof(active));
    memcpy(saved, values, sizeof(saved));
    initialized = true;
    return true;
}

bool v5_jpeg_configured(void)
{
    if (!init()) return false;
    return saved[JPEG];
}

static bool audio_available(void)
{
    return app_config.audio_enable ||
        (!access("/usr/lib/libss_mpi_audio.so", R_OK) && !access("/dev/acodec", R_OK | W_OK));
}

int v5_profile_status(char *out, size_t size)
{
    if (!init()) return -1;
    size_t used = 0;
    for (unsigned i = 0; i < COUNT; ++i) {
        const struct option *o = &options[i];
        int n = o->choices ?
            snprintf(out + used, size - used, "\"%s\":\"%s\",", o->name, o->choices[saved[i]]) :
            snprintf(out + used, size - used, "\"%s\":%d,", o->name, saved[i]);
        if (n < 0 || (size_t)n >= size - used) return -1;
        used += n;
    }
    int n = snprintf(out + used, size - used,
        "\"saved\":true,\"pending\":%s,\"sensor_fps\":%u,\"active_sensor_mode\":\"%s\",\"audio_available\":%s,\"recovery\":\"%s\"",
        memcmp(active, saved, sizeof(active)) ? "true" : "false", v5_sensor_fps(),
        v5_mode_names[active[SENSOR]], audio_available() ? "true" : "false", recovery);
    return n < 0 ? -1 : (int)used + n;
}

static bool decode(char *form, struct v5_field *fields, int *next, unsigned count)
{
    bool save = false;
    for (unsigned i = 0; i < count; ++i)
        fields[i] = (struct v5_field){options[i].section, options[i].name, NULL};
    if (!v5_parse_form(form, fields, count, &save) || !save) return false;
    for (unsigned i = 0; i < count; ++i) {
        if (!parse(&options[i], fields[i].value, &next[i])) return false;
        fields[i].key = options[i].key;
    }
    return true;
}

/* Store only validated Media scalars, never paths, credentials or other YAML.
 * A second Save before Restart must still roll back to the running profile. */
static bool encode_active(char *form)
{
    strcpy(form, "action=save");
    size_t used = strlen(form);
    for (unsigned i = 0; i < COUNT; ++i) {
        const struct option *o = &options[i];
        if (active[i] < o->min || active[i] > o->max) return false;
        int n = o->choices ?
            snprintf(form + used, V5_BACKUP_SIZE - used, "&%s=%s", o->name, o->choices[active[i]]) :
            snprintf(form + used, V5_BACKUP_SIZE - used, "&%s=%d", o->name, active[i]);
        if (n < 0 || (size_t)n >= V5_BACKUP_SIZE - used) return false;
        used += n;
    }
    return true;
}

bool v5_profile_restore(void)
{
    char form[V5_BACKUP_SIZE];
    struct v5_field fields[COUNT];
    int previous[COUNT];
    if (v5_read_backup(form) != 1) return false;
    /* Consume the marker before exec. Even a broken fallback cannot loop. */
    if (!decode(form, fields, previous, COUNT) || v5_save_profile(fields, COUNT, "") != V5_OK) {
        HAL_DANGER("v5", "Cannot restore saved Media settings\n");
        return false;
    }
    return true;
}

bool v5_profile_confirm(void)
{
    char form[V5_BACKUP_SIZE];
    int pending = v5_read_backup(form);
    if (pending < 0 || (pending && v5_save_profile(NULL, 0, "") != V5_OK)) return false;
    const char *why = getenv("DIVINUS_RECOVERED");
    if (why) {
        if (!strcmp(why, "object")) recovery = "object";
        else if (!strcmp(why, "frames")) recovery = "frames";
        else if (!strcmp(why, "config")) recovery = "config";
        else recovery = "pipeline";
        unsetenv("DIVINUS_RECOVERED");
    }
    atomic_store(&ready, true);
    return true;
}

bool v5_profile_ready(void)
{
    return atomic_load(&ready);
}

enum v5_result v5_profile_write(char *form)
{
    if (!init()) return V5_INVALID;
    /* An older UI can still save the existing stream fields. Never take
     * half a sensor selection or change a pending mode through that UI. */
    unsigned count = strstr(form, "sensor_mode=") || strstr(form, "sensor_rate=") ? COUNT : SENSOR;
    struct v5_field fields[COUNT];
    int next[COUNT];
    memcpy(next, saved, sizeof(next));
    if (!decode(form, fields, next, count)) return V5_INVALID;
    int fps = next[SENSOR_RATE];
    const v5_profile *p = v5_readout(next[SENSOR], fps);
    if (!p || next[FPS] > fps || !v5_fits(p, next[WIDTH], next[HEIGHT]) ||
        (next[MJPEG] && (next[MFPS] > fps || !v5_fits(p, next[MW], next[MH]))) ||
        (next[JPEG] && !v5_fits(p, next[JW], next[JH])) ||
        (app_config.http_post_enable && !v5_fits(p, app_config.http_post_width, app_config.http_post_height)) ||
        ((next[WIDTH] | next[HEIGHT] | next[MW] | next[MH]) & 1) ||
        (!next[JPEG] && (app_config.http_post_enable || v5_onvif_configured())) ||
        (next[AUDIO] && !audio_available()) ||
        shine_check_config(next[RATE], next[BITRATE]) < 0 ||
        (next[RATE] != 8000 && next[RATE] != 16000 && next[RATE] != 24000 &&
         next[RATE] != 32000 && next[RATE] != 48000)) return V5_INVALID;

    char backup[V5_BACKUP_SIZE] = "";
    if (memcmp(active, next, sizeof(active)) && !encode_active(backup)) return V5_INVALID;
    enum v5_result rc = v5_save_profile(fields, count, backup);
    if (rc == V5_OK) {
        recovery = "";
        memcpy(saved, next, sizeof(saved));
    }
    return rc;
}
#endif
