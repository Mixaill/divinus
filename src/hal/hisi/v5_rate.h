#pragma once

#include "../../app_config.h"
#include "ot_common_rc.h"

/* B040 aliases the corresponding AVC/HEVC control structures. Select the
 * right union member for each codec, including during live readback. */
static const char *const v5_rate_name[] = {"CBR", "VBR", "QP", "ABR", "AVBR"};

static ot_venc_rc_attr v5_rate_config(const struct AppConfig *cfg)
{
    bool hevc = cfg->mp4_codecH265;
    unsigned gop = cfg->mp4_gop, fps = cfg->mp4_fps, kbps = cfg->mp4_bitrate;
    ot_venc_rc_attr rc = {0};
#define SET_MODE(mode, field, ...) do { \
    rc.rc_mode = hevc ? OT_VENC_RC_MODE_H265_##mode : OT_VENC_RC_MODE_H264_##mode; \
    ot_venc_h264_##field r = { .gop = gop, .src_frame_rate = fps, \
        .dst_frame_rate = fps, __VA_ARGS__ }; \
    if (hevc) rc.h265_##field = r; else rc.h264_##field = r; \
} while (0)
    switch (cfg->mp4_mode) {
        case HAL_VIDMODE_CBR:
            SET_MODE(CBR, cbr, .stats_time = 2, .bit_rate = kbps);
            break;
        case HAL_VIDMODE_VBR:
            SET_MODE(VBR, vbr, .stats_time = 2, .max_bit_rate = kbps);
            break;
        case HAL_VIDMODE_QP:
            SET_MODE(FIXQP, fixqp, .i_qp = 26, .p_qp = 28, .b_qp = 30);
            break;
        case HAL_VIDMODE_ABR:
            SET_MODE(ABR, abr, .stats_time = 2, .bit_rate = kbps, .vbv_buf_delay = 50);
            break;
        case HAL_VIDMODE_AVBR:
            SET_MODE(AVBR, avbr, .stats_time = 2, .max_bit_rate = kbps);
            break;
    }
#undef SET_MODE
    return rc;
}

struct v5_rate {
    td_u32 *gop, *kbps;
};

static struct v5_rate v5_rate_fields(ot_venc_rc_attr *rc)
{
#define FIELDS(mode, field, rate) \
    case OT_VENC_RC_MODE_H264_##mode: \
        return (struct v5_rate){&rc->h264_##field.gop, &rc->h264_##field.rate}; \
    case OT_VENC_RC_MODE_H265_##mode: \
        return (struct v5_rate){&rc->h265_##field.gop, &rc->h265_##field.rate}
    switch (rc->rc_mode) {
        FIELDS(CBR, cbr, bit_rate);
        FIELDS(VBR, vbr, max_bit_rate);
        FIELDS(ABR, abr, bit_rate);
        FIELDS(AVBR, avbr, max_bit_rate);
        case OT_VENC_RC_MODE_H264_FIXQP: return (struct v5_rate){&rc->h264_fixqp.gop, NULL};
        case OT_VENC_RC_MODE_H265_FIXQP: return (struct v5_rate){&rc->h265_fixqp.gop, NULL};
        default: return (struct v5_rate){0};
    }
#undef FIELDS
}

static bool v5_rate_matches(ot_venc_rc_attr *rc, unsigned gop, unsigned kbps)
{
    struct v5_rate r = v5_rate_fields(rc);
    return r.gop && *r.gop == gop && (!r.kbps || *r.kbps == kbps);
}
