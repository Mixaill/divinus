#ifdef DIVINUS_HISI_V5
#include "v5_hal.h"
#include "v5_mjpeg.h"
#include "../../server.h"
#include "v5_snapshot.h"
#include "ss_mpi_vpss.h"

/* Use channel 1 for the HTTP preview. A slow browser must never hold
 * the main encoder's stream buffer or take its place in the poll loop. */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static bool scaled;
static bool mirror, flip;

static int set_output(bool m, bool f)
{
    ot_vpss_chn_attr ch = {
        .width = app_config.mjpeg_width, .height = app_config.mjpeg_height,
        .mirror_en = m, .flip_en = f, .chn_mode = OT_VPSS_CHN_MODE_USER,
        .pixel_format = OT_PIXEL_FORMAT_YVU_SEMIPLANAR_420,
        .dynamic_range = OT_DYNAMIC_RANGE_SDR8, .video_format = OT_VIDEO_FORMAT_LINEAR,
        .compress_mode = OT_COMPRESS_MODE_NONE, .depth = 1,
        .frame_rate = {v5_sensor_fps(), app_config.mjpeg_fps}
    };
    return ss_mpi_vpss_set_chn_attr(0, 1, &ch);
}

int v5_mjpeg_orientation(bool m, bool f)
{
    pthread_mutex_lock(&lock);
    int rc = scaled ? set_output(m, f) : 0;
    if (!rc) {
        mirror = m;
        flip = f;
    }
    pthread_mutex_unlock(&lock);
    return rc;
}

static bool start(void)
{
    pthread_mutex_lock(&lock);
    if (!set_output(mirror, flip) && !ss_mpi_vpss_enable_chn(0, 1)) scaled = true;
    pthread_mutex_unlock(&lock);
    return scaled;
}

static void stop(void)
{
    pthread_mutex_lock(&lock);
    if (scaled && ss_mpi_vpss_disable_chn(0, 1))
        HAL_DANGER("mjpeg", "Failed to disable scaling\n");
    scaled = false;
    pthread_mutex_unlock(&lock);
}

/* No second VENC is needed. VPSS scales and rate-limits its own output.
 * Acquire only while a browser is connected, compress once for all viewers. */
void *v5_mjpeg_run(void *arg)
{
    (void)arg;
    const unsigned w = app_config.mjpeg_width, h = app_config.mjpeg_height;
    const unsigned target = app_config.mjpeg_bitrate * 125 / app_config.mjpeg_fps;
    unsigned quality = app_config.mjpeg_qfactor;
    while (keepRunning) {
        if (!any_http_mjpeg()) {
            usleep(100000);
            continue;
        }
        unsigned char *buf = malloc(w * h * 3 / 2);
        bool failed = !buf || !start();
        while (!failed && keepRunning && any_http_mjpeg()) {
            hal_jpegdata jpeg = {0};
            if (v5_copy_yuv(1, buf, w, h) ||
                v5_snapshot_encode(buf, w, h, w, h, quality, 0, &jpeg)) {
                failed = true;
                break;
            }
            send_mjpeg_to_client(1, (char *)jpeg.data, jpeg.jpegSize);
            if (app_config.mjpeg_mode != HAL_VIDMODE_QP) {
                unsigned ceiling = app_config.mjpeg_mode == HAL_VIDMODE_CBR ?
                                   99 : app_config.mjpeg_qfactor;
                if (jpeg.jpegSize > target * 11 / 10 && quality > 1)
                    quality -= quality > 5 ? 5 : 1;
                else if (jpeg.jpegSize < target * 9 / 10 && quality < ceiling) ++quality;
            }
            free(jpeg.data);
        }
        free(buf);
        stop();
        if (failed) {
            HAL_DANGER("mjpeg", "Preview interrupted, closing HTTP clients\n");
            close_mjpeg_clients();
        }
    }
    return NULL;
}
#endif
