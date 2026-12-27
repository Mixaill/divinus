/* Hi3519DV500 OT audio input. Only load the optional SDK when requested. */
#ifdef DIVINUS_HISI_V5
#include "../globals.h"
#include <dlfcn.h>
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include "ss_mpi_audio.h"
#include "ot_acodec.h"
#include "v5_hal.h"

#define AUDIO_API(X) \
    X(audio_init) X(audio_exit) X(ai_set_pub_attr) X(ai_clr_pub_attr) \
    X(ai_enable) X(ai_disable) X(ai_set_chn_param) X(ai_enable_chn) \
    X(ai_disable_chn) X(ai_get_frame) X(ai_release_frame)

static struct {
    void *lib[4];
#define DECLARE(name) __typeof__(&ss_mpi_##name) name;
    AUDIO_API(DECLARE)
#undef DECLARE
    int initialized, configured, enabled, capturing;
    float gain;
    int (*deliver)(hal_audframe *);
} ai;

void v5_audio_deinit(void)
{
    if (ai.capturing) ai.ai_disable_chn(0, 0);
    if (ai.enabled) ai.ai_disable(0);
    if (ai.configured) ai.ai_clr_pub_attr(0);
    if (ai.initialized) ai.audio_exit();
    for (int i = 3; i >= 0; --i)
        if (ai.lib[i]) dlclose(ai.lib[i]);
    memset(&ai, 0, sizeof(ai));
}

static int load_audio(void)
{
    const char *names[] = {"libvoice_engine.so", "libdnvqe.so", "libupvqe.so",
                           "libss_mpi_audio.so"};
    for (int i = 0; i < 4; ++i) {
        ai.lib[i] = dlopen(names[i], RTLD_NOW | RTLD_GLOBAL);
        if (!ai.lib[i]) goto error;
    }
#define LOAD(name) if (!(ai.name = dlsym(ai.lib[3], "ss_mpi_" #name))) goto error;
    AUDIO_API(LOAD)
#undef LOAD
    return 0;
error:
    fprintf(stderr, "[v5] Audio SDK: %s\n", dlerror());
    return -1;
}

int v5_audio_init(unsigned rate, int gain, int (*deliver)(hal_audframe *))
{
    unsigned fs, input = OT_ACODEC_MIXER_IN0;
    if (!deliver || ai.lib[0] || gain < -60 || gain > 30) return -1;
    switch (rate) {
        case 8000: fs = OT_ACODEC_FS_8000; break;
        case 16000: fs = OT_ACODEC_FS_16000; break;
        case 24000: fs = OT_ACODEC_FS_24000; break;
        case 32000: fs = OT_ACODEC_FS_32000; break;
        case 48000: fs = OT_ACODEC_FS_48000; break;
        default: return -1;
    }
    ot_aio_attr attr = {
        .sample_rate = rate, .bit_width = OT_AUDIO_BIT_WIDTH_16,
        .work_mode = OT_AIO_MODE_I2S_MASTER, .snd_mode = OT_AUDIO_SOUND_MODE_MONO,
        .frame_num = 8, .point_num_per_frame = rate / (rate > 24000 ? 100 : 50),
        .chn_cnt = 1, .i2s_type = OT_AIO_I2STYPE_INNERCODEC
    };
    ot_ai_chn_param param = {.usr_frame_depth = 4};
    if (load_audio() || ai.audio_init()) goto fail;
    ai.initialized = 1;
    int fd = open("/dev/acodec", O_RDWR | O_CLOEXEC);
    if (fd < 0) goto fail;
    int failed = ioctl(fd, OT_ACODEC_SET_I2S1_FS, &fs) ||
                 ioctl(fd, OT_ACODEC_SET_MIXER_MIC, &input);
    close(fd);
    if (failed || ai.ai_set_pub_attr(0, &attr)) goto fail;
    ai.configured = 1;
    if (ai.ai_enable(0)) goto fail;
    ai.enabled = 1;
    if (ai.ai_set_chn_param(0, 0, &param) || ai.ai_enable_chn(0, 0)) goto fail;
    ai.capturing = 1;
    ai.gain = powf(10.f, gain / 20.f);
    ai.deliver = deliver;
    return 0;
fail:
    v5_audio_deinit();
    return -1;
}

void *v5_audio_thread(void *unused)
{
    int16_t pcm[480];
    while (keepRunning && audioOn) {
        ot_audio_frame frame = {0};
        ot_aec_frame echo = {0};
        if (ai.ai_get_frame(0, 0, &frame, &echo, 200)) {
            usleep(10000);
            continue;
        }
        if (frame.virt_addr[0] && frame.len && !(frame.len & 1) &&
            frame.len <= sizeof(pcm) && frame.bit_width == OT_AUDIO_BIT_WIDTH_16 &&
            frame.snd_mode == OT_AUDIO_SOUND_MODE_MONO) {
            memcpy(pcm, frame.virt_addr[0], frame.len);
            for (unsigned i = 0; i < frame.len / 2; ++i) {
                float v = pcm[i] * ai.gain;
                pcm[i] = v < -32768 ? -32768 : v > 32767 ? 32767 : (int16_t)v;
            }
            hal_audframe out = {
                .channelCnt = 1, .data = {(unsigned char *)pcm}, .length = {frame.len},
                .seq = frame.seq, .timestamp = frame.time_stamp
            };
            ai.deliver(&out);
        }
        if (ai.ai_release_frame(0, 0, &frame, &echo)) {
            fprintf(stderr, "[v5] Cannot release AI frame\n");
            break;
        }
    }
    return NULL;
}
#endif
