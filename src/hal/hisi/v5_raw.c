/* One bounded VI snapshot (one frame or a DOL2 pair). The application thread owns capture and
 * shutdown. The ISP and encoder threads stay live during the snapshot. */
#ifdef DIVINUS_HISI_V5
#include "../macros.h"
#include "v5_raw.h"
#include "v5_hal.h"
#include "ss_mpi_sys_mem.h"
#include "ss_mpi_vi.h"
#include <fcntl.h>
#include <inttypes.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>

static int copy_plane(const ot_video_frame *f, const v5_profile *profile,
                      unsigned width, unsigned height, unsigned row, unsigned char *data)
{
    if (f->pixel_format != profile->format || f->compress_mode != OT_COMPRESS_MODE_NONE ||
        f->video_format != OT_VIDEO_FORMAT_LINEAR || f->width != width || f->height != height ||
        !f->phys_addr[0] || f->stride[0] < row || f->stride[0] > UINT32_MAX / height)
        HAL_ERROR("v5", "Invalid RAW frame %ux%u format=%d stride=%u compression=%d layout=%d\n",
            f->width, f->height, f->pixel_format, f->stride[0], f->compress_mode, f->video_format);
    const unsigned size = f->stride[0] * height;
    const unsigned char *base = ss_mpi_sys_mmap(f->phys_addr[0], size);
    if (!base || base == MAP_FAILED) HAL_ERROR("v5", "RAW mmap failed\n");
    for (unsigned y = 0; y < height; ++y)
        memcpy(data + y * row, base + y * f->stride[0], row);
    int rc = ss_mpi_sys_munmap(base, size);
    if (rc) HAL_DANGER("v5", "RAW munmap failed (%#x)\n", (unsigned)rc);
    return rc;
}

/* Arm both pipes before waiting for a frame. A dump request can arrive
 * across a frame boundary, so catch up the older pipe a bounded number
 * of times. Never publish two unrelated exposures as a pair. */
static int acquire(const v5_profile *profile, unsigned width, unsigned height,
                   unsigned row, unsigned char *data, ot_video_frame_info *info, struct v5_companions *extra)
{
    const int count = profile->dol2 ? 2 : 1;
    const ot_vi_frame_dump_attr enabled = { .enable = TD_TRUE, .depth = 1 };
    ot_vi_frame_dump_attr saved[2];
    int armed = 0, held[2] = {0}, rc = 0;

    for (int i = 0; i < count; ++i) {
        rc = ss_mpi_vi_get_pipe_frame_dump_attr(i, &saved[i]);
        if (!rc) rc = ss_mpi_vi_set_pipe_frame_dump_attr(i, &enabled);
        if (rc) goto done;
        ++armed;
    }
    for (int attempt = 0; ; ++attempt) {
        for (int i = 0; i < count; ++i) {
            if (held[i]) continue;
            /* Arming can miss the current frame. Allow two frame periods
             * and scheduling margin at the slowest selectable rate. */
            rc = ss_mpi_vi_get_pipe_frame(i, &info[i], v5_sensor_fps() == 1 ? 3000 : 1500);
            if (rc) goto done;
            held[i] = 1;
        }
        if (count == 1) break;
        const ot_video_frame *a = &info[0].video_frame, *b = &info[1].video_frame;
        uint64_t delta = a->pts > b->pts ? a->pts - b->pts : b->pts - a->pts;
        /* B040 counts delivered buffers separately on each pipe. The
         * master only starts counting at dump enable, while the other
         * pipe already feeds WDR. Compare timestamps in microseconds. */
        if (!a->pts || !b->pts) {
            rc = -1;
            goto done;
        }
        if (delta <= 3000) break;
        if (attempt == 2) {
            HAL_DANGER("v5", "Unmatched RAW frames %u/%u, PTS delta %" PRIu64 " us\n",
                       a->time_ref, b->time_ref, delta);
            rc = -1;
            goto done;
        }
        int older = a->pts > b->pts;
        held[older] = 0;
        rc = ss_mpi_vi_release_pipe_frame(older, &info[older]);
        if (rc) goto done;
    }
    if (extra) rc = extra->sample(extra, info[0].video_frame.pts);
    for (int i = 0; i < count && !rc; ++i)
        rc = copy_plane(&info[i].video_frame, profile, width, height, row,
                        data + (size_t)i * row * height);
done:
    for (int i = armed - 1; i >= 0; --i) {
        if (held[i] && ss_mpi_vi_release_pipe_frame(i, &info[i])) rc = -1;
        if (ss_mpi_vi_set_pipe_frame_dump_attr(i, &saved[i])) rc = -1;
    }
    if (rc) HAL_DANGER("v5", "RAW capture or cleanup failed (%#x)\n", (unsigned)rc);
    return rc;
}

static int save_file(int dir, const char *name, const void *buf, size_t size)
{
    int fd = openat(dir, name, O_WRONLY | O_CLOEXEC | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return -1;
    const unsigned char *p = buf;
    while (size) {
        ssize_t n = write(fd, p, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        size -= n;
        p += n;
    }
    if (!close(fd) && !size) return 0;
    unlinkat(dir, name, 0);
    return -1;
}

int v5_raw_save(int dir, const v5_profile *profile, unsigned width, unsigned height)
{
    return v5_raw_bundle(dir, profile, width, height, NULL);
}

int v5_raw_bundle(int dir, const v5_profile *profile, unsigned width, unsigned height,
                  struct v5_companions *extra)
{
    if (!width || !height || (profile->bits != 10 && profile->bits != 12 && profile->bits != 16) ||
        width > UINT32_MAX / 16 || (width * profile->bits) % 8) return -1;
    const unsigned row = width * profile->bits / 8;
    if (row > UINT32_MAX / height) return -1;
    const unsigned bytes = row * height;
    const unsigned count = profile->dol2 ? 2 : 1;
    if (bytes > SIZE_MAX / count) return -1;
    unsigned char *data = malloc((size_t)count * bytes);
    if (!data) HAL_ERROR("v5", "Cannot allocate RAW snapshot\n");
    ot_video_frame_info info[2] = {0};
    int rc = acquire(profile, width, height, row, data, info, extra);
    if (rc) {
        free(data);
        return rc;
    }

    /* Metadata appears last. Do not follow symlinks or replace earlier captures. */
    const ot_video_frame *f = &info[0].video_frame;
    char stem[80], raw[4][96], json[96], meta[1280], pipes[192] = "\"pipe\":0";
    snprintf(stem, sizeof(stem), "imx585-%u-%" PRIu64 "-%u", profile->bits,
             (uint64_t)f->pts, f->time_ref);
    if (count == 2) {
        const ot_video_frame *second = &info[1].video_frame;
        snprintf(pipes, sizeof(pipes), "\"pipes\":[0,1],\"pipe1_pts\":%" PRIu64
                 ",\"pipe1_time_ref\":%u,\"pipe1_source_stride\":%u", (uint64_t)second->pts,
                 second->time_ref, second->stride[0]);
        for (unsigned i = 0; i < count; ++i)
            snprintf(raw[i], sizeof(raw[i]), "%s-p%u.raw", stem, i);
    } else {
        snprintf(raw[0], sizeof(raw[0]), "%s.raw", stem);
    }
    snprintf(json, sizeof(json), "%s.json", stem);
    int len = snprintf(meta, sizeof(meta),
        "{\"sensor\":\"%s\",%s,\"bayer\":\"RGGB\",\"bits\":%u,"
        "\"packing\":\"%s\",\"width\":%u,\"height\":%u,\"stride\":%u,"
        "\"source_stride\":%u,\"pts\":%" PRIu64 ",\"time_ref\":%u,\"bytes\":%u%s}\n",
        profile->object, pipes, profile->bits, profile->bits == 16 ? "u16le" :
        profile->bits == 10 ? "packed10le" : "packed12le",
        width, height, row, f->stride[0], (uint64_t)f->pts, f->time_ref, bytes,
        extra ? extra->metadata : "");
    unsigned written = 0;
    while (written < count && !save_file(dir, raw[written], data + (size_t)written * bytes, bytes))
        ++written;
    if (extra && written == count) {
        snprintf(raw[count], sizeof(raw[count]), "%s.nv21", stem);
        snprintf(raw[count+1], sizeof(raw[count+1]), "%s.h265", stem);
        if (!save_file(dir, raw[count], extra->nv21, extra->width * extra->height * 3 / 2)) {
            ++written;
            if (!save_file(dir, raw[count+1], extra->hevc, extra->hevc_size)) ++written;
        }
    }
    if (written != count + (extra ? 2 : 0) || len <= 0 || (size_t)len >= sizeof(meta) || save_file(dir, json, meta, len)) {
        while (written) unlinkat(dir, raw[--written], 0);
        rc = -1;
    }
    free(data);
    if (rc) HAL_ERROR("v5", "Cannot save RAW snapshot %s\n", stem);
    HAL_INFO("v5", "RAW saved %s bytes=%u stride=%u\n", raw[0], bytes, f->stride[0]);
    return 0;
}
#endif
