#ifdef DIVINUS_WEBRTC
#include "webrtc.h"
#include "fmt/bitbuf.h"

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
    bool answered, open, synced;
    uint32_t base;
};
static struct viewer viewers[VIEWERS];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_bool refresh;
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

int webrtc_offer(const char *address, char token[WEBRTC_TOKEN], char sdp[WEBRTC_SDP])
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

    struct { unsigned char token[16]; uint32_t ssrc, base, sequence; } random;
    if (getrandom(&random, sizeof(random), 0) != sizeof(random)) return 503;
    struct viewer v = { .pc = -1, .track = -1, .base = random.base };
    for (unsigned i = 0; i < sizeof(random.token); i++)
        snprintf(v.token + 2*i, 3, "%02x", random.token[i]);

    rtcConfiguration config = { .bindAddress = address, .disableAutoNegotiation = true,
        .portRangeBegin = 53000, .portRangeEnd = 53003, .mtu = 1200 };
    rtcTrackInit track = { .direction = RTC_DIRECTION_SENDONLY, .codec = RTC_CODEC_H264,
        .payloadType = VIDEO_PT, .ssrc = random.ssrc, .mid = "0", .name = "divinus",
        .msid = "live", .trackId = "video",
        /* Baseline level 4.1, with FU-A for large AVC slices. */
        .profile = "profile-level-id=420029;packetization-mode=1;level-asymmetry-allowed=1" };
    rtcPacketizerInit packetizer = { .ssrc = track.ssrc, .cname = track.name,
        .payloadType = VIDEO_PT, .clockRate = 90000, .sequenceNumber = random.sequence,
        .timestamp = v.base, .maxFragmentSize = 1100, .nalSeparator = RTC_NAL_SEPARATOR_LENGTH };

    /* Build the offer outside the encoder lock so another viewer keeps playing. */
    v.pc = rtcCreatePeerConnection(&config);
    if (v.pc < 0) goto fail;
    v.track = rtcAddTrackEx(v.pc, &track);
    if (v.track < 0 || rtcSetH264Packetizer(v.track, &packetizer) < 0 ||
        rtcChainRtcpSrReporter(v.track) < 0 || rtcChainRtcpNackResponder(v.track, 256) < 0 ||
        rtcChainPliHandler(v.track, request_idr) < 0 || rtcSetLocalDescription(v.pc, "offer") < 0)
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
    bool active = false;
    pthread_mutex_lock(&lock);
    for (unsigned i = 0; i < VIEWERS; ++i) {
        struct viewer *v = &viewers[i];
        if (!v->token[0]) continue;
        if (v->answered && rtcIsOpen(v->track)) {
            if (!v->open) atomic_store(&refresh, true);
            v->open = active = true;
        } else if (v->open || rtcIsClosed(v->track) || seconds() >= v->deadline) {
            release(v);
        }
    }
    pthread_mutex_unlock(&lock);
    return active;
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
        if (!v->open || (!v->synced && !idr)) continue;
        if (idr && !key.buf) {
            if (!sps_len || !pps_len || put_u32_be(&key, sps_len) || put(&key, sps, sps_len) ||
                put_u32_be(&key, pps_len) || put(&key, pps, pps_len) || put(&key, sample, len))
                break;
            sample = key.buf;
            len = key.offset;
        }
        uint32_t timestamp = webrtc_ticks(v->base, pts_us);
        v->synced = rtcSetTrackRtpTimestamp(v->track, timestamp) == 0 &&
                    rtcSendMessage(v->track, sample, len) == 0;
        if (!v->synced) atomic_store(&refresh, true);
    }
    pthread_mutex_unlock(&lock);
    free(key.buf);
}

void webrtc_stop(void)
{
    if (!initialized) return;
    for (unsigned i = 0; i < VIEWERS; i++)
        if (viewers[i].token[0]) release(&viewers[i]);
    rtcCleanup();
    initialized = false;
}
#endif
