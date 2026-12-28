#ifdef DIVINUS_WEBRTC
#include "webrtc.h"
#include "fmt/bitbuf.h"
#include "fmt/nal.h"

#include <pthread.h>
#include <rtc/rtc.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <time.h>
#include <unistd.h>

/* Direct, video-only LAN preview. Never accept remote candidate addresses
 * through HTTP. ICE learns the peer from the browser's connectivity checks. */
enum { VIEWERS = 2, VIDEO_PT = 102, SETUP_TIMEOUT = 12 };
struct viewer {
    int pc, track;
    char token[WEBRTC_TOKEN];
    time_t deadline;
    bool answered, open, synced, hevc;
    uint32_t base;
};
static struct viewer viewers[VIEWERS];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_bool refresh, hevc_refresh, hevc_active;

/* Main-channel delivery must never wait for SRTP or a slow browser. One
 * picture can wait while another is being sent. No MPP pointers escape. */
struct picture {
    struct BitBuf data;
    uint64_t pts;
    bool idr;
};
static struct picture pending;
static pthread_cond_t ready = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t queue_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t sender;
static bool started, stopping, resync;
static void *send_hevc(void *unused);

static bool initialized;

static time_t seconds(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec;
}

static void request_idr(int track, void *ptr)
{
    (void)track;
    (void)ptr;
    atomic_store(&refresh, true);
}

static void request_hevc_idr(int track, void *ptr)
{
    (void)track;
    (void)ptr;
    atomic_store(&hevc_refresh, true);
}

bool webrtc_hevc_needs_idr(uint64_t pts_us)
{
    /* Called only on VENC0. Bound forced keyframes during PLI bursts. */
    static uint64_t last;
    if (!atomic_load(&hevc_active) || pts_us - last < 200000 ||
        !atomic_exchange(&hevc_refresh, false)) return false;
    last = pts_us;
    return true;
}

bool webrtc_needs_idr(void)
{
    return atomic_exchange(&refresh, false);
}

static void release(struct viewer *v)
{
    if (v->track >= 0) rtcDeleteTrack(v->track);
    if (v->pc >= 0) rtcDeletePeerConnection(v->pc);
    *v = (struct viewer){0};
}

static struct viewer *lookup(const char *token)
{
    if (!token || strlen(token) != WEBRTC_TOKEN - 1) return NULL;
    for (unsigned i = 0; i < VIEWERS; i++)
        if (!strcmp(viewers[i].token, token)) return &viewers[i];
    return NULL;
}

int webrtc_offer(const char *address, bool hevc, unsigned preview_fps,
                 char token[WEBRTC_TOKEN], char sdp[WEBRTC_SDP])
{
    unsigned slot;
    pthread_mutex_lock(&lock);
    for (slot = 0; slot < VIEWERS && viewers[slot].token[0]; slot++);
    pthread_mutex_unlock(&lock);
    if (slot == VIEWERS) return 503;

    if (!initialized) {
        rtcInitLogger(RTC_LOG_ERROR, NULL);
        if (rtcSetThreadPoolSize(4) < 0 || !rtcPreload()) return 503;
        initialized = true;
    }

    if (hevc && !started) {
        if (pthread_create(&sender, NULL, send_hevc, NULL)) return 503;
        started = true;
    }

    struct { unsigned char token[16]; uint32_t ssrc, base, sequence; } random;
    if (getrandom(&random, sizeof(random), 0) != sizeof(random)) return 503;
    struct viewer v = { .pc = -1, .track = -1, .base = random.base, .hevc = hevc };
    for (unsigned i = 0; i < sizeof(random.token); i++)
        snprintf(v.token + 2*i, 3, "%02x", random.token[i]);

    rtcConfiguration config = { .bindAddress = address, .disableAutoNegotiation = true,
        .portRangeBegin = 53000, .portRangeEnd = 53003, .mtu = 1200 };
    /* 1920x1080 above 30 fps needs AVC Level 4.2. */
    const char *avc = preview_fps > 30 ?
        "profile-level-id=42002a;packetization-mode=1;level-asymmetry-allowed=1" :
        "profile-level-id=420029;packetization-mode=1;level-asymmetry-allowed=1";
    rtcTrackInit track = { .direction = RTC_DIRECTION_SENDONLY,
        .codec = hevc ? RTC_CODEC_H265 : RTC_CODEC_H264,
        .payloadType = VIDEO_PT, .ssrc = random.ssrc, .mid = "0", .name = "divinus",
        .msid = "live", .trackId = "video",
        .profile = hevc ? "profile-id=1;tier-flag=0;level-id=153;tx-mode=SRST" : avc };
    rtcPacketizerInit packetizer = { .ssrc = track.ssrc, .cname = track.name,
        .payloadType = VIDEO_PT, .clockRate = 90000, .sequenceNumber = random.sequence,
        .timestamp = v.base, .maxFragmentSize = 1100, .nalSeparator = RTC_NAL_SEPARATOR_LENGTH };

    /* Build the offer outside the encoder lock so another viewer keeps playing. */
    v.pc = rtcCreatePeerConnection(&config);
    if (v.pc < 0) goto fail;
    v.track = rtcAddTrackEx(v.pc, &track);
    if (v.track < 0) goto fail;
    int rc = hevc ? rtcSetH265Packetizer(v.track, &packetizer) :
                    rtcSetH264Packetizer(v.track, &packetizer);
    if (rc < 0 ||
        rtcChainRtcpSrReporter(v.track) < 0 ||
        rtcChainRtcpNackResponder(v.track, hevc ? 512 : 256) < 0 ||
        rtcChainPliHandler(v.track, hevc ? request_hevc_idr : request_idr) < 0 ||
        /* A 400 KiB IDR can overflow the UDP socket on a 100 Mbps link.
         * Match the 100 Hz DV500 timer. A 100 kB batch fits a typical
         * predicted picture without waiting for another timer tick. */
        (hevc && rtcChainPacingHandler(v.track, 80000000, 10) < 0) ||
        rtcSetLocalDescription(v.pc, "offer") < 0)
        goto fail;

    /* One bound IPv4 host candidate, no STUN server or trickle round trip. */
    for (unsigned i = 0; i < 250; i++) {
        if (rtcGetLocalDescription(v.pc, sdp, WEBRTC_SDP) > 0 && strstr(sdp, "a=candidate:")) {
            v.deadline = seconds() + SETUP_TIMEOUT;
            memcpy(token, v.token, sizeof(v.token));
            pthread_mutex_lock(&lock);
            viewers[slot] = v;
            pthread_mutex_unlock(&lock);
            return 0;
        }
        usleep(2000);
    }
fail:
    release(&v);
    return 503;
}

int webrtc_answer(const char *token, const char *sdp, uint32_t *base)
{
    const char *media = strstr(sdp, "\nm=video ");
    if (strncmp(sdp, "v=0", 3) || !media || strstr(sdp, "\nm=") != media ||
        strstr(media + 1, "\nm=") || strstr(sdp, "candidate:") ||
        !strstr(sdp, "a=recvonly") || !strstr(sdp, "a=fingerprint:sha-256 "))
        return 400;
    pthread_mutex_lock(&lock);
    struct viewer *v = lookup(token);
    int rc = 404;
    if (v && !v->answered) {
        if (rtcSetRemoteDescription(v->pc, sdp, "answer") < 0) {
            release(v);
            rc = 400;
        } else {
            *base = v->base;
            v->answered = true;
            rc = 0;
        }
    }
    pthread_mutex_unlock(&lock);
    return rc;
}

int webrtc_close(const char *token)
{
    pthread_mutex_lock(&lock);
    struct viewer *v = lookup(token);
    if (v) release(v);
    pthread_mutex_unlock(&lock);
    return v ? 0 : 404;
}

bool webrtc_poll(void)
{
    bool avc = false, hevc = false;
    pthread_mutex_lock(&lock);
    for (unsigned i = 0; i < VIEWERS; ++i) {
        struct viewer *v = &viewers[i];
        if (!v->token[0]) continue;
        if (v->answered && rtcIsOpen(v->track)) {
            if (!v->open) atomic_store(v->hevc ? &hevc_refresh : &refresh, true);
            v->open = true;
            if (v->hevc) hevc = true;
            else avc = true;
        } else if (v->open || rtcIsClosed(v->track) || seconds() >= v->deadline) {
            release(v);
        }
    }
    atomic_store(&hevc_active, hevc);
    pthread_mutex_unlock(&lock);
    return avc;
}

static void send_picture(struct viewer *v, uint64_t pts_us, const char *sample, unsigned len)
{
    uint32_t timestamp = webrtc_ticks(v->base, pts_us);
    v->synced = rtcSetTrackRtpTimestamp(v->track, timestamp) == 0 &&
                rtcSendMessage(v->track, sample, len) == 0;
    if (!v->synced) atomic_store(v->hevc ? &hevc_refresh : &refresh, true);
}

/* The encoder already produced length-prefixed NALs for fMP4. Include
 * parameter sets in the same RTP access unit as every random access point. */
void webrtc_video(uint64_t pts_us, bool idr, const char *sps, unsigned sps_len,
                  const char *pps, unsigned pps_len, const char *sample, unsigned len)
{
    struct BitBuf key = {0};
    pthread_mutex_lock(&lock);
    for (unsigned i = 0; i < VIEWERS; ++i) {
        struct viewer *v = &viewers[i];
        if (v->hevc || !v->open || (!v->synced && !idr)) continue;
        if (idr && !key.buf) {
            if (!sps_len || !pps_len || put_u32_be(&key, sps_len) || put(&key, sps, sps_len) ||
                put_u32_be(&key, pps_len) || put(&key, pps, pps_len) || put(&key, sample, len))
                break;
            sample = key.buf;
            len = key.offset;
        }
        send_picture(v, pts_us, sample, len);
    }
    pthread_mutex_unlock(&lock);
    free(key.buf);
}

/* B040 may group VPS/SPS/PPS, SEI and multiple slices in one pack. Keep
 * the parameter sets with the random access picture and one PTS per AU. */
static bool copy_hevc(struct picture *out, const hal_vidstream *frame)
{
    unsigned sets = 0;
    bool slice = false, idr = false;
    for (unsigned i = 0; i < frame->count; i++) {
        const hal_vidpack *p = &frame->pack[i];
        unsigned char *nal = p->data;
        size_t len = 0;
        while (!nal_split(p->data, &nal, &len, p->length)) {
            if (len < 2) return false;
            unsigned type = (nal[0] >> 1) & 63;
            if (type <= 31) {
                slice = true;
                if (type == 19 || type == 20) idr = true;
            } else if (type >= 32 && type <= 34) sets |= 1U << (type - 32);
            else continue;
            if (len + 4 + out->data.offset > 8U * 1024 * 1024 ||
                put_u32_be(&out->data, len) || put(&out->data, (const char *)nal, len))
                return false;
        }
    }
    if (!slice || (idr && sets != 7)) return false;
    out->pts = frame->pack[0].timestamp;
    out->idr = idr;
    return true;
}

void webrtc_hevc_frame(const hal_vidstream *frame)
{
    if (!atomic_load(&hevc_active)) return;
    pthread_mutex_lock(&queue_lock);
    if (pending.data.offset || !copy_hevc(&pending, frame)) {
        pending.data.offset = 0;
        resync = true;
        atomic_store(&hevc_refresh, true);
    } else if (resync && !pending.idr) {
        pending.data.offset = 0;
    } else {
        resync = false;
        pthread_cond_signal(&ready);
    }
    pthread_mutex_unlock(&queue_lock);
}

/* The libdatachannel C pacer has no queue limit. Admit up to 40 Mbps
 * over time with one MiB of burst credit for variable-size pictures.
 * Keep headroom for packetization and scheduling jitter. */
static bool admit_hevc(uint64_t *debt_until, uint64_t now_us, unsigned bytes)
{
    uint64_t start = *debt_until > now_us ? *debt_until : now_us;
    uint64_t end = start + (bytes + 4ULL) / 5;
    if (end - now_us > (1024 * 1024 + 4) / 5) return false;
    *debt_until = end;
    return true;
}

static void *send_hevc(void *unused)
{
    (void)unused;
    struct picture pic = {0};
    uint64_t debt_until = 0;
    pthread_mutex_lock(&queue_lock);
    while (!stopping) {
        while (!pending.data.offset && !stopping) pthread_cond_wait(&ready, &queue_lock);
        if (stopping) break;
        struct BitBuf spare = pic.data;
        pic = pending;
        pending.data = spare;
        pending.data.offset = 0;
        pthread_mutex_unlock(&queue_lock);
        pthread_mutex_lock(&lock);
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        uint64_t us = (uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
        bool admit = admit_hevc(&debt_until, us, pic.data.offset);
        for (unsigned i = 0; i < VIEWERS; i++) {
            struct viewer *v = &viewers[i];
            if (!v->hevc || !v->open) continue;
            if (!admit) v->synced = false;
            else if (v->synced || pic.idr)
                send_picture(v, pic.pts, pic.data.buf, pic.data.offset);
        }
        pthread_mutex_unlock(&lock);
        pthread_mutex_lock(&queue_lock);
    }
    pthread_mutex_unlock(&queue_lock);
    free(pic.data.buf);
    return NULL;
}

void webrtc_stop(void)
{
    if (!initialized) return;
    if (started) {
        pthread_mutex_lock(&queue_lock);
        stopping = true;
        pthread_cond_signal(&ready);
        pthread_mutex_unlock(&queue_lock);
        pthread_join(sender, NULL);
        started = stopping = resync = false;
        free(pending.data.buf);
        pending = (struct picture){0};
        atomic_store(&hevc_active, false);
        atomic_store(&hevc_refresh, false);
    }
    for (unsigned i = 0; i < VIEWERS; i++)
        if (viewers[i].token[0]) release(&viewers[i]);
    rtcCleanup();
    initialized = false;
}
#endif
