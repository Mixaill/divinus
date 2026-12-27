#ifdef DIVINUS_HISI_V5
#include "v5_region.h"
#include "../../app_config.h"
#include "ss_mpi_region.h"
#include <stdlib.h>
#include <string.h>

/* Attach ARGB1555 overlays to the main encoder. Keep the uncompressed
 * frames used for Bayer/ISP measurements and JPEG previews free of text. */
static const ot_mpp_chn dest = {OT_ID_VENC, 0, 0};
static struct layer {
    bool created, attached;
    unsigned width, height;
} layers[OT_RGN_VENC_MAX_OVERLAY_NUM];

int v5_region_remove(unsigned id)
{
    if (id >= OT_RGN_VENC_MAX_OVERLAY_NUM) return -1;
    struct layer *layer = &layers[id];
    if (layer->attached && ss_mpi_rgn_detach_from_chn(id, &dest)) return -1;
    layer->attached = false;
    if (layer->created && ss_mpi_rgn_destroy(id)) return -1;
    *layer = (struct layer){0};
    return 0;
}

void v5_region_stop(void)
{
    for (unsigned i = 0; i < OT_RGN_VENC_MAX_OVERLAY_NUM; ++i)
        if (v5_region_remove(i))
            HAL_DANGER("osd", "Could not release region %u\n", i);
}

static int update(unsigned id, const ot_bmp *bmp, const ot_rgn_chn_attr *display)
{
    struct layer *layer = &layers[id];
    int rc;
    if (layer->created && (layer->width != bmp->width || layer->height != bmp->height) &&
        v5_region_remove(id)) return -1;
    if (!layer->created) {
        ot_rgn_attr attr = {
            .type = OT_RGN_OVERLAY,
            .attr.overlay = {.pixel_format = bmp->pixel_format,
                             .size = {bmp->width, bmp->height}, .canvas_num = 2}
        };
        if ((rc = ss_mpi_rgn_create(id, &attr))) return rc;
        *layer = (struct layer){true, false, bmp->width, bmp->height};
    }
    if (!layer->attached) {
        rc = ss_mpi_rgn_attach_to_chn(id, &dest, display);
        if (rc) {
            v5_region_remove(id);
            return rc;
        }
        layer->attached = true;
    } else if ((rc = ss_mpi_rgn_set_chn_display_attr(id, &dest, display))) {
        return rc;
    }
    return ss_mpi_rgn_set_bmp(id, bmp);
}

int v5_region_set(unsigned id, hal_rect rect, unsigned opacity, const hal_bitmap *bitmap)
{
    if (id >= OT_RGN_VENC_MAX_OVERLAY_NUM || !bitmap || !bitmap->data ||
        !rect.width || !rect.height || rect.width != bitmap->dim.width ||
        rect.height != bitmap->dim.height || opacity > 255) return -1;
    const unsigned w = (rect.width + 1u) & ~1u, h = (rect.height + 1u) & ~1u;
    if (rect.x + w > app_config.mp4_width || rect.y + h > app_config.mp4_height) return -1;
    ot_rgn_chn_attr display = {
        .is_show = TD_TRUE, .type = OT_RGN_OVERLAY,
        .attr.overlay_chn = {.point = {rect.x & ~1, rect.y & ~1}, .layer = id,
                             .fg_alpha = (opacity + 1) / 2, .dst = OT_RGN_ATTACH_JPEG_MAIN}
    };
    ot_bmp bmp = {OT_PIXEL_FORMAT_ARGB_1555, w, h, bitmap->data};
    uint16_t *padded = NULL;
    if (w != rect.width || h != rect.height) {
        padded = calloc(w * h, sizeof(*padded));
        if (!padded) return -1;
        for (unsigned y = 0; y < rect.height; ++y)
            memcpy(padded + y * w, (uint16_t *)bitmap->data + y * rect.width, rect.width * 2);
        bmp.data = padded;
    }
    int rc = update(id, &bmp, &display);
    free(padded);
    return rc;
}
#endif
