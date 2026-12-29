/* Hi3519DV500, OT MPP B040. IMX585 on SIP-K585K5.
 * Build explicitly with DIVINUS_HISI_V5 and the matching external headers.
 * The board loader owns pinmux, sensor clock selection and cold detection. */
#ifdef DIVINUS_HISI_V5
#include "../../app_config.h"
#include "../../fmt/nal.h"
#ifdef DIVINUS_WEBRTC
#include "../../webrtc.h"
#endif
#include <dlfcn.h>
#include <pthread.h>
#include <poll.h>
#include <stdatomic.h>
#include <sys/ioctl.h>
#include "v5_sensor.h"
#include "v5_rate.h"
#include "v5_settings.h"
#include "v5_controls.h"
#include "v5_sync.h"
#include "v5_snapshot.h"
#include "v5_mjpeg.h"
#include "v5_hls.h"
#include "ot_mipi_rx.h"
#include "ot_sns_ctrl.h"
#include "ss_mpi_ae.h"
#include "ss_mpi_awb.h"
#include "ss_mpi_isp.h"
#include "ss_mpi_sys.h"
#include "ss_mpi_sys_bind.h"
#include "ss_mpi_vb.h"
#include "ss_mpi_venc.h"
#include "ss_mpi_vi.h"
#include "ss_mpi_vpss.h"

enum { MAX_WIDTH = 3840, MAX_HEIGHT = 2160, MAX_PACKS = 64 };
#define YUV OT_PIXEL_FORMAT_YVU_SEMIPLANAR_420

/* The two links use channel 0 of group 0. */
static const ot_mpp_chn vi = { OT_ID_VI, 0, 0 };
static const ot_mpp_chn vpss = { OT_ID_VPSS, 0, 0 };
static const ot_mpp_chn venc = { OT_ID_VENC, 0, 0 };
static ot_isp_3a_alg_lib ae = { .lib_name = OT_AE_LIB_NAME };
static ot_isp_3a_alg_lib awb = { .lib_name = OT_AWB_LIB_NAME };
static hal_chnstate channel;
static pthread_mutex_t encoder_lock = PTHREAD_MUTEX_INITIALIZER;

/* Clear HDR is combined in the sensor. DOL2 uses two RAW12 VCs.
 * The SDK selects the readout on a single IMX585 sensor object. */
const char *const v5_mode_names[V5_MODE_COUNT] = {
    [V5_LINEAR] = "linear", [V5_CROP] = "crop", [V5_BIN] = "bin",
    [V5_HDR12] = "hdr12", [V5_HDR16] = "hdr16", [V5_DOL2] = "dol2",
    [V5_RAW10] = "raw10"
};

/* RX0 must skip 20 optical black lines, halved by 2x2 binning. */
const v5_profile v5_modes[V5_READOUT_COUNT] = {
    [V5_LINEAR] = {"g_sns_imx585_obj",       12, 1188, OT_PIXEL_FORMAT_RGB_BAYER_12BPP, 0, 3840, 2160, 20, 0},
    [V5_CROP]   = {"g_sns_imx585_crop_obj",  12, 1188, OT_PIXEL_FORMAT_RGB_BAYER_12BPP, 0, 1920, 1080, 20, 0},
    [V5_BIN]    = {"g_sns_imx585_bin_obj",   12, 1188, OT_PIXEL_FORMAT_RGB_BAYER_12BPP, 0, 1920, 1080, 10, 1},
    [V5_CROP60] = {"g_sns_imx585_crop60_obj",12, 1782, OT_PIXEL_FORMAT_RGB_BAYER_12BPP, 0, 1920, 1080, 20, 0},
    [V5_BIN60]  = {"g_sns_imx585_bin60_obj", 12, 1782, OT_PIXEL_FORMAT_RGB_BAYER_12BPP, 0, 1920, 1080, 10, 1},
    [V5_HDR12]  = {"g_sns_imx585_hdr_obj",   12, 1782, OT_PIXEL_FORMAT_RGB_BAYER_12BPP, 0, 3840, 2160, 20, 3},
    [V5_HDR16]  = {"g_sns_imx585_hdr16_obj", 16, 1782, OT_PIXEL_FORMAT_RGB_BAYER_16BPP, 0, 3840, 2160, 20, 5},
    [V5_DOL2]   = {"g_sns_imx585_dol2_obj",  12, 1782, OT_PIXEL_FORMAT_RGB_BAYER_12BPP, 1, 3840, 2160, 20, 0},
    [V5_RAW10]  = {"g_sns_imx585_raw10_obj", 10, 1440, OT_PIXEL_FORMAT_RGB_BAYER_10BPP, 0, 3840, 2160, 20, 4},
};

static struct {
    const v5_profile *profile;
    void *lib;
    ot_isp_sns_obj *sns;
    int (*deliver)(char, hal_vidstream *);
    int rx;
    unsigned input_fps;
    bool vb, sys, mipi_clk, sns_clk, dev, bound[2], pipe[2], running[2], output;
    bool callbacks, ae, awb, isp, imaging, group, scaling, scaled;
    bool input_link, encoder, receiving, output_link, streaming, ready;
    bool preview, hls;
    pthread_t isp_tid, video_tid, mjpeg_tid, hls_tid;
} state = { .rx = -1 };

int v5_sensor_mode(void)
{
    pthread_mutex_lock(&encoder_lock);
    int mode = state.ready ? v5_mode_index(state.profile) : -1;
    pthread_mutex_unlock(&encoder_lock);
    return mode;
}

unsigned v5_sensor_fps(void)
{
    return state.input_fps;
}

void v5_system_identify(void)
{
    unsigned int id;
    if (!hal_registry(0x11020ee0, &id, OP_READ)) return;
    hal_registry(0, NULL, OP_READ);
    if (id != 0x3519d500) return;
    strcpy(chip, "Hi3519DV500");
    strcpy(family, "hisi-gen5");
    plat = HAL_PLATFORM_V5;
    chnCount = 1;
    chnState = &channel;
}

static unsigned int vi_mask(const v5_profile *profile)
{
    return UINT32_MAX << (32 - profile->bits);
}

static const v5_profile *select_profile(struct IniConfig *ini)
{
    char name[64], wdr[32], bits[16], rate[16], mask[32];
    if (parse_param_value_n(ini, "sensor", "Sensor_type", name, sizeof(name)) ||
        parse_param_value_n(ini, "sensor", "Mode", wdr, sizeof(wdr)) ||
        parse_param_value_n(ini, "mode", "raw_bitness", bits, sizeof(bits)) ||
        parse_param_value_n(ini, "mipi", "lane_rate", rate, sizeof(rate)) ||
        parse_param_value_n(ini, "vi_dev", "Mask_0", mask, sizeof(mask)))
        return NULL;
    int width, height, top, mode = -1;
    enum ConfigError err = parse_int(ini, "isp_image", "Isp_SnsMode", 0, 255, &mode);
    if (err != CONFIG_OK && err != CONFIG_PARAM_NOT_FOUND) return NULL;
    if (parse_int(ini, "vi_dev", "DevRect_w", 1, MAX_WIDTH, &width) ||
        parse_int(ini, "vi_dev", "DevRect_h", 1, MAX_HEIGHT, &height) ||
        parse_int(ini, "vi_chn", "ImgRect_Y", 0, 20, &top)) return NULL;
    for (size_t i = 0; i < V5_READOUT_COUNT; ++i) {
        const v5_profile *p = &v5_modes[i];
        if (mode >= 0 && (unsigned)mode != p->sns_mode) continue;
        if (width != p->width || height != p->height || top != p->ob_lines) continue;
        char b[16], r[16], m[16];
        snprintf(b, sizeof(b), "%u", p->bits);
        snprintf(r, sizeof(r), "%u", p->rate);
        snprintf(m, sizeof(m), "0x%08X", vi_mask(p));
        if ((!strcmp(name, "g_sns_imx585_obj") || !strcmp(name, p->object)) && !strcmp(bits, b) &&
            !strcmp(rate, r) && !strcasecmp(mask, m) &&
            !strcmp(wdr, p->dol2 ? "WDR_MODE_2To1_LINE" : "WDR_MODE_NONE")) return p;
    }
    return NULL;
}

static int validate(const struct AppConfig *cfg, const v5_profile **profile, unsigned *input_fps)
{
    /* A profile selects a known object, never an arbitrary library path. */
    static const char *const fields[][3] = {
        {"sensor", "DllFile", "libsns_imx585.so"},
        {"sensor", "I2cDev", "3"},
        {"mode", "input_mode", "INPUT_MODE_MIPI"},
        {"mipi", "devno", "0"},
        {"mipi", "lane_id", "0|1|2|3|-1|-1|-1|-1|"},
        {"mipi", "lane_divide_mode", "1"},
        {"mipi", "sns_clk_src", "0"},
        {"mipi", "sns_rst_src", "0"},
        {"isp_image", "Isp_Bayer", "BAYER_RGGB"},
        {"vi_dev", "Mask_num", "2"},
        {"vi_dev", "Mask_1", "0x0"},
        {"vi_chn", "ImgRect_X", "0"},
    };
    if (!cfg->mp4_enable || cfg->mp4_mode >= HAL_VIDMODE_END || cfg->mp4_profile > 2 ||
        cfg->mp4_width < MAX_WIDTH / 15 || cfg->mp4_width > MAX_WIDTH ||
        cfg->mp4_height < MAX_HEIGHT / 15 || cfg->mp4_height > MAX_HEIGHT ||
        ((cfg->mp4_width | cfg->mp4_height) & 1) ||
        (!cfg->mp4_fps || cfg->mp4_fps > 60) ||
        !cfg->mp4_gop || cfg->mp4_gop > 65536 || cfg->mp4_bitrate > 100000 ||
        (cfg->audio_enable && cfg->audio_srate != 8000 && cfg->audio_srate != 16000 &&
            cfg->audio_srate != 24000 && cfg->audio_srate != 32000 && cfg->audio_srate != 48000) ||
        (cfg->mjpeg_enable && (cfg->mjpeg_width > MAX_WIDTH || cfg->mjpeg_height > MAX_HEIGHT ||
            ((cfg->mjpeg_width | cfg->mjpeg_height) & 1) || !cfg->mjpeg_fps || cfg->mjpeg_fps > 30 ||
            cfg->mjpeg_bitrate > 100000 || cfg->mjpeg_mode > HAL_VIDMODE_QP)) ||
        (cfg->jpeg_enable && (cfg->jpeg_width > MAX_WIDTH || cfg->jpeg_height > MAX_HEIGHT)) ||
        (cfg->http_post_enable && (!cfg->jpeg_enable || !*cfg->http_post_host ||
            cfg->http_post_url[0] != '/' || cfg->http_post_width > MAX_WIDTH ||
            cfg->http_post_height > MAX_HEIGHT)) ||
        (cfg->night_mode_enable && (cfg->ir_cut_pin1 != 73 || cfg->ir_cut_pin2 != 72 ||
            cfg->ir_led_pin != 999 || cfg->ir_sensor_pin != 999 || cfg->adc_device[0])) ||
        (cfg->record_enable && cfg->record_path[0] != '/') ||
        (!cfg->rtsp_enable && !cfg->web_port && !cfg->stream_enable &&
            !(cfg->record_enable && cfg->record_continuous)) ||
        (cfg->antiflicker && cfg->antiflicker != 50 && cfg->antiflicker != 60))
        HAL_ERROR("v5", "Unsupported DV500 stream or service configuration\n");

    FILE *file = fopen(cfg->sensor_config, "r");
    struct IniConfig ini = {0};
    if (!open_config(&ini, &file))
        HAL_ERROR("v5", "Cannot read sensor profile %s\n", cfg->sensor_config);
    int rc = find_sections(&ini);
    for (size_t i = 0; !rc && i < sizeof(fields) / sizeof(fields[0]); ++i) {
        char value[64];
        if (parse_param_value_n(&ini, fields[i][0], fields[i][1], value, sizeof(value)) ||
            strcmp(value, fields[i][2])) {
            HAL_DANGER("v5", "Unsupported IMX585 field %s\n", fields[i][1]);
            rc = -1;
        }
    }
    if (!rc && !(*profile = select_profile(&ini))) {
        HAL_DANGER("v5", "Inconsistent IMX585 object, WDR, bit depth, lane rate or VI mask\n");
        rc = -1;
    }
    int fps;
    if (!rc && (parse_int(&ini, "isp_image", "Isp_FrameRate", 1, 60, &fps) ||
                v5_readout(v5_mode_index(*profile), fps) != *profile)) rc = -1;
    /* The board INI remains the fallback. Switch the entire readout tuple
     * together so no lens window can inherit another mode's RX or WDR. */
    if (!rc && *cfg->sensor_mode) {
        unsigned i = 0;
        while (i < V5_MODE_COUNT && strcmp(cfg->sensor_mode, v5_mode_names[i])) ++i;
        if (i == V5_MODE_COUNT) rc = -1;
        else *profile = &v5_modes[i];
    }
    if (cfg->sensor_fps) fps = cfg->sensor_fps;
    if (!rc) *profile = v5_readout(v5_mode_index(*profile), fps);
    if (!rc && (!*profile ||
                !v5_fits(*profile, cfg->mp4_width, cfg->mp4_height) || cfg->mp4_fps > fps ||
                (cfg->mjpeg_enable && (!v5_fits(*profile, cfg->mjpeg_width, cfg->mjpeg_height) ||
                                       cfg->mjpeg_fps > fps)) ||
                (cfg->jpeg_enable && !v5_fits(*profile, cfg->jpeg_width, cfg->jpeg_height)) ||
                (cfg->http_post_enable && !v5_fits(*profile, cfg->http_post_width, cfg->http_post_height))))
        rc = -1;
    if (rc) HAL_DANGER("v5", "Invalid sensor mode, rate, INI or output geometry\n");
    if (!rc) *input_fps = fps;
    free(ini.str);
    return rc;
}

#define TRY(call) do { int rc_ = (call); if (rc_) { \
    HAL_DANGER("v5", "%s failed (%#x)\n", #call, (unsigned)rc_); return rc_; \
} } while (0)

static int raw_dir = -1;

int v5_raw_open(const char *path)
{
    raw_dir = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (raw_dir < 0) HAL_ERROR("v5", "Cannot open RAW directory: %s\n", strerror(errno));
    return 0;
}

void v5_raw_capture(void)
{
    if (raw_dir < 0 || !state.streaming) return;
    const char *sync = getenv("DIVINUS_RAW_SYNC");
    int rc;
    if (sync && !strcmp(sync, "1")) {
        pthread_mutex_lock(&encoder_lock);
        rc = v5_sync_capture(raw_dir, state.profile);
        pthread_mutex_unlock(&encoder_lock);
    } else rc = v5_raw_save(raw_dir, state.profile, state.profile->width, state.profile->height);
    if (rc) HAL_DANGER("v5", "RAW capture failed\n");
}

static int system_init(void)
{
    /* VPSS aligns the 1080-line NV21 allocation to 1088 rows. */
    const unsigned aligned_height = (state.profile->height + 15) & ~15U;
    ot_vb_cfg pools = { .max_pool_cnt = 1, .common_pool = {
        { .blk_size = state.profile->width * aligned_height * 3 / 2, .blk_cnt = 4 }
    }};
    /* When dump is enabled the capture channel needs its own Bayer buffers.
     * Reserve enough space for full-width 16-bit samples with 32-byte alignment. */
    if (raw_dir >= 0) {
        pools.max_pool_cnt = 2;
        pools.common_pool[1].blk_size = state.profile->width * state.profile->height * 2;
        pools.common_pool[1].blk_cnt = state.profile->dol2 ? 6 : 4;
    }
    if (app_config.mp4_width != state.profile->width || app_config.mp4_height != state.profile->height) {
        /* Retain the sensor-sized pool for on-demand JPEG capture. */
        unsigned i = pools.max_pool_cnt++;
        pools.common_pool[i].blk_size = ((app_config.mp4_width + 63) & ~63U) *
                                       ((app_config.mp4_height + 15) & ~15U) * 3 / 2;
        pools.common_pool[i].blk_cnt = 4;
    }
    if (app_config.mjpeg_enable && app_config.web_port) {
        unsigned i = pools.max_pool_cnt++;
        pools.common_pool[i].blk_size = ((app_config.mjpeg_width + 63) & ~63U) *
                                       ((app_config.mjpeg_height + 15) & ~15U) * 3 / 2;
        pools.common_pool[i].blk_cnt = 4;
    }
    if (app_config.web_port) {
        unsigned i = pools.max_pool_cnt++;
        pools.common_pool[i].blk_size = HLS_WIDTH * ((HLS_HEIGHT + 15) & ~15U) * 3 / 2;
        pools.common_pool[i].blk_cnt = 4;
    }
    ot_vi_vpss_mode mode = { .mode = {OT_VI_ONLINE_VPSS_ONLINE} };
    TRY(ss_mpi_vb_set_cfg(&pools));
    TRY(ss_mpi_vb_init());
    state.vb = true;
    TRY(ss_mpi_sys_init());
    state.sys = true;
    TRY(ss_mpi_sys_set_vi_vpss_mode(&mode));
    return 0;
}

static int receiver_init(void)
{
    unsigned int zero = 0;
    lane_divide_mode_t lanes = LANE_DIVIDE_MODE_1;
    const unsigned int bits = state.profile->bits;
    const unsigned int dt = bits == 10 ? 0x2b : bits == 16 ? 0x2e : 0x2c;
    phy_speed_t speed = { .devno = 0, .speed = state.profile->rate > 1500 ?
        PHY_SPEED_GT1500M_BITPERSEC : PHY_SPEED_LE1500M_BITPERSEC };
    combo_dev_attr_t attr = {
        .input_mode = INPUT_MODE_MIPI, .data_rate = MIPI_DATA_RATE_X1,
        .img_rect = {0, state.profile->ob_lines, state.profile->width, state.profile->height},
        .mipi_attr = { .input_data_type = bits == 10 ? DATA_TYPE_RAW_10BIT :
                         bits == 16 ? DATA_TYPE_RAW_16BIT : DATA_TYPE_RAW_12BIT,
            .wdr_mode = state.profile->dol2 ? OT_MIPI_WDR_MODE_VC : OT_MIPI_WDR_MODE_NONE,
            .lane_id = {0, 1, 2, 3, -1, -1, -1, -1} }
    };
    ext_data_type_t ext = { .num = 3, .ext_data_bit_width = {bits, bits, bits},
                            .ext_data_type = {0x37, dt, dt} };
    state.rx = open("/dev/ot_mipi_rx", O_RDWR | O_CLOEXEC);
    if (state.rx < 0) HAL_ERROR("v5", "MIPI RX: %s\n", strerror(errno));
    TRY(ioctl(state.rx, OT_MIPI_SET_HS_MODE, &lanes));
    TRY(ioctl(state.rx, OT_MIPI_ENABLE_MIPI_CLOCK, &zero));
    state.mipi_clk = true;
    TRY(ioctl(state.rx, OT_MIPI_RESET_MIPI, &zero));
    TRY(ioctl(state.rx, OT_MIPI_ENABLE_SENSOR_CLOCK, &zero));
    state.sns_clk = true;
    TRY(ioctl(state.rx, OT_MIPI_RESET_SENSOR, &zero));
    TRY(ioctl(state.rx, OT_MIPI_SET_DEV_ATTR, &attr));
    TRY(ioctl(state.rx, OT_MIPI_SET_EXT_DATA_TYPE, &ext));
    TRY(ioctl(state.rx, OT_MIPI_SET_PHY_SPEED_MODE, &speed));
    TRY(ioctl(state.rx, OT_MIPI_UNRESET_MIPI, &zero));
    TRY(ioctl(state.rx, OT_MIPI_UNRESET_SENSOR, &zero));
    usleep(20000);
    return 0;
}

static int input_init(void)
{
    ot_vi_dev_attr dev = {
        .intf_mode = OT_VI_INTF_MODE_MIPI, .work_mode = OT_VI_WORK_MODE_MULTIPLEX_1,
        .component_mask = {vi_mask(state.profile), 0}, .scan_mode = OT_VI_SCAN_PROGRESSIVE,
        .ad_chn_id = {-1, -1, -1, -1}, .data_seq = OT_VI_DATA_SEQ_YVYU,
        .data_type = OT_VI_DATA_TYPE_RAW, .in_size = {state.profile->width, state.profile->height}
    };
    const int count = state.profile->dol2 ? 2 : 1;
    ot_vi_wdr_fusion_grp_attr fusion = {
        .wdr_mode = state.profile->dol2 ? OT_WDR_MODE_2To1_LINE : OT_WDR_MODE_NONE,
        .cache_line = state.profile->height, .pipe_id = {0, state.profile->dol2 ? 1 : 0} };
    ot_vi_pipe_attr pipe = { .size = {state.profile->width, state.profile->height},
        .pixel_format = state.profile->format, .isp_bypass = TD_FALSE,
        .compress_mode = OT_COMPRESS_MODE_NONE, .frame_rate_ctrl = {-1, -1} };
    ot_vi_chn_attr ch = { .size = {state.profile->width, state.profile->height}, .pixel_format = YUV,
        .dynamic_range = OT_DYNAMIC_RANGE_SDR8, .video_format = OT_VIDEO_FORMAT_LINEAR,
        .compress_mode = OT_COMPRESS_MODE_NONE, .frame_rate_ctrl = {-1, -1} };
    TRY(ss_mpi_vi_set_dev_attr(0, &dev));
    TRY(ss_mpi_vi_enable_dev(0));
    state.dev = true;
    for (int i = 0; i < count; ++i) {
        TRY(ss_mpi_vi_bind(0, i));
        state.bound[i] = true;
    }
    TRY(ss_mpi_vi_set_wdr_fusion_grp_attr(0, &fusion));
    for (int i = 0; i < count; ++i) {
        TRY(ss_mpi_vi_create_pipe(i, &pipe));
        state.pipe[i] = true;
        ot_vi_pipe_attr actual;
        TRY(ss_mpi_vi_get_pipe_attr(i, &actual));
        if (actual.pixel_format != pipe.pixel_format || actual.compress_mode != pipe.compress_mode ||
            actual.isp_bypass || actual.size.width != state.profile->width || actual.size.height != state.profile->height)
            HAL_ERROR("v5", "VI pipe %d disagrees with sensor profile\n", i);
        TRY(ss_mpi_vi_start_pipe(i));
        state.running[i] = true;
    }
    /* Only the master pipe owns the ISP, output channel and VPSS link. */
    TRY(ss_mpi_vi_set_chn_attr(0, 0, &ch));
    TRY(ss_mpi_vi_enable_chn(0, 0));
    state.output = true;
    return 0;
}

static void *isp_run(void *arg)
{
    int rc = ss_mpi_isp_run(0);
    if (keepRunning) {
        HAL_DANGER("v5", "ISP stopped unexpectedly (%#x)\n", rc);
        keepRunning = 0;
    }
    return NULL;
}

static void set_frequency(ot_isp_exposure_attr *exp, int hz)
{
    ot_isp_antiflicker *filter = &exp->auto_attr.antiflicker;
    filter->enable = hz > 0;
    if (hz > 0) {
        filter->frequency = hz;
        filter->mode = OT_ISP_ANTIFLICKER_AUTO_MODE;
    }
}

int v5_camera_isp_status(char *out, size_t size)
{
    int n = v5_isp_status(out, size);
    if (n < 0 || (size_t)n >= size) return -1;
    pthread_mutex_lock(&encoder_lock);
    int m = state.ready && keepRunning ? v5_controls_status(out+n, size-n) : -1;
    pthread_mutex_unlock(&encoder_lock);
    return m < 0 ? -1 : n+m;
}

enum v5_result v5_camera_isp_write(char *form)
{
    if (strstr(form, "antiflicker=")) return v5_isp_write(form);
    pthread_mutex_lock(&encoder_lock);
    enum v5_result rc = state.ready && keepRunning ? v5_controls_write(form) : V5_DRIVER_ERROR;
    pthread_mutex_unlock(&encoder_lock);
    return rc;
}

enum v5_result v5_update_flicker(int hz)
{
    enum v5_result rc = V5_DRIVER_ERROR;
    ot_isp_exposure_attr prev, check;
    pthread_mutex_lock(&encoder_lock);
    if (!state.ready || !keepRunning || ss_mpi_isp_get_exposure_attr(0, &prev))
        goto done;
    ot_isp_exposure_attr next = prev;
    set_frequency(&next, hz);
    if (ss_mpi_isp_set_exposure_attr(0, &next)) goto done;
    ot_isp_antiflicker *f = &check.auto_attr.antiflicker;
    if (!ss_mpi_isp_get_exposure_attr(0, &check) && f->enable == (hz > 0) &&
        (!hz || (f->frequency == hz && f->mode == OT_ISP_ANTIFLICKER_AUTO_MODE))) {
        rc = V5_OK;
    } else if (ss_mpi_isp_set_exposure_attr(0, &prev)) rc = V5_ROLLBACK_ERROR;
done:
    pthread_mutex_unlock(&encoder_lock);
    return rc;
}

static int launch(pthread_t *tid, size_t stack, void *(*run)(void *))
{
    pthread_attr_t attr;
    TRY(pthread_attr_init(&attr));
    int rc = pthread_attr_setstacksize(&attr, MAX(stack, 256 * 1024));
    if (!rc) rc = pthread_create(tid, &attr, run, NULL);
    pthread_attr_destroy(&attr);
    return rc;
}

static int isp_init(const struct AppConfig *cfg)
{
    ot_isp_pub_attr attr = {
        .wnd_rect = {0, 0, state.profile->width, state.profile->height}, .sns_size = {state.profile->width, state.profile->height},
        .frame_rate = state.input_fps, .bayer_format = OT_ISP_BAYER_RGGB,
        .wdr_mode = state.profile->dol2 ? OT_WDR_MODE_2To1_LINE : OT_WDR_MODE_NONE,
        .sns_mode = state.profile->sns_mode,
        .mipi_crop_attr = { .mipi_crop_offset = {0, 0, state.profile->width, state.profile->height + state.profile->ob_lines} }
    };
    ot_isp_sns_commbus bus = { .i2c_dev = 3 };
    TRY(state.sns->pfn_set_bus_info(0, bus));
    TRY(state.sns->pfn_register_callback(0, &ae, &awb));
    state.callbacks = true;
    TRY(ss_mpi_ae_register(0, &ae));
    state.ae = true;
    TRY(ss_mpi_awb_register(0, &awb));
    state.awb = true;
    TRY(ss_mpi_isp_mem_init(0));
    state.isp = true;
    TRY(ss_mpi_isp_set_pub_attr(0, &attr));
    TRY(ss_mpi_isp_init(0));
    if (state.profile->dol2) {
        /* The shared linear defaults leave DRC off. Use one tone curve
         * after WDR fusion and bypass the separate linear gamma table. */
        ot_isp_drc_attr drc;
        ot_isp_gamma_attr gamma;
        TRY(ss_mpi_isp_get_drc_attr(0, &drc));
        TRY(ss_mpi_isp_get_gamma_attr(0, &gamma));
        drc.enable = TD_TRUE;
        gamma.enable = TD_FALSE;
        TRY(ss_mpi_isp_set_drc_attr(0, &drc));
        TRY(ss_mpi_isp_set_gamma_attr(0, &gamma));
    }
    ot_isp_exposure_attr exp;
    TRY(ss_mpi_isp_get_exposure_attr(0, &exp));
    exp.auto_attr.ae_mode = OT_ISP_AE_MODE_FIX_FRAME_RATE;
    set_frequency(&exp, cfg->antiflicker);
    TRY(ss_mpi_isp_set_exposure_attr(0, &exp));
    TRY(launch(&state.isp_tid, cfg->isp_thread_stack_size, isp_run));
    state.imaging = true;
    return 0;
}

static int output_init(const struct AppConfig *cfg)
{
    ot_vpss_grp_attr grp = { .max_width = state.profile->width, .max_height = state.profile->height,
        .pixel_format = YUV, .dynamic_range = OT_DYNAMIC_RANGE_SDR8,
        .dei_mode = OT_VPSS_DEI_MODE_OFF, .frame_rate = {-1, -1} };
    ot_vpss_chn_attr ch = { .width = cfg->mp4_width, .height = cfg->mp4_height,
        .mirror_en = cfg->mirror, .flip_en = cfg->flip,
        .chn_mode = OT_VPSS_CHN_MODE_USER, .pixel_format = YUV,
        .dynamic_range = OT_DYNAMIC_RANGE_SDR8, .video_format = OT_VIDEO_FORMAT_LINEAR,
        .compress_mode = OT_COMPRESS_MODE_NONE, .frame_rate = {-1, -1} };
    if (cfg->mp4_fps < state.input_fps) {
        ch.frame_rate.src_frame_rate = state.input_fps;
        ch.frame_rate.dst_frame_rate = cfg->mp4_fps;
    }
    TRY(ss_mpi_vpss_create_grp(0, &grp));
    state.group = true;
    TRY(ss_mpi_vpss_set_chn_attr(0, 0, &ch));
    TRY(ss_mpi_vpss_enable_chn(0, 0));
    state.scaled = true;
    TRY(ss_mpi_vpss_start_grp(0));
    state.scaling = true;
    TRY(ss_mpi_sys_bind(&vi, &vpss));
    state.input_link = true;
    return 0;
}

static int encoder_init(const struct AppConfig *cfg)
{
    bool hevc = cfg->mp4_codecH265;
    unsigned w = cfg->mp4_width, h = cfg->mp4_height;
    ot_venc_chn_attr attr = {
        .venc_attr = { .type = hevc ? OT_PT_H265 : OT_PT_H264,
            .max_pic_width = w, .max_pic_height = h,
            .buf_size = ((w + 63) & ~63U) * ((h + 15) & ~15U),
            .profile = hevc ? 0 : cfg->mp4_profile,
            .pic_width = w, .pic_height = h, .is_by_frame = TD_TRUE },
        .rc_attr = v5_rate_config(cfg),
        .gop_attr = { .gop_mode = OT_VENC_GOP_MODE_NORMAL_P, .normal_p.ip_qp_delta = 2 }
    };
    if (hevc) attr.venc_attr.h265_attr.frame_buf_ratio = 100;
    else attr.venc_attr.h264_attr.frame_buf_ratio = 100;
    ot_venc_start_param start = { .recv_pic_num = -1 };
    TRY(ss_mpi_venc_create_chn(0, &attr));
    state.encoder = true;
    if (hevc) {
        ot_venc_h265_vui vui;
        TRY(ss_mpi_venc_get_h265_vui(0, &vui));
        vui.vui_time_info.timing_info_present_flag = 1;
        vui.vui_time_info.num_units_in_tick = 1;
        vui.vui_time_info.time_scale = cfg->mp4_fps;
        TRY(ss_mpi_venc_set_h265_vui(0, &vui));
    } else {
        ot_venc_h264_vui vui;
        TRY(ss_mpi_venc_get_h264_vui(0, &vui));
        vui.vui_time_info.timing_info_present_flag = 1;
        vui.vui_time_info.fixed_frame_rate_flag = 1;
        vui.vui_time_info.num_units_in_tick = 1;
        vui.vui_time_info.time_scale = 2 * cfg->mp4_fps;
        TRY(ss_mpi_venc_set_h264_vui(0, &vui));
    }
    TRY(ss_mpi_venc_start_chn(0, &start));
    state.receiving = true;
    TRY(ss_mpi_sys_bind(&vpss, &venc));
    state.output_link = true;
    int fd = ss_mpi_venc_get_fd(0);
    if (fd < 0) return fd;
    channel = (hal_chnstate){ .fileDesc = fd, .enable = true,
        .mainLoop = true, .payload = hevc ? HAL_VIDCODEC_H265 : HAL_VIDCODEC_H264 };
    return 0;
}

/* Change only fields supported on the running channel. Keep
 * the VI, ISP, VPSS and encoder bindings in place for existing clients. */
enum v5_result v5_update_video(const struct v5_settings *next)
{
    ot_venc_chn_attr enc, check_enc;
    ot_vpss_chn_attr out, check_out;
    enum v5_result result = V5_DRIVER_ERROR;
    pthread_mutex_lock(&encoder_lock);
    if (!state.ready || !keepRunning ||
        ss_mpi_venc_get_chn_attr(0, &enc) || ss_mpi_vpss_get_chn_attr(0, 0, &out) ||
        enc.rc_attr.rc_mode != v5_rate_config(&app_config).rc_mode)
        goto done;

    ot_venc_chn_attr prev_enc = enc;
    ot_vpss_chn_attr prev_out = out;
    struct v5_rate rate = v5_rate_fields(&enc.rc_attr);
    if (!rate.gop) goto done;
    bool video = !v5_rate_matches(&enc.rc_attr, next->gop, next->bitrate);
    bool image = out.mirror_en != next->mirror || out.flip_en != next->flip;
    *rate.gop = next->gop;
    if (rate.kbps) *rate.kbps = next->bitrate;
    out.mirror_en = next->mirror;
    out.flip_en = next->flip;

    if (video && ss_mpi_venc_set_chn_attr(0, &enc)) goto done;
    if (image && ss_mpi_vpss_set_chn_attr(0, 0, &out)) goto undo_video;
    if (ss_mpi_venc_get_chn_attr(0, &check_enc) ||
        ss_mpi_vpss_get_chn_attr(0, 0, &check_out) ||
        check_enc.rc_attr.rc_mode != enc.rc_attr.rc_mode ||
        !v5_rate_matches(&check_enc.rc_attr, next->gop, next->bitrate) ||
        check_out.mirror_en != next->mirror || check_out.flip_en != next->flip ||
        (image && state.preview && v5_mjpeg_orientation(next->mirror, next->flip)) ||
        (image && state.hls && v5_hls_orientation(next->mirror, next->flip))) {
        if (image && state.preview && v5_mjpeg_orientation(prev_out.mirror_en, prev_out.flip_en))
            result = V5_ROLLBACK_ERROR;
        if (image && ss_mpi_vpss_set_chn_attr(0, 0, &prev_out)) result = V5_ROLLBACK_ERROR;
        goto undo_video;
    }
    result = V5_OK;
    goto done;

undo_video:
    if (video && ss_mpi_venc_set_chn_attr(0, &prev_enc)) result = V5_ROLLBACK_ERROR;
done:
    pthread_mutex_unlock(&encoder_lock);
    return result;
}

int v5_video_snapshot_grab(unsigned width, unsigned height, unsigned quality,
                           int gray, hal_jpegdata *jpeg)
{
    int mode = v5_sensor_mode();
    if (mode < 0) return -1;
    const v5_profile *p = &v5_modes[mode];
    if (!width || !height || !v5_fits(p, width, height) || !quality || quality > 99)
        return -1;
    unsigned char *nv21 = malloc(p->width * p->height * 3 / 2);
    if (!nv21) return -1;
    pthread_mutex_lock(&encoder_lock);
    int rc = !state.ready || !keepRunning || v5_snapshot_copy(nv21, p->width, p->height);
    pthread_mutex_unlock(&encoder_lock);
    if (!rc) rc = v5_snapshot_encode(nv21, p->width, p->height, width, height, quality, gray, jpeg);
    free(nv21);
    if (rc) HAL_DANGER("v5", "JPEG snapshot failed\n");
    return rc;
}

void v5_video_request_idr(void)
{
    pthread_mutex_lock(&encoder_lock);
    if (state.receiving && ss_mpi_venc_request_idr(0, TD_TRUE))
        HAL_WARNING("v5", "IDR request failed\n");
    pthread_mutex_unlock(&encoder_lock);
}

/* B040 can aggregate VPS, SPS, PPS and the IDR in one Annex B pack.
 * The HTTP muxer consumes offsets including the start codes. Leave an
 * unindexable pack to the RTSP splitter, never describe a partial frame. */
static void index_video(hal_vidpack *pack, bool hevc)
{
    const unsigned char *data = pack->data;
    unsigned int len = pack->length, off = nal_find_startcode(data, 0, len);
    unsigned int count = 0;
    pack->naluCnt = 0;
    if (off != 0) return;
    while (off < len) {
        unsigned int start = off + (data[off + 2] == 1 ? 3 : 4);
        unsigned int next = nal_find_startcode(data, start, len);
        if (next - start < (hevc ? 2 : 1) || count >= sizeof(pack->nalu) / sizeof(pack->nalu[0]))
            return;
        pack->nalu[count++] = (hal_vidnalu){
            .offset = off, .length = next - off, .type = hevc ? (data[start] >> 1) & 63 : data[start] & 31
        };
        off = next;
    }
    pack->naluCnt = count;
}

static int deliver_frame(const ot_venc_stream *stream)
{
    hal_vidpack packs[MAX_PACKS] = {0};
    hal_vidstream frame = { .pack = packs, .count = stream->pack_cnt, .seq = stream->seq };
    if (!frame.count || frame.count > MAX_PACKS) return -1;
    for (unsigned int i = 0; i < frame.count; ++i) {
        const ot_venc_pack *p = &stream->pack[i];
        if (!p->addr || p->offset >= p->len || p->len - p->offset < 5) return -1;
        packs[i].data = p->addr + p->offset;
        packs[i].length = p->len - p->offset;
        packs[i].timestamp = p->pts;
        /* Multiple NALs per pack must take the RTP Annex B splitter. */
        if (app_config.web_port || app_config.record_enable || app_config.stream_enable) {
            index_video(&packs[i], app_config.mp4_codecH265);
        } else if (p->data_num == 1) {
            packs[i].naluCnt = 1;
            packs[i].nalu[0].length = packs[i].length;
            packs[i].nalu[0].type = app_config.mp4_codecH265 ?
                p->data_type.h265_type : p->data_type.h264_type;
        }
    }
#ifdef DIVINUS_WEBRTC
    if (app_config.mp4_codecH265) webrtc_hevc_frame(&frame);
#endif
    v5_sync_video(&frame);
    return state.deliver(0, &frame);
}

static int read_frame(void)
{
    ot_venc_pack packs[MAX_PACKS];
    ot_venc_chn_status status;
    TRY(ss_mpi_venc_query_status(0, &status));
    if (!status.cur_packs || status.cur_packs > MAX_PACKS)
        HAL_ERROR("v5", "Unexpected pack count %u\n", status.cur_packs);
    ot_venc_stream stream = { .pack = packs, .pack_cnt = status.cur_packs };
    TRY(ss_mpi_venc_get_stream(0, &stream, 500));
    int rc = deliver_frame(&stream);
#ifdef DIVINUS_WEBRTC
    bool refresh = !rc && app_config.mp4_codecH265 && webrtc_hevc_needs_idr(packs[0].pts);
#endif
    TRY(ss_mpi_venc_release_stream(0, &stream));
#ifdef DIVINUS_WEBRTC
    if (refresh) v5_video_request_idr();
#endif
    return rc;
}

/* Published only after two complete deliveries and VENC releases. */
static atomic_bool first_frames;
static const char *failure = "pipeline";

const char *v5_start_failure(void)
{
    return failure;
}

static void *video_run(void *arg)
{
    struct pollfd fd = { .fd = channel.fileDesc, .events = POLLIN };
    unsigned int idle = 0, frames = 0;
    while (keepRunning) {
        int count = poll(&fd, 1, 500);
        if (count < 0 && errno == EINTR) continue;
        if (!count && ++idle < 20) continue;
        if (count <= 0 || !(fd.revents & POLLIN) || read_frame()) {
            HAL_DANGER("v5", "VENC stopped after %u frames (poll %d, events %#x)\n",
                       frames, count, fd.revents);
            keepRunning = 0;
            break;
        }
        idle = 0;
        if (++frames == 2) {
            HAL_INFO("v5", "First two %s frames delivered\n",
                app_config.mp4_codecH265 ? "HEVC" : "AVC");
            atomic_store(&first_frames, true);
        }
    }
    return NULL;
}

int v5_start(const struct AppConfig *cfg, int (*deliver)(char, hal_vidstream *))
{
    if (state.lib || !deliver || validate(cfg, &state.profile, &state.input_fps)) return -1;
    atomic_store(&first_frames, false);
    state.lib = dlopen("/usr/lib/sensors/libsns_imx585.so", RTLD_NOW | RTLD_LOCAL);
    if (!state.lib) {
        failure = "object";
        HAL_ERROR("v5", "Cannot load IMX585: %s\n", dlerror());
    }
    state.sns = dlsym(state.lib, "g_sns_imx585_obj");
    if (!state.sns) {
        failure = "object";
        HAL_DANGER("v5", "Missing sensor object g_sns_imx585_obj\n");
    }
    state.deliver = deliver;
    if (!state.sns || !state.sns->pfn_set_bus_info || !state.sns->pfn_register_callback ||
        !state.sns->pfn_un_register_callback || system_init() || receiver_init() ||
        input_init() || isp_init(cfg) || output_init(cfg) || encoder_init(cfg) ||
        launch(&state.video_tid, cfg->venc_stream_thread_stack_size, video_run)) {
        v5_stop();
        HAL_ERROR("v5", "Failed to start IMX585 pipeline\n");
    }
    state.streaming = true;
    /* Bound startup even if only one frame arrives. The normal VENC poll
       timeout is 10 s. Include room for the slowest supported rate (1 Hz). */
    for (unsigned i = 0; i < 240 && keepRunning && !atomic_load(&first_frames); ++i)
        usleep(50000);
    if (!keepRunning || !atomic_load(&first_frames)) {
        failure = "frames";
        v5_stop();
        HAL_ERROR("v5", "No initial video frames\n");
    }
    if (cfg->mjpeg_enable && cfg->web_port) {
        if (v5_mjpeg_orientation(cfg->mirror, cfg->flip) ||
            launch(&state.mjpeg_tid, cfg->venc_stream_thread_stack_size, v5_mjpeg_run)) {
            v5_stop();
            HAL_ERROR("v5", "Cannot start preview thread\n");
        }
        state.preview = true;
    }
    if (cfg->web_port) {
        if (v5_hls_orientation(cfg->mirror, cfg->flip) ||
            launch(&state.hls_tid, cfg->venc_stream_thread_stack_size, v5_hls_run)) {
            v5_stop();
            HAL_ERROR("v5", "Cannot start HLS thread\n");
        }
        state.hls = true;
    }
    strcpy(sensor, "imx585");
    HAL_INFO("v5", "IMX585 I2C3 RAW%u RGGB %ux%u@%u %s %s %u kbps GOP %u sensor=g_sns_imx585_obj mode=%u lane=%u\n",
        state.profile->bits, cfg->mp4_width, cfg->mp4_height, cfg->mp4_fps,
        cfg->mp4_codecH265 ? "H265" : "H264",
        v5_rate_name[cfg->mp4_mode], cfg->mp4_bitrate, cfg->mp4_gop,
        state.profile->sns_mode, state.profile->rate);
    pthread_mutex_lock(&encoder_lock);
    v5_controls_init(v5_mode_index(state.profile), state.input_fps);
    state.ready = true;
    pthread_mutex_unlock(&encoder_lock);
    return 0;
}

/* Unwind only resources owned by this process, including partial starts. */
#define DROP(flag, call) do { if (state.flag) { \
    int rc_ = (call); if (rc_) { failed = 1; \
        HAL_DANGER("v5", "%s cleanup failed (%#x)\n", #call, (unsigned)rc_); } \
    state.flag = false; } } while (0)

int v5_stop(void)
{
    int failed = 0;
    unsigned int zero = 0;
    keepRunning = 0;
    DROP(streaming, pthread_join(state.video_tid, NULL));
    DROP(hls, pthread_join(state.hls_tid, NULL));
    DROP(preview, pthread_join(state.mjpeg_tid, NULL));
    pthread_mutex_lock(&encoder_lock);
    state.ready = false;
    DROP(output_link, ss_mpi_sys_unbind(&vpss, &venc));
    DROP(receiving, ss_mpi_venc_stop_chn(0));
    DROP(encoder, ss_mpi_venc_destroy_chn(0));
    channel.enable = false;
    pthread_mutex_unlock(&encoder_lock);
    DROP(input_link, ss_mpi_sys_unbind(&vi, &vpss));
    DROP(scaling, ss_mpi_vpss_stop_grp(0));
    DROP(scaled, ss_mpi_vpss_disable_chn(0, 0));
    DROP(group, ss_mpi_vpss_destroy_grp(0));
    DROP(isp, ss_mpi_isp_exit(0));
    DROP(imaging, pthread_join(state.isp_tid, NULL));
    DROP(callbacks, state.sns->pfn_un_register_callback(0, &ae, &awb));
    DROP(awb, ss_mpi_awb_unregister(0, &awb));
    DROP(ae, ss_mpi_ae_unregister(0, &ae));
    DROP(output, ss_mpi_vi_disable_chn(0, 0));
    for (int i = 1; i >= 0; --i) {
        DROP(running[i], ss_mpi_vi_stop_pipe(i));
        DROP(pipe[i], ss_mpi_vi_destroy_pipe(i));
    }
    for (int i = 1; i >= 0; --i)
        DROP(bound[i], ss_mpi_vi_unbind(0, i));
    DROP(dev, ss_mpi_vi_disable_dev(0));
    if (state.sns_clk && ioctl(state.rx, OT_MIPI_RESET_SENSOR, &zero)) failed = 1;
    DROP(sns_clk, ioctl(state.rx, OT_MIPI_DISABLE_SENSOR_CLOCK, &zero));
    if (state.mipi_clk && ioctl(state.rx, OT_MIPI_RESET_MIPI, &zero)) failed = 1;
    DROP(mipi_clk, ioctl(state.rx, OT_MIPI_DISABLE_MIPI_CLOCK, &zero));
    if (state.rx >= 0) close(state.rx);
    state.rx = -1;
    DROP(sys, ss_mpi_sys_exit());
    DROP(vb, ss_mpi_vb_exit());
    if (state.lib) dlclose(state.lib);
    state.lib = NULL;
    state.sns = NULL;
    if (raw_dir >= 0) close(raw_dir);
    raw_dir = -1;
    return failed;
}
#endif
