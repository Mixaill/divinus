#ifdef DIVINUS_HISI_V5
#include "../../app_config.h"
#include "v5_services.h"
#include "v5_profile.h"
#include <arpa/inet.h>
#include <sys/socket.h>

static struct services {
    bool rtsp, onvif, mdns, rtsp_login, onvif_login;
    unsigned port;
    char codec[8];
} saved;
static bool initialized, pending;

static bool credentials(struct IniConfig *ini, const char *service)
{
    char user[32], pass[33];
    return !parse_param_value_n(ini, service, "auth_user", user, sizeof(user)) && *user &&
           !parse_param_value_n(ini, service, "auth_pass", pass, sizeof(pass)) && *pass;
}

static bool init(void)
{
    if (initialized) return true;
    FILE *f = fopen(app_config_path, "r");
    struct IniConfig ini = {0};
    if (!open_config(&ini, &f)) return false;
    if (!find_sections(&ini)) {
        saved = (struct services){
            .rtsp = app_config.rtsp_enable, .onvif = app_config.onvif_enable,
            .mdns = app_config.mdns_enable, .port = app_config.rtsp_port,
            .rtsp_login = credentials(&ini, "rtsp"), .onvif_login = credentials(&ini, "onvif")
        };
        strcpy(saved.codec, app_config.rtsp_audio_codec);
        initialized = true;
    }
    free(ini.str);
    return initialized;
}

bool v5_onvif_configured(void)
{
    return !init() || saved.onvif;
}

static const char *flag(bool value) { return value ? "true" : "false"; }

int v5_services_status(char *out, size_t size)
{
    if (!init()) return -1;
    return snprintf(out, size,
        "\"rtsp\":%s,\"port\":%u,\"audio_codec\":\"%s\",\"onvif\":%s,\"mdns\":%s,"
        "\"rtsp_login\":%s,\"onvif_login\":%s,\"saved\":true,\"pending\":%s",
        flag(saved.rtsp), saved.port, saved.codec, flag(saved.onvif), flag(saved.mdns),
        flag(saved.rtsp_login), flag(saved.onvif_login), flag(pending));
}

static bool boolean(const char *text, bool *out)
{
    *out = !strcmp(text, "true");
    return *out || !strcmp(text, "false");
}

/* A dash in both fields leaves the stored account untouched. Do not
 * accept YAML punctuation, expose passwords, or disable authentication. */
static bool account(struct v5_field *fields, unsigned *n, bool *configured,
                    const char *section, const char *user, const char *pass)
{
    const char *chars = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ._-";
    if (!strcmp(user, "-") && !strcmp(pass, "-")) return true;
    if (!strcmp(user, "-") || strlen(user) > 31 || user[strspn(user, chars)] ||
        strlen(pass) < 12 || strlen(pass) > (!strcmp(section, "rtsp") ? 32 : 31) ||
        pass[strspn(pass, chars)]) return false;
    fields[(*n)++] = (struct v5_field){section,"auth_user",user};
    fields[(*n)++] = (struct v5_field){section,"auth_pass",pass};
    *configured = true;
    return true;
}

static bool port_available(unsigned port)
{
    if (port == app_config.web_port) return false;
    if (app_config.rtsp_enable && port == (unsigned)app_config.rtsp_port) return true;
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(port)};
    int rc = bind(fd, (struct sockaddr *)&addr, sizeof(addr));
    close(fd);
    return !rc;
}

enum v5_result v5_services_write(char *form)
{
    if (!init()) return V5_IO_ERROR;
    struct services next = saved;
    struct v5_field input[] = {
        {NULL,"rtsp",NULL}, {NULL,"port",NULL}, {NULL,"audio_codec",NULL},
        {NULL,"onvif",NULL}, {NULL,"mdns",NULL}, {NULL,"rtsp_user",NULL},
        {NULL,"rtsp_pass",NULL}, {NULL,"onvif_user",NULL}, {NULL,"onvif_pass",NULL}
    };
    bool save = false;
    if (!v5_parse_form(form, input, sizeof(input) / sizeof(*input), &save) || !save ||
        !boolean(input[0].value, &next.rtsp) || !v5_number(input[1].value, 1, 65535, &next.port) ||
        !boolean(input[3].value, &next.onvif) || !boolean(input[4].value, &next.mdns) ||
        (next.rtsp && !port_available(next.port)) ||
        (next.onvif && (!next.rtsp || !v5_jpeg_configured()))) return V5_INVALID;
    const char *codec = input[2].value;
    if (strcmp(codec,"mp3") && strcmp(codec,"pcma") && strcmp(codec,"pcmu")) return V5_INVALID;
    strcpy(next.codec, codec);
    struct v5_field fields[11] = {
        {"rtsp","enable",input[0].value}, {"rtsp","port",input[1].value},
        {"rtsp","audio_codec",codec}, {"onvif","enable",input[3].value},
        {"mdns","enable",input[4].value}, {"rtsp","enable_auth","true"},
        {"onvif","enable_auth","true"}
    };
    unsigned n = 7;
    if (!account(fields, &n, &next.rtsp_login, "rtsp", input[5].value, input[6].value) ||
        !account(fields, &n, &next.onvif_login, "onvif", input[7].value, input[8].value) ||
        (next.rtsp && !next.rtsp_login) || (next.onvif && !next.onvif_login)) return V5_INVALID;
    enum v5_result rc = v5_save_options(fields, n);
    if (rc == V5_OK) {
        saved = next;
        pending = true;
    }
    return rc;
}
#endif
