#ifdef DIVINUS_HISI_V5
#include "v5_hal.h"
#include "v5_hls.h"
#include "../../webrtc.h"
#include "../../fmt/moov.h"
#include "../../fmt/moof.h"
#include "../../server.h"
#include "ss_mpi_sys_bind.h"
#include "ss_mpi_venc.h"
#include "ss_mpi_vpss.h"

/* Allow a burst without reserving the worst case for every cached GOP.
 * Publish up to five segments and retain older ones for slow readers. */
enum { WINDOW = 5, SLOTS = WINDOW * 2, MAX_BYTES = 6 * 1024 * 1024,
       CACHE_BYTES = 24 * 1024 * 1024 };
static const ot_mpp_chn output = {OT_ID_VPSS, 0, 2};
static const ot_mpp_chn encoder = {OT_ID_VENC, 0, 1};
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ready = PTHREAD_COND_INITIALIZER;
static bool scaled, created, receiving, bound, mirror, flip;
static struct BitBuf init, segments[SLOTS];
static unsigned sequence, available, cached;
static time_t expires, last_publish;

static time_t now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec;
}

/* The sensor rate is fixed for the lifetime of the pipeline. Match the
 * GOP and fragment duration to the actual input, including 25 Hz INIs. */
unsigned v5_preview_fps(void)
{
    unsigned fps = v5_sensor_fps();
    return fps < HLS_MAX_FPS ? fps : HLS_MAX_FPS;
}

static int set_output(bool m, bool f)
{
    ot_vpss_chn_attr ch = {
        .width = HLS_WIDTH, .height = HLS_HEIGHT,
        .mirror_en = m, .flip_en = f, .chn_mode = OT_VPSS_CHN_MODE_USER,
        .pixel_format = OT_PIXEL_FORMAT_YVU_SEMIPLANAR_420,
        .dynamic_range = OT_DYNAMIC_RANGE_SDR8, .video_format = OT_VIDEO_FORMAT_LINEAR,
        .compress_mode = OT_COMPRESS_MODE_NONE,
        .frame_rate = {v5_sensor_fps(), v5_preview_fps()}
    };
    return ss_mpi_vpss_set_chn_attr(0, 2, &ch);
}

int v5_hls_orientation(bool m, bool f)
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

#define CALL(fn) do { int rc = (fn); if (rc) { \
    HAL_DANGER("hls", "%s failed (%#x)\n", #fn, (unsigned)rc); return -1; \
} } while (0)

static int start(void)
{
    unsigned fps = v5_preview_fps();
    ot_venc_chn_attr attr = {
        .venc_attr = { .type = OT_PT_H264, .max_pic_width = HLS_WIDTH,
            .max_pic_height = HLS_HEIGHT, .buf_size = HLS_WIDTH * HLS_HEIGHT,
#ifdef DIVINUS_WEBRTC
            .profile = 0, /* WebRTC Baseline, no B frames */
#else
            .profile = 1,
#endif
            .h264_attr.frame_buf_ratio = 100,
            .pic_width = HLS_WIDTH, .pic_height = HLS_HEIGHT, .is_by_frame = TD_TRUE },
        .rc_attr = { .rc_mode = OT_VENC_RC_MODE_H264_VBR,
            .h264_vbr = { .gop = fps, .stats_time = 2,
                .src_frame_rate = fps, .dst_frame_rate = fps,
                .max_bit_rate = HLS_KBPS } },
        .gop_attr = { .gop_mode = OT_VENC_GOP_MODE_NORMAL_P, .normal_p.ip_qp_delta = 2 }
    };
    CALL(set_output(mirror, flip));
    CALL(ss_mpi_vpss_enable_chn(0, 2));
    scaled = true;
    CALL(ss_mpi_venc_create_chn(1, &attr));
    created = true;
    ot_venc_start_param param = {.recv_pic_num = -1};
    CALL(ss_mpi_venc_start_chn(1, &param));
    receiving = true;
    CALL(ss_mpi_sys_bind(&output, &encoder));
    bound = true;
    return ss_mpi_venc_get_fd(1);
}

static void stop(void)
{
    if (bound && ss_mpi_sys_unbind(&output, &encoder))
        HAL_DANGER("hls", "Failed to unbind preview\n");
    if (receiving && ss_mpi_venc_stop_chn(1))
        HAL_DANGER("hls", "Failed to stop preview\n");
    if (created && ss_mpi_venc_destroy_chn(1))
        HAL_DANGER("hls", "Failed to destroy preview\n");
    if (scaled && ss_mpi_vpss_disable_chn(0, 2))
        HAL_DANGER("hls", "Failed to disable scaling\n");
    bound = receiving = created = scaled = false;
}

/* The preview codec, parameter sets and one-second time base are fixed.
 * A short VENC interruption must not evict fragments already advertised
 * to a player. Bound retries when no new segment can be published. */
static bool finish_session(bool interrupted)
{
    time_t t = now();
    if (interrupted && available && t < expires && t - last_publish < WINDOW)
        return true;
    free(init.buf);
    init = (struct BitBuf){0};
    for (unsigned i = 0; i < SLOTS; ++i) {
        free(segments[i].buf);
        segments[i] = (struct BitBuf){0};
    }
    available = cached = 0;
    expires = last_publish = 0;
    pthread_cond_broadcast(&ready);
    return false;
}

struct mux {
    char sps[256], pps[256];
    unsigned sps_len, pps_len, frames;
#ifdef DIVINUS_WEBRTC
    bool rtc_only, need_idr;
    unsigned since_idr;
#endif
    struct BitBuf data;
    struct SampleInfo samples[HLS_MAX_FPS];
};

/* A VENC pack can contain several NALs. Store one length-prefixed sample
 * per picture, moving the parameter sets to the initialization segment. */
static int append(struct mux *m, const unsigned char *buf, unsigned len, bool *idr)
{
    unsigned off = nal_find_startcode(buf, 0, len);
    if (off == len) return -1;
    while (off < len) {
        unsigned start = off + (buf[off + 2] == 1 ? 3 : 4);
        off = nal_find_startcode(buf, start, len);
        unsigned size = off - start;
        if (!size) return -1;
        const char *nal = (const char *)buf + start;
        unsigned type = nal[0] & 31;
        if (type == NalUnitType_SPS) {
            if (size < 4 || size > sizeof(m->sps)) return -1;
            memcpy(m->sps, nal, m->sps_len = size);
            /* B040 still signals Level 4.1 at 1080p60. Match the SDP in
             * the private SPS used by both WebRTC and the HLS init segment. */
            if (v5_preview_fps() > 30 && m->sps[3] == 41) m->sps[3] = 42;
        } else if (type == NalUnitType_PPS) {
            if (size > sizeof(m->pps)) return -1;
            memcpy(m->pps, nal, m->pps_len = size);
        } else if (type == NalUnitType_CodedSliceNonIdr || type == NalUnitType_CodedSliceIdr) {
            if (type == NalUnitType_CodedSliceIdr) *idr = true;
            if (size > MAX_BYTES - 4 || m->data.offset > MAX_BYTES - 4 - size)
                return 1; /* Skip this GOP without discarding the playlist. */
            if (put_u32_be(&m->data, size) || put(&m->data, nal, size)) return -1;
        }
    }
    return 0;
}

static int publish(struct mux *m)
{
    struct MoofPositions pos;
    struct BitBuf fragment = {0};
    unsigned bytes = m->data.offset;
    /* Each published GOP is one second. A new VENC session must not reset
     * decode time while media sequence numbers continue increasing. */
    uint64_t ticks = (uint64_t)sequence * 90000;
    if (write_moof(&pos, &fragment, sequence + 1, 0, ticks, 90000 / v5_preview_fps(),
                   m->samples, m->frames, NULL, 0) ||
        put_u32_be(&fragment, bytes + 8) || put_str4(&fragment, "mdat") ||
        put(&fragment, m->data.buf, bytes)) {
        free(fragment.buf);
        return -1;
    }
    pthread_mutex_lock(&lock);
    if (!available) {
        struct MoovInfo info = {
            .width = HLS_WIDTH, .height = HLS_HEIGHT, .timescale = 90000,
            .horizontal_resolution = 0x00480000, .vertical_resolution = 0x00480000,
            .sps = m->sps, .sps_length = m->sps_len, .pps = m->pps, .pps_length = m->pps_len,
            .profile_idc = m->sps[1], .level_idc = m->sps[3]
        };
        if (!m->sps_len || !m->pps_len || write_header(&init, &info)) {
            pthread_mutex_unlock(&lock);
            free(fragment.buf);
            return -1;
        }
    }
    while (available && (available == SLOTS || cached + fragment.size > CACHE_BYTES)) {
        struct BitBuf *old = &segments[(sequence - available) % SLOTS];
        cached -= old->size;
        free(old->buf);
        *old = (struct BitBuf){0};
        --available;
    }
    segments[sequence++ % SLOTS] = fragment;
    cached += fragment.size;
    ++available;
    last_publish = now();
    pthread_cond_broadcast(&ready);
    pthread_mutex_unlock(&lock);
    m->frames = m->data.offset = 0;
    return 0;
}

static int read_frame(struct mux *m)
{
    ot_venc_chn_status status;
    ot_venc_pack pack[64];
    CALL(ss_mpi_venc_query_status(1, &status));
    if (!status.cur_packs) return 0;
    if (status.cur_packs > 64) return -1;
    ot_venc_stream stream = {.pack = pack, .pack_cnt = status.cur_packs};
    CALL(ss_mpi_venc_get_stream(1, &stream, 500));
#ifdef DIVINUS_WEBRTC
    uint64_t pts = stream.pack_cnt ? pack[0].pts : 0;
#endif
    bool idr = false;
    int result = 0;
    unsigned start = m->data.offset;
    for (unsigned i = 0; i < stream.pack_cnt; i++) {
        const ot_venc_pack *p = &pack[i];
        result = !p->addr || p->offset >= p->len ? -1 :
            append(m, p->addr + p->offset, p->len - p->offset, &idr);
        if (result) break;
    }
    CALL(ss_mpi_venc_release_stream(1, &stream));
    if (result > 0) {
        HAL_WARNING("hls", "Skipping oversized GOP after %u frames (%u bytes)\n",
                    m->frames, m->data.offset);
        m->frames = m->data.offset = 0;
        CALL(ss_mpi_venc_request_idr(1, TD_TRUE));
        return 0;
    }
    if (result < 0) return -1;
    if (m->data.offset == start) return 0; /* parameter sets only */
#ifdef DIVINUS_WEBRTC
    webrtc_video(pts, idr, m->sps, m->sps_len, m->pps, m->pps_len,
                 m->data.buf + start, m->data.offset - start);
    if (idr) {
        m->since_idr = 0;
        m->need_idr = false;
    } else if (m->since_idr < v5_preview_fps()) ++m->since_idr;
    if (m->rtc_only) {
        m->data.offset = 0;
        return 0;
    }
#endif
    if (!m->frames && !idr) {
        m->data.offset = 0;
        return 0;
    }
    /* Keep the GOP exactly one second even at rates such as 59 Hz. */
    unsigned fps = v5_preview_fps(), i = m->frames++;
    m->samples[i] = (struct SampleInfo){
        .size = m->data.offset - start, .flags = idr ? 0 : 65536,
        .duration = (i + 1) * 90000 / fps - i * 90000 / fps
    };
    return m->frames == fps ? publish(m) : 0;
}

/* Keep one hardware AVC channel. WebRTC consumes individual pictures, and
 * the HLS playlist retains its independent idle timeout and GOP boundaries. */
static bool preview_needed(void)
{
#ifdef DIVINUS_WEBRTC
    if (webrtc_poll()) return true;
#endif
    return now() < expires;
}

void *v5_hls_run(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&lock);
    while (keepRunning) {
        if (!preview_needed()) {
            if (available) finish_session(false);
            pthread_mutex_unlock(&lock);
            usleep(20000);
            pthread_mutex_lock(&lock);
            continue;
        }
        struct mux mux = {0};
        struct pollfd fd = { .fd = start(), .events = POLLIN };
        while (fd.fd >= 0 && keepRunning && preview_needed()) {
#ifdef DIVINUS_WEBRTC
            /* A playlist needs full one-second GOPs. Release expired fragments
             * and avoid building any MP4 boxes during WebRTC-only viewing. */
            bool hls = now() < expires;
            bool join_hls = mux.rtc_only && hls;
            mux.rtc_only = !hls;
            if (mux.rtc_only) {
                if (expires) finish_session(false);
                mux.frames = mux.data.offset = 0;
            }
            /* Coalesce PLI bursts. A fresh encoder already starts with an IDR. */
            if (webrtc_needs_idr()) mux.need_idr = true;
            if (join_hls || (mux.need_idr && mux.rtc_only && mux.since_idr >= v5_preview_fps() / 5)) {
                if (ss_mpi_venc_request_idr(1, TD_TRUE))
                    HAL_WARNING("hls", "Cannot refresh preview, waiting for next IDR\n");
                mux.need_idr = false;
            }
#endif
            pthread_mutex_unlock(&lock);
            int rc = poll(&fd, 1, 2500);
            bool failed = rc < 0 && errno == EINTR ? false :
                rc <= 0 || !(fd.revents & POLLIN) || read_frame(&mux);
            pthread_mutex_lock(&lock);
            if (failed) {
                HAL_DANGER("hls", "AVC preview interrupted after %u frames\n", mux.frames);
                break;
            }
        }
        free(mux.data.buf);
        stop();
        if (finish_session(keepRunning && fd.fd >= 0) || preview_needed()) {
            pthread_mutex_unlock(&lock);
            usleep(100000);
            pthread_mutex_lock(&lock);
        }
    }
    if (available) finish_session(false);
    pthread_mutex_unlock(&lock);
    return NULL;
}

static int playlist(struct BitBuf *body)
{
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 5;
    expires = now() + 15;
    while (keepRunning && expires && !available)
        if (pthread_cond_timedwait(&ready, &lock, &deadline)) break;
    if (!available) return 503;
    char text[512];
    unsigned first = sequence - (available > WINDOW ? WINDOW : available);
    int len = snprintf(text, sizeof(text),
        "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:1\n"
        "#EXT-X-INDEPENDENT-SEGMENTS\n#EXT-X-MEDIA-SEQUENCE:%u\n"
        "#EXT-X-MAP:URI=\"/hls/init.mp4\"\n", first);
    for (unsigned i = first; i < sequence; ++i)
        len += snprintf(text + len, sizeof(text) - len, "#EXTINF:1.000,\n/hls/%u.m4s\n", i);
    return put(body, text, len) ? 503 : 0;
}

/* Return a private copy. Socket backpressure never holds the encoder. */
int v5_hls_get(const char *uri, struct BitBuf *body, const char **mime)
{
    int rc = 404;
    pthread_mutex_lock(&lock);
    if (!strcmp(uri, "/live.m3u8")) {
        *mime = "application/vnd.apple.mpegurl";
        rc = playlist(body);
    } else if (available) {
        const struct BitBuf *part = NULL;
        if (!strcmp(uri, "/hls/init.mp4")) {
            part = &init;
        } else if (!strncmp(uri, "/hls/", 5) && uri[5] >= '0' && uri[5] <= '9') {
            char *end;
            unsigned long i = strtoul(uri + 5, &end, 10);
            if (!strcmp(end, ".m4s") && i >= sequence - available && i < sequence)
                part = &segments[i % SLOTS];
        }
        *mime = "video/mp4";
        if (part) rc = put(body, part->buf, part->offset) ? 503 : 0;
    }
    pthread_mutex_unlock(&lock);
    return rc;
}
#endif
