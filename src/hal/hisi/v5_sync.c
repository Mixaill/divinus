/* Opt-in one-shot trace. VPSS0 feeds VENC0. Retain the nearest encoded
 * access unit, including its original PTS. It may depend on earlier frames. */
#ifdef DIVINUS_HISI_V5
#include "../../app_config.h"
#include "v5_sync.h"
#include "v5_controls.h"
#include "v5_snapshot.h"
#include "v5_hal.h"
#include "ss_mpi_vpss.h"
#include <pthread.h>
#include <stdatomic.h>

enum { CAPACITY = 8 * 1024 * 1024 };
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_bool armed;
static struct v5_companions *record;
static td_u64 target, encoded;
static bool crossed;

/* B040 can return a VI dump after the next frame has already started.
 * Keep timestamped queries only while a one-shot capture is waiting. */
enum { HISTORY = 16 };
static struct v5_reading readings[HISTORY];

static void *poll_isp(void *arg)
{
    unsigned next = 0;
    unsigned interval = 1000000 / v5_sensor_fps() / 4;
    while (atomic_load(&armed)) {
        struct v5_reading r;
        if (!v5_measure(&r)) {
            pthread_mutex_lock(&lock);
            if (target) {
                pthread_mutex_unlock(&lock);
                break;
            }
            readings[next++ % HISTORY] = r;
            pthread_mutex_unlock(&lock);
        }
        usleep(interval > 10000 ? 10000 : interval);
    }
    return NULL;
}

static bool in_frame(const struct v5_reading *r, td_u64 pts, unsigned period)
{
    return r->start >= pts && r->end >= r->start && r->end - pts <= period;
}

static td_u64 distance(td_u64 a, td_u64 b)
{
    return a > b ? a-b : b-a;
}

void v5_sync_video(const hal_vidstream *frame)
{
    if (!atomic_load(&armed)) return;
    pthread_mutex_lock(&lock);
    if (!record || crossed) goto done;
    td_u64 pts = frame->pack[0].timestamp;
    if (!pts) goto done;
    if (target && pts >= target) crossed = true;
    if (target && encoded && distance(encoded, target) <= distance(pts, target)) goto done;
    unsigned size = 0;
    for (unsigned i = 0; i < frame->count; i++) {
        if (frame->pack[i].length > CAPACITY - size) goto done;
        size += frame->pack[i].length;
    }
    unsigned char *p = record->hevc;
    for (unsigned i = 0; i < frame->count; i++) {
        memcpy(p, frame->pack[i].data, frame->pack[i].length);
        p += frame->pack[i].length;
    }
    record->hevc_size = size;
    encoded = pts;
done:
    pthread_mutex_unlock(&lock);
}

static int sample(struct v5_companions *extra, td_u64 pts)
{
    if (!pts) return -1;
    struct v5_reading actual = {0};
    unsigned period = 1000000 / v5_sensor_fps();
    pthread_mutex_lock(&lock);
    target = pts;
    crossed = encoded >= target;
    for (unsigned i = 0; i < HISTORY; ++i)
        if (in_frame(&readings[i], pts, period) && readings[i].end > actual.end)
            actual = readings[i];
    pthread_mutex_unlock(&lock);
    if (!actual.end && (v5_measure(&actual) || !in_frame(&actual, pts, period))) return -1;
    unsigned long long yuv = 0;
    if (v5_copy_yuv_pts(0, extra->nv21, extra->width, extra->height, &yuv, pts) || !yuv) return -1;
    for (int i = 0; i < 500; i++) {
        pthread_mutex_lock(&lock);
        bool ready = crossed && encoded && extra->hevc_size;
        int n = 0;
        if (ready) {
            n = snprintf(extra->metadata, sizeof(extra->metadata),
                ",\"sync\":{\"fps\":%u,\"width\":%u,\"height\":%u,\"nv21_pts\":%llu,"
                "\"hevc_pts\":%llu,\"hevc_bytes\":%u,\"actual\":%s}",
                v5_sensor_fps(), extra->width, extra->height, yuv,
                (unsigned long long)encoded, extra->hevc_size, actual.json);
        }
        pthread_mutex_unlock(&lock);
        if (ready) return n > 0 && (size_t)n < sizeof(extra->metadata) ? 0 : -1;
        usleep(4000);
    }
    return -1;
}

/* Called with the encoder configuration locked. The video thread never
 * waits for that lock while handing us a packet. */
int v5_sync_capture(int dir, const v5_profile *profile)
{
    ot_vpss_chn_attr saved;
    if (!app_config.mp4_codecH265 || app_config.mp4_fps != v5_sensor_fps() ||
        ss_mpi_vpss_get_chn_attr(0, 0, &saved)) return -1;
    struct v5_companions extra = {.width = saved.width, .height = saved.height, .sample = sample};
    if (!extra.width || !extra.height || extra.width > 3840 || extra.height > 2160 ||
        ((extra.width | extra.height) & 1)) return -1;
    int rc = -1;
    extra.nv21 = malloc(extra.width * extra.height * 3 / 2);
    extra.hevc = malloc(CAPACITY);
    ot_vpss_chn_attr ch = saved;
    ch.depth = 1;
    if (extra.nv21 && extra.hevc && !ss_mpi_vpss_set_chn_attr(0, 0, &ch)) {
        pthread_mutex_lock(&lock);
        memset(readings, 0, sizeof(readings));
        record = &extra;
        target = encoded = 0;
        crossed = false;
        atomic_store(&armed, true);
        pthread_mutex_unlock(&lock);
        pthread_t sampler;
        bool started = !pthread_create(&sampler, NULL, poll_isp, NULL);
        if (started) rc = v5_raw_bundle(dir, profile, profile->width, profile->height, &extra);
        pthread_mutex_lock(&lock);
        atomic_store(&armed, false);
        record = NULL;
        pthread_mutex_unlock(&lock);
        if (started) pthread_join(sampler, NULL);
        if (ss_mpi_vpss_set_chn_attr(0, 0, &saved)) rc = -1;
    }
    free(extra.nv21);
    free(extra.hevc);
    return rc;
}
#endif
