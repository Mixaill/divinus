#include "check.h"
#include "app_config.h"
#include "hal/hisi/v5_settings.h"
#include <sys/stat.h>

char app_config_path[PATH_MAX] = "divinus.yaml";
struct AppConfig app_config = {.mp4_bitrate = 20000, .mp4_gop = 60};
static struct v5_settings active = {.bitrate = 20000, .gop = 60};
static bool fail_driver, fail_rename;
static unsigned calls;

int __real_rename(const char *from, const char *to);
int __wrap_rename(const char *from, const char *to)
{
    return fail_rename ? -1 : __real_rename(from, to);
}

enum v5_result v5_update_video(const struct v5_settings *s)
{
    calls++;
    if (fail_driver) return V5_DRIVER_ERROR;
    active = *s;
    return V5_OK;
}

static int frequency;
enum v5_result v5_update_flicker(int hz)
{
    if (fail_driver) return V5_DRIVER_ERROR;
    frequency = hz;
    return V5_OK;
}

static void fixture(const char *text)
{
    FILE *f = fopen(app_config_path, "w");
    if (!f) abort();
    CHECK(fputs(text, f) >= 0);
    CHECK(!fclose(f));
}

static void verify(const char *expected)
{
    char buf[1024] = {0};
    FILE *f = fopen(app_config_path, "r");
    if (!f) abort();
    CHECK(fread(buf, 1, sizeof(buf) - 1, f) == strlen(expected));
    CHECK(!fclose(f));
    CHECK(!strcmp(buf, expected));
}

#define POST(fields) v5_settings_write((char[]){fields})
#define APPLY "action=apply&mirror=true&flip=false&gop=45&bitrate=18000"
#define SAVE "action=save&flip=true&bitrate=19000&gop=50&mirror=false"
#define EXTRA "audio:\n  bitrate: 128\n# keep this line\nsystem:\n  web_whitelist:\n    - 192.0.2.1/32\n"
#define ISP "isp:\n  mirror: false\n  flip: false\n"
#define VIDEO "mp4:\n  gop: 60  # interval\n  bitrate: 20000\n"

int main(void)
{
    fixture(EXTRA ISP VIDEO);
    CHECK(v5_settings_saved());
    CHECK(POST("") == V5_INVALID);
    CHECK(POST("action=save") == V5_INVALID);
    CHECK(POST(SAVE "&fps=25") == V5_INVALID);
    CHECK(POST(SAVE "&gop=12") == V5_INVALID);
    CHECK(POST(APPLY "&") == V5_INVALID);
    CHECK(POST("action=apply&mirror=1&flip=false&gop=1&bitrate=32") == V5_INVALID);
    CHECK(POST("action=save&mirror=true&flip=true&gop=65537&bitrate=32") == V5_INVALID);
    CHECK(POST("action=save&mirror=true&flip=true&gop=1&bitrate=100001") == V5_INVALID);
    CHECK(POST("action=save&mirror=true&flip=true&gop=1&bitrate=32.1") == V5_INVALID);
    CHECK(POST("action=save&mirror=true&flip=true&gop=-1&bitrate=32") == V5_INVALID);
    CHECK(POST("action=save&mirror=true&flip=true&gop=1&bitrate=999999999999999999999") == V5_INVALID);
    CHECK(calls == 0);
    CHECK(POST(APPLY) == V5_OK);
    CHECK(!v5_settings_saved() && active.gop == 45 && active.mirror);
    verify(EXTRA ISP VIDEO);

    fail_driver = true;
    CHECK(POST(SAVE) == V5_DRIVER_ERROR);
    CHECK(app_config.mp4_gop == 45 && !v5_settings_saved());
    verify(EXTRA ISP VIDEO);
    fail_driver = false;
    fail_rename = true;
    CHECK(POST(SAVE) == V5_IO_ERROR);
    CHECK(calls == 4 && active.gop == 45 && app_config.mp4_bitrate == 18000);
    verify(EXTRA ISP VIDEO);
    fail_rename = false;
    CHECK(POST(SAVE) == V5_OK);
    CHECK(v5_settings_saved() && active.flip && !active.mirror && app_config.mp4_gop == 50);
    verify(EXTRA "isp:\n  mirror: false\n  flip: true\nmp4:\n  gop: 50  # interval\n  bitrate: 19000\n");
    struct stat st;
    CHECK(!stat(app_config_path, &st) && (st.st_mode & 0777) == 0600);
    CHECK(access("divinus.yaml.bak", F_OK) == -1);

    fixture(ISP VIDEO "  gop: 10\n");
    CHECK(POST(SAVE) == V5_IO_ERROR);
    verify(ISP VIDEO "  gop: 10\n");
    fixture(ISP "mp4:\n  bitrate: 20000");
    CHECK(POST(SAVE) == V5_OK);
    verify("isp:\n  mirror: false\n  flip: true\nmp4:\n  bitrate: 19000\n  gop: 50\n");
    CHECK(POST("action=apply&mirror=true&flip=false&gop=1&bitrate=32") == V5_OK);
    CHECK(POST("action=apply&mirror=true&flip=false&gop=65536&bitrate=100000") == V5_OK);
    CHECK(!v5_settings_saved());
    CHECK(POST("action=apply&flip=true&bitrate=19000&gop=50&mirror=false") == V5_OK);
    CHECK(v5_settings_saved());
    struct v5_field fields[] = {{"night_mode", "mode", NULL}};
    bool save = false;
    CHECK(v5_parse_form((char[]){"action=save&mode=auto"}, fields, 1, &save));
    CHECK(save && !strcmp(fields[0].value, "auto"));
    fixture("mp4:\n  mode: VBR\nnight_mode:\n  mode: day # keep\n" ISP);
    char path[PATH_MAX + 8];
    CHECK(v5_prepare_yaml(path, fields, 1));
    CHECK(!rename(path, app_config_path));
    verify("mp4:\n  mode: VBR\nnight_mode:\n  mode: auto # keep\n" ISP);
    fixture(ISP VIDEO);
    CHECK(v5_isp_write((char[]){"action=save&antiflicker=59"}) == V5_INVALID);
    CHECK(v5_isp_write((char[]){"action=apply&antiflicker=50"}) == V5_OK);
    verify(ISP VIDEO);
    fail_rename = true;
    CHECK(v5_isp_write((char[]){"action=save&antiflicker=60"}) == V5_IO_ERROR);
    CHECK(frequency == 50 && app_config.antiflicker == 50);
    fail_rename = false;
    CHECK(v5_isp_write((char[]){"action=save&antiflicker=60"}) == V5_OK);
    verify(ISP "  antiflicker: 60\n" VIDEO);
    CHECK(v5_isp_write((char[]){"action=save&antiflicker=0"}) == V5_OK);
    verify(ISP "  antiflicker: 0\n" VIDEO);
    fixture("system:\n  time_format: %H %M # clock\nmp4:\n  codec: H265");
    struct v5_field options[] = {
        {"mp4","profile","MP"}, {"rtsp","enable","true"}, {"mdns","enable","false"},
        {"rtsp","audio_codec","pcma"}, {"system","time_format","%H:%M"}
    };
    CHECK(v5_save_options(options, 5) == V5_OK);
    verify("system:\n  time_format: %H:%M # clock\nmp4:\n  codec: H265\n  profile: MP\n"
           "rtsp:\n  enable: true\n  audio_codec: pcma\nmdns:\n  enable: false\n");
    fixture("mp4:\n  profile: HP\n  profile: BP\n");
    CHECK(v5_save_options(options, 5) == V5_IO_ERROR);
    verify("mp4:\n  profile: HP\n  profile: BP\n");
    fixture(EXTRA "mp4:\n  codec: H265\n");
    char form[V5_BACKUP_SIZE];
    struct v5_field avc = {"mp4","codec","H264"};
    struct v5_field hevc = {"mp4","codec","H265"};
    struct v5_field later = {"rtsp","enable","false"};
    CHECK(v5_read_backup(form) == 0);
    CHECK(v5_save_profile(&avc, 1, "codec=H265") == V5_OK);
    CHECK(v5_save_options(&later, 1) == V5_OK);
    CHECK(v5_read_backup(form) == 1 && !strcmp(form, "codec=H265"));
    fail_rename = true;
    CHECK(v5_save_profile(&hevc, 1, "") == V5_IO_ERROR);
    CHECK(v5_read_backup(form) == 1 && !strcmp(form, "codec=H265"));
    fail_rename = false;
    CHECK(v5_save_profile(&hevc, 1, "") == V5_OK);
    verify(EXTRA "mp4:\n  codec: H265\nrtsp:\n  enable: false\n");
    CHECK(v5_save_profile(&avc, 1, "codec=H265") == V5_OK);
    CHECK(v5_save_profile(NULL, 0, "") == V5_OK);
    verify(EXTRA "mp4:\n  codec: H264\nrtsp:\n  enable: false\n");
    CHECK(v5_read_backup(form) == 0);
    fixture("# Divinus-V5-Media-v1 truncated");
    CHECK(v5_read_backup(form) == -1);
    CHECK_DONE();
}
