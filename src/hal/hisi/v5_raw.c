/* One bounded VI pipe snapshot. The application thread owns capture and
 * shutdown. The ISP and encoder threads stay live during the snapshot. */
#ifdef DIVINUS_HISI_V5
#include "../macros.h"
#include "v5_raw.h"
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

/* Return the buffer and restore dump settings before doing any file I/O. */
static int acquire(const v5_profile *profile, unsigned width, unsigned height,
                   unsigned row, unsigned char *data, ot_video_frame_info *info)
{
    ot_vi_frame_dump_attr saved;
    const ot_vi_frame_dump_attr enabled = { .enable = TD_TRUE, .depth = 1 };
    int rc = ss_mpi_vi_get_pipe_frame_dump_attr(0, &saved);
    if (rc) HAL_ERROR("v5", "Cannot read RAW dump settings (%#x)\n", (unsigned)rc);
    rc = ss_mpi_vi_set_pipe_frame_dump_attr(0, &enabled);
    if (rc) HAL_ERROR("v5", "Cannot enable RAW dump (%#x)\n", (unsigned)rc);
    rc = ss_mpi_vi_get_pipe_frame(0, info, 1500);
    if (rc) {
        HAL_DANGER("v5", "Cannot get RAW frame (%#x)\n", (unsigned)rc);
    } else {
        rc = copy_plane(&info->video_frame, profile, width, height, row, data);
        int release = ss_mpi_vi_release_pipe_frame(0, info);
        if (release) {
            HAL_DANGER("v5", "Cannot release RAW frame (%#x)\n", (unsigned)release);
            rc = release;
        }
    }
    int restore = ss_mpi_vi_set_pipe_frame_dump_attr(0, &saved);
    if (restore) HAL_DANGER("v5", "Cannot restore RAW dump settings (%#x)\n", (unsigned)restore);
    return rc ? rc : restore;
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
    if (!width || !height || (profile->bits != 12 && profile->bits != 16) ||
        width > UINT32_MAX / 16 || (width * profile->bits) % 8) return -1;
    const unsigned row = width * profile->bits / 8;
    if (row > UINT32_MAX / height) return -1;
    const unsigned bytes = row * height;
    unsigned char *data = malloc(bytes);
    if (!data) HAL_ERROR("v5", "Cannot allocate RAW snapshot\n");
    ot_video_frame_info info = {0};
    int rc = acquire(profile, width, height, row, data, &info);
    if (rc) {
        free(data);
        return rc;
    }

    /* Metadata appears last. Do not follow symlinks or replace earlier captures. */
    const ot_video_frame *f = &info.video_frame;
    char stem[80], raw[96], json[96], meta[512];
    snprintf(stem, sizeof(stem), "imx585-%u-%" PRIu64 "-%u", profile->bits,
             (uint64_t)f->pts, f->time_ref);
    snprintf(raw, sizeof(raw), "%s.raw", stem);
    snprintf(json, sizeof(json), "%s.json", stem);
    int len = snprintf(meta, sizeof(meta),
        "{\"sensor\":\"%s\",\"pipe\":0,\"bayer\":\"RGGB\",\"bits\":%u,"
        "\"packing\":\"%s\",\"width\":%u,\"height\":%u,\"stride\":%u,"
        "\"source_stride\":%u,\"pts\":%" PRIu64 ",\"time_ref\":%u,\"bytes\":%u}\n",
        profile->object, profile->bits, profile->bits == 16 ? "u16le" : "packed12le",
        width, height, row, f->stride[0], (uint64_t)f->pts, f->time_ref, bytes);
    if (len <= 0 || (size_t)len >= sizeof(meta) || save_file(dir, raw, data, bytes)) {
        rc = -1;
    } else if (save_file(dir, json, meta, len)) {
        unlinkat(dir, raw, 0);
        rc = -1;
    }
    free(data);
    if (rc) HAL_ERROR("v5", "Cannot save RAW snapshot %s\n", stem);
    HAL_INFO("v5", "RAW saved %s bytes=%u stride=%u\n", raw, bytes, f->stride[0]);
    return 0;
}
#endif
