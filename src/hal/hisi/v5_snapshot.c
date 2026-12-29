/* One fresh post-ISP frame. Reuse the main VPSS output at sensor resolution.
 * Return the video buffer before compression or socket I/O. */
#ifdef DIVINUS_HISI_V5
#include "v5_snapshot.h"
#include "v5_hal.h"
#include "ss_mpi_sys_mem.h"
#include "ss_mpi_vpss.h"
#include <jpeglib.h>
#include <limits.h>
#include <setjmp.h>
#include <stdlib.h>
#include <sys/mman.h>

static int copy_plane(const ot_video_frame *f, int plane, unsigned width,
                      unsigned rows, unsigned char *dst)
{
    unsigned stride = f->stride[plane];
    if (!f->phys_addr[plane] || stride < width || stride > UINT_MAX / rows)
        HAL_ERROR("v5", "Invalid snapshot plane %d, stride %u\n", plane, stride);
    unsigned bytes = stride * rows;
    const unsigned char *base = ss_mpi_sys_mmap(f->phys_addr[plane], bytes);
    if (!base || base == MAP_FAILED) HAL_ERROR("v5", "Snapshot mmap failed\n");
    for (unsigned y = 0; y < rows; ++y)
        memcpy(dst + y * width, base + y * stride, width);
    return ss_mpi_sys_munmap(base, bytes);
}

int v5_copy_yuv(int chn, unsigned char *nv21, unsigned width, unsigned height)
{
    return v5_copy_yuv_pts(chn, nv21, width, height, NULL, 0);
}

int v5_copy_yuv_pts(int chn, unsigned char *nv21, unsigned width, unsigned height, unsigned long long *pts, unsigned long long target)
{
    ot_video_frame_info frame = {0};
    int rc;
    for (unsigned attempt = 0; ; attempt++) {
        rc = ss_mpi_vpss_get_chn_frame(0, chn, &frame, v5_sensor_fps() == 1 ? 2000 : 1000);
        if (rc || !target || attempt >= 3 || frame.video_frame.pts >= target ||
            target - frame.video_frame.pts <= 3000) break;
        if (ss_mpi_vpss_release_chn_frame(0, chn, &frame)) return -1;
    }
    if (rc) {
        HAL_DANGER("v5", "VPSS frame timed out (%#x)\n", (unsigned)rc);
    } else {
        const ot_video_frame *f = &frame.video_frame;
        if (pts) *pts = f->pts;
        rc = f->width != width || f->height != height ||
             f->pixel_format != OT_PIXEL_FORMAT_YVU_SEMIPLANAR_420 ||
             f->video_format != OT_VIDEO_FORMAT_LINEAR ||
             f->compress_mode != OT_COMPRESS_MODE_NONE ||
             copy_plane(f, 0, width, height, nv21) ||
             copy_plane(f, 1, width, height / 2, nv21 + width * height);
        if (ss_mpi_vpss_release_chn_frame(0, chn, &frame)) rc = -1;
    }
    return rc;
}

int v5_snapshot_copy(unsigned char *nv21, unsigned width, unsigned height)
{
    if (!nv21 || !width || !height || width > 3840 || height > 2160 ||
        ((width | height) & 1)) return -1;
    ot_vpss_chn_attr saved;
    if (ss_mpi_vpss_get_chn_attr(0, 0, &saved))
        HAL_ERROR("v5", "Cannot read VPSS attributes\n");
    ot_vpss_chn_attr ch = saved;
    ch.depth = 1;
    if (ch.width != width || ch.height != height || ch.frame_rate.dst_frame_rate > 0) {
        /* Channel 0 is downscaled or rate limited. Avoid changing its geometry
         * while bound to VENC. Channels 1 and 2 serve MJPEG and HLS. */
        ch.width = width;
        ch.height = height;
        ch.frame_rate.src_frame_rate = ch.frame_rate.dst_frame_rate = -1;
        if (ss_mpi_vpss_set_chn_attr(0, 3, &ch) || ss_mpi_vpss_enable_chn(0, 3))
            HAL_ERROR("v5", "Cannot start full-resolution VPSS snapshot\n");
        int rc = v5_copy_yuv(3, nv21, width, height);
        if (ss_mpi_vpss_disable_chn(0, 3))
            HAL_ERROR("v5", "Cannot stop VPSS snapshot\n");
        return rc;
    }
    if (ss_mpi_vpss_set_chn_attr(0, 0, &ch))
        HAL_ERROR("v5", "Cannot enable VPSS snapshot\n");
    int rc = v5_copy_yuv(0, nv21, width, height);
    if (ss_mpi_vpss_set_chn_attr(0, 0, &saved))
        HAL_ERROR("v5", "Cannot restore VPSS depth\n");
    return rc;
}

/* libjpeg's default fatal error handler exits the process. Keep its mutable
 * state outside the setjmp frame so an encoder error only fails this GET. */
struct snapshot {
    struct jpeg_compress_struct c;
    struct jpeg_error_mgr errors;
    jmp_buf failed;
    FILE *output;
};

static void jpeg_failed(j_common_ptr c)
{
    struct snapshot *snap = c->client_data;
    longjmp(snap->failed, 1);
}

static int encode(struct snapshot *snap, const unsigned char *nv21,
                  unsigned width, unsigned height, unsigned out_width,
                  unsigned out_height, unsigned quality, int gray)
{
    struct jpeg_compress_struct *c = &snap->c;
    c->err = jpeg_std_error(&snap->errors);
    c->err->error_exit = jpeg_failed;
    c->client_data = snap;
    if (setjmp(snap->failed)) return -1;
    jpeg_create_compress(c);
    jpeg_stdio_dest(c, snap->output);
    c->image_width = out_width;
    c->image_height = out_height;
    c->input_components = gray ? 1 : 3;
    c->in_color_space = gray ? JCS_GRAYSCALE : JCS_YCbCr;
    jpeg_set_defaults(c);
    jpeg_set_quality(c, quality, TRUE);
    jpeg_start_compress(c, TRUE);
    JSAMPARRAY row = (*c->mem->alloc_sarray)((j_common_ptr)c, JPOOL_IMAGE,
                                            out_width * c->input_components, 1);
    /* NV21 interleaves Cr before Cb. Sample the centre of each output
     * pixel and take both chroma components from the same 2x2 cell. */
    while (c->next_scanline < out_height) {
        unsigned y = ((2 * c->next_scanline + 1) * height) / (2 * out_height);
        const unsigned char *luma = nv21 + y * width;
        const unsigned char *vu = nv21 + (height + y / 2) * width;
        JSAMPLE *p = row[0];
        for (unsigned i = 0; i < out_width; i++) {
            unsigned x = ((2 * i + 1) * width) / (2 * out_width);
            *p++ = luma[x];
            if (!gray) {
                *p++ = vu[x | 1u];
                *p++ = vu[x & ~1u];
            }
        }
        if (jpeg_write_scanlines(c, row, 1) != 1) return -1;
    }
    jpeg_finish_compress(c);
    return 0;
}

int v5_snapshot_encode(const unsigned char *nv21, unsigned width, unsigned height,
                       unsigned out_width, unsigned out_height, unsigned quality,
                       int gray, hal_jpegdata *jpeg)
{
    if (!nv21 || !jpeg || width > 3840 || height > 2160 || ((width | height) & 1) ||
        !out_width || out_width > width || !out_height || out_height > height ||
        !quality || quality > 99) return -1;
    char *data = NULL;
    size_t bytes = 0;
    struct snapshot snap = {.output = open_memstream(&data, &bytes)};
    if (!snap.output) return -1;
    int rc = encode(&snap, nv21, width, height, out_width, out_height, quality, gray);
    jpeg_destroy_compress(&snap.c);
    if (fclose(snap.output) || rc || !bytes || bytes > UINT_MAX) {
        free(data);
        return -1;
    }
    *jpeg = (hal_jpegdata){.data = (unsigned char *)data, .length = bytes, .jpegSize = bytes};
    return 0;
}
#endif
