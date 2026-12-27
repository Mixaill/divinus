#include "region.h"
#ifdef DIVINUS_HISI_V5
#include "hal/hisi/v5_region.h"
#endif
#include <math.h>

osd osds[MAX_OSD];

void region_defaults(osd *o, int id) {
    o->hand = -1;
    o->color = DEF_COLOR;
    o->opal = DEF_OPAL;
    o->size = DEF_SIZE;
    o->posx = DEF_POSX;
    o->posy = DEF_POSY + (DEF_SIZE * 3 / 2) * id;
    o->outl = DEF_OUTL;
    o->thick = DEF_THICK;
    o->updt = 0;
    strncpy(o->font, DEF_FONT, sizeof(o->font) - 1);
    o->font[sizeof(o->font) - 1] = '\0';
}
pthread_t regionPid = 0;
char timefmt[64];
unsigned int rxb_l, txb_l, cpu_l[6];

/* Appends to the expanded text without passing its end. Every placeholder
   used to strcat into out[] unchecked: a 79-character OSD text of $t alone
   expands to over a kilobyte of time strings, written past the buffer. */
static void region_append(char *out, size_t size, int *opos, const char *s) {
    size_t n = strlen(s), room = size - 1 - (size_t)*opos;
    if ((size_t)*opos >= size - 1) return;
    if (n > room) n = room;
    memcpy(out + *opos, s, n);
    *opos += n;
    out[*opos] = '\0';
}

void region_fill_formatted(char* str) {
    char out[80] = "";
    char param = 0;
    int ipos = 0, opos = 0;

    while(str[ipos] != 0)
    {
        if (str[ipos] != '$')
        {
            char ch[2] = {str[ipos], '\0'};
            region_append(out, sizeof(out), &opos, ch);
        }
        else if (str[ipos + 1] == 'B')
        {
            char ifname[16] = {0};
            struct ifaddrs *ifaddr, *ifa;

            ipos++;

            if (str[ipos + 1] == ':') {
                int j = 0;
                ipos++;
                while (str[ipos + 1] && str[ipos + 1] != '$' && str[ipos + 1] != ' ' && j < (sizeof(ifname) - 1))
                    ifname[j++] = str[++ipos];
                ifname[j] = '\0';
            }

            /* Not `continue`: that skipped the ipos++ below and spun here. */
            if (getifaddrs(&ifaddr) == -1) { ipos++; continue; }

            for (ifa = ifaddr; ifa != NULL; ifa = ifa->ifa_next)
            {
                if (EQUALS(ifa->ifa_name, "lo")) continue;
                if (ifname[0] && !EQUALS(ifa->ifa_name, ifname)) continue;
                if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_PACKET) continue;
                if (!ifa->ifa_data) continue;

                struct rtnl_link_stats *stats = ifa->ifa_data;
                char b[32];
                sprintf(b, "R:%dKbps S:%dKbps",
                    (stats->rx_bytes - rxb_l) / 1024, (stats->tx_bytes - txb_l) / 1024);
                region_append(out, sizeof(out), &opos, b);
                rxb_l = stats->rx_bytes;
                txb_l = stats->tx_bytes;
                break;
            }

            freeifaddrs(ifaddr);
        }
        else if (str[ipos + 1] == 'C')
        {
            ipos++;
            char tmp[6];
            unsigned int cpu[6];
            FILE *stat = fopen("/proc/stat", "r");
            if (!stat) { ipos++; continue; }
            fscanf(stat, "%s %u %u %u %u %u %u",
                tmp, &cpu[0], &cpu[1], &cpu[2], &cpu[3], &cpu[4], &cpu[5]);
            fclose(stat);

            char c[8];
            char avg = 100 - (cpu[3] - cpu_l[3]) / sysconf(_SC_NPROCESSORS_ONLN);
            snprintf(c, sizeof(c), "%d%%", avg);
            region_append(out, sizeof(out), &opos, c);
            for (int i = 0; i < sizeof(cpu) / sizeof(cpu[0]); i++)
                cpu_l[i] = cpu[i];
        }
        else if (str[ipos + 1] == 'M')
        {
            ipos++;
            struct sysinfo si;
            sysinfo(&si);

            char m[16];
            short used = (si.freeram + si.bufferram) / 1024 / 1024;
            short total = si.totalram / 1024 / 1024;
            sprintf(m, "%d/%dMB", used, total);
            region_append(out, sizeof(out), &opos, m);
        }
        else if (str[ipos + 1] == 'T')
        {
            ipos++;
            char s[16] = "N/A";
            float t = hal_temperature_read();
            if (isfinite(t)) snprintf(s, sizeof(s), "%.1f", t);
            region_append(out, sizeof(out), &opos, s);
        }
        else if (str[ipos + 1] == 't')
        {
            ipos++;
            char s[64];
            time_t t = time(NULL);
            struct tm tm_buf, *tm_info;
            if (str[ipos + 1] == 'u') {
                ipos++;
                tm_info = gmtime(&t);
            } else tm_info = localtime_r(&t, &tm_buf);
            if (!strftime(s, sizeof(s), timefmt, tm_info)) s[0] = '\0';
            region_append(out, sizeof(out), &opos, s);
        }
        else if (str[ipos + 1] == '$') {
            ipos++;
            region_append(out, sizeof(out), &opos, "$");
        }
        ipos++;
    }
    strncpy(str, out, 80);
}

int region_prepare_image(char *path, hal_bitmap *bitmap) {
    FILE *file;
    unsigned char *bitmapdata = NULL, *bitmapout = NULL;
    unsigned short *dest;

    if (!path)
        HAL_ERROR("region", "Filename is empty!\n");
    if (!(file = fopen(path, "rb")))
        HAL_ERROR("region", "Opening the bitmap failed!\n");

    /* Reject incomplete uploads even if all scanlines already decoded. */
    static const unsigned char end[] = {0,0,0,0, 'I','E','N','D', 174,66,96,130};
    unsigned char tail[sizeof(end)];
    if (fseek(file, -(long)sizeof(end), SEEK_END) ||
        fread(tail, 1, sizeof(tail), file) != sizeof(tail) ||
        memcmp(tail, end, sizeof(end)) || fseek(file, 0, SEEK_SET)) {
        fclose(file);
        return EXIT_FAILURE;
    }

    spng_ctx *ctx = spng_ctx_new(0);
    if (!ctx) {
        HAL_DANGER("server", "Constructing the PNG decoder context failed!\n");
        goto png_error;
    }

    if (spng_set_image_limits(ctx, 8192, 8192)) goto png_error;
    spng_set_chunk_limits(ctx,
        app_config.web_server_thread_stack_size,
        app_config.web_server_thread_stack_size);
    spng_set_png_file(ctx, file);

    struct spng_ihdr ihdr;
    int err = spng_get_ihdr(ctx, &ihdr);
    if (err) {
        HAL_DANGER("server", "Parsing the PNG IHDR chunk failed!\nError: %s\n", spng_strerror(err));
        goto png_error;
    }
#ifdef DEBUG_IMAGE
    printf("[image] (PNG) width: %u, height: %u, depth: %u, color type: %u -> %s\n",
        ihdr.width, ihdr.height, ihdr.bit_depth, ihdr.color_type, color_type_str(ihdr.color_type));
    printf("        compress: %u, filter: %u, interl: %u\n",
        ihdr.compression_method, ihdr.filter_method, ihdr.interlace_method);
#endif

    struct spng_plte plte = {0};
    err = spng_get_plte(ctx, &plte);
    if (err && err != SPNG_ECHUNKAVAIL) {
        HAL_DANGER("server", "Parsing the PNG PLTE chunk failed!\nError: %s\n", spng_strerror(err));
        goto png_error;
    }
#ifdef DEBUG_IMAGE
    printf("        palette: %u\n", plte.n_entries);
#endif

    size_t bitmapsize;
    err = spng_decoded_image_size(ctx, SPNG_FMT_RGBA8, &bitmapsize);
    if (err) {
        HAL_DANGER("server", "Recovering the resulting image size failed!\nError: %s\n", spng_strerror(err));
        goto png_error;
    }

    if (bitmapsize > 4u * 4096 * 2160) goto png_error;
#ifdef DIVINUS_HISI_V5
    if (ihdr.width > app_config.mp4_width || ihdr.height > app_config.mp4_height)
        goto png_error;
#endif
    bitmapdata = malloc(bitmapsize);
    if (!bitmapdata) {
        HAL_DANGER("server", "Allocating the PNG bitmap input buffer for size %zu failed!\n", bitmapsize);
        goto png_error;
    }

    bitmapout = malloc(bitmapsize / 2);
    if (!bitmapout) {
        HAL_DANGER("server", "Allocating the PNG bitmap output buffer for size %zu failed!\n", bitmapsize / 2);
        goto png_error;
    }

    err = spng_decode_image(ctx, bitmapdata, bitmapsize, SPNG_FMT_RGBA8, SPNG_DECODE_TRNS);
    if (!err) err = spng_decode_chunks(ctx);
    if (err) {
        HAL_DANGER("server", "Decoding the PNG image failed!\nError: %s\n", spng_strerror(err));
        goto png_error;
    }

    dest = (unsigned short*)bitmapout;
    for (size_t i = 0; i < bitmapsize; i += 4) {
        *dest = ((bitmapdata[i + 3] & 0x80) << 8) | ((bitmapdata[i + 0] & 0xF8) << 7) |
            ((bitmapdata[i + 1] & 0xF8) << 2) | ((bitmapdata[i + 2] & 0xF8) >> 3);
        dest++;
    }
    free(bitmapdata);
    spng_ctx_free(ctx);
    fclose(file);

    bitmap->data = bitmapout;
    bitmap->dim.width = ihdr.width;
    bitmap->dim.height = ihdr.height;

    return EXIT_SUCCESS;

png_error:
    fclose(file);
    spng_ctx_free(ctx);
    free(bitmapdata);
    free(bitmapout);

    return EXIT_FAILURE;
}

static unsigned bmp_component(unsigned value, unsigned mask)
{
    if (!mask) return 255; /* No explicit alpha channel. */
    unsigned shift = __builtin_ctz(mask);
    return (uint64_t)((value & mask) >> shift) * 255 / (mask >> shift);
}

int region_prepare_bitmap(char *path, hal_bitmap *bitmap)
{
    bitmapfile file_header;
    bitmapinfo info;
    unsigned short signature;
    unsigned char *row = NULL;
    unsigned short *pixels = NULL;
    unsigned masks[4] = {0xff0000, 0xff00, 0xff, 0xff000000};
    FILE *f = path ? fopen(path, "rb") : NULL;
    if (!f) return EXIT_FAILURE;
    if (fread(&signature, sizeof(signature), 1, f) != 1 || signature != 0x4d42 ||
        fread(&file_header, sizeof(file_header), 1, f) != 1 ||
        fread(&info, sizeof(info), 1, f) != 1 ||
        info.size < sizeof(info) || info.size > 124 || info.planes != 1 ||
        file_header.offBits < 14 + info.size || file_header.offBits > INT_MAX ||
        !info.width || info.width > 8192 || !info.height ||
        info.height < -8192 || info.height > 8192 ||
        (info.bitCount != 24 && info.bitCount != 32)) goto error;

    unsigned w = info.width, h = abs(info.height);
    if (w * h > 4096 * 2160) goto error;
#ifdef DIVINUS_HISI_V5
    if (w > app_config.mp4_width || h > app_config.mp4_height) goto error;
#endif
    if (info.compression == 3 && info.bitCount == 32) {
        /* BITMAPINFOHEADER has three masks after the header. V3 and newer
         * store four masks in the header, starting at the same offset. */
        unsigned n = info.size >= 56 ? 4 : 3;
        masks[3] = 0;
        if (file_header.offBits < 54 + n * 4 || fread(masks, 4, n, f) != n) goto error;
        unsigned used = 0;
        for (unsigned i = 0; i < n; ++i) {
            unsigned m = masks[i];
            if (i == 3 && !m) break;
            if (!m || (m & used)) goto error;
            used |= m;
            m >>= __builtin_ctz(m);
            if (m & (m + 1)) goto error;
        }
    } else if (info.compression) goto error;
    if (info.bitCount == 24) masks[3] = 0;
    unsigned bytes = info.bitCount / 8;
    unsigned stride = (w * bytes + 3) & ~3u;
    if (fseek(f, file_header.offBits, SEEK_SET)) goto error;
    row = malloc(stride);
    pixels = malloc(w * h * sizeof(*pixels));
    if (!row || !pixels) goto error;
    for (unsigned y = 0; y < h; ++y) {
        if (fread(row, 1, stride, f) != stride) goto error;
        unsigned short *out = pixels + (info.height < 0 ? y : h - 1 - y) * w;
        for (unsigned x = 0; x < w; ++x) {
            unsigned pixel = 0;
            memcpy(&pixel, row + x * bytes, bytes);
            unsigned r = bmp_component(pixel, masks[0]);
            unsigned g = bmp_component(pixel, masks[1]);
            unsigned b = bmp_component(pixel, masks[2]);
            unsigned a = bmp_component(pixel, masks[3]);
            out[x] = ((a & 0x80) << 8) | ((r & 0xf8) << 7) |
                     ((g & 0xf8) << 2) | (b >> 3);
        }
    }
    free(row);
    fclose(f);
    bitmap->data = pixels;
    bitmap->dim = (hal_dim){.width = w, .height = h};
    return EXIT_SUCCESS;

error:
    free(row);
    free(pixels);
    fclose(f);
    return EXIT_FAILURE;
}

static int region_update(char id)
{
    int rc = 0;
    if (!EMPTY(osds[id].text))
    {
        char out[80] = "";
        strncpy(out, osds[id].text, sizeof(out) - 1);
        if (strstr(out, "$"))
        {
            region_fill_formatted(out);
            osds[id].updt = 1;
        }

        if (osds[id].updt) {
            char font[256];
            char *dirs[] = {
                ".",
                "/oem/usr/share",
                "/usr/local/share/fonts",
                "/usr/share/fonts/truetype",
                "/usr/share/fonts",
                NULL};
            char **dir = dirs;
            while (*dir) {
                sprintf(font, "%s/%s.ttf", *dir, osds[id].font);
                if (!access(font, F_OK)) goto found_font;
                sprintf(font, "%s/%s2.ttf", *dir++, osds[id].font);
                if (!access(font, F_OK)) goto found_font;
            }
            HAL_DANGER("region", "Font \"%s\" not found!\n", osds[id].font);
            return -1;
found_font:;
            hal_bitmap bitmap = text_create_rendered(font, osds[id].size, out, osds[id].color,
                osds[id].outl, osds[id].thick);
            hal_rect rect = { .height = bitmap.dim.height, .width = bitmap.dim.width,
                .x = osds[id].posx, .y = osds[id].posy };
            switch (plat) {
#ifdef DIVINUS_HISI_V5
                case HAL_PLATFORM_V5:
                    if ((rc = v5_region_set(id, rect, osds[id].opal, &bitmap)))
                        HAL_DANGER("osd", "Cannot display region %d\n", id);
                    break;
#elif defined(__ARM_PCS_VFP)
                case HAL_PLATFORM_I6:
                    i6_region_create(id, rect, osds[id].opal);
                    i6_region_setbitmap(id, &bitmap);
                    break;
                case HAL_PLATFORM_I6C:
                    i6c_region_create(id, rect, osds[id].opal);
                    i6c_region_setbitmap(id, &bitmap);
                    break;
                case HAL_PLATFORM_M6:
                    m6_region_create(id, rect, osds[id].opal);
                    m6_region_setbitmap(id, &bitmap);
                    break;
                case HAL_PLATFORM_RK:
                    rk_region_create(id, rect, osds[id].opal);
                    rk_region_setbitmap(id, &bitmap);
                    break;
#elif defined(__arm__) && !defined(__ARM_PCS_VFP)
                case HAL_PLATFORM_GM:
                    gm_region_setbitmap(id, &bitmap);
                    gm_region_create(id, rect, osds[id].opal);
                    break;
                case HAL_PLATFORM_V1:
                    v1_region_create(id, rect, osds[id].opal);
                    v1_region_setbitmap(id, &bitmap);
                    break;
                case HAL_PLATFORM_V2:
                    v2_region_create(id, rect, osds[id].opal);
                    v2_region_setbitmap(id, &bitmap);
                    break;
                case HAL_PLATFORM_V3:
                    v3_region_create(id, rect, osds[id].opal);
                    v3_region_setbitmap(id, &bitmap);
                    break;
                case HAL_PLATFORM_V4:
                    v4_region_create(id, rect, osds[id].opal);
                    v4_region_setbitmap(id, &bitmap);
                    break;
                case HAL_PLATFORM_AK:
                    ak_region_create(id, rect, osds[id].opal);
                    ak_region_setbitmap(id, &bitmap);
                    break;
                #if __ARM_ARCH == 6
                case HAL_PLATFORM_F1:
                    f1_region_create(&osds[id].hand, rect, osds[id].opal);
                    f1_region_setbitmap(&osds[id].hand, &bitmap);
                    break;
                case HAL_PLATFORM_F2:
                    f2_region_create(&osds[id].hand, rect, osds[id].opal);
                    f2_region_setbitmap(&osds[id].hand, &bitmap);
                    break;
                #endif
#elif defined(__mips__)
                case HAL_PLATFORM_T31:
                    t31_region_create(&osds[id].hand, rect, osds[id].opal);
                    t31_region_setbitmap(&osds[id].hand, &bitmap);
                    break;
#elif defined(__riscv) || defined(__riscv__)
                case HAL_PLATFORM_CVI:
                    cvi_region_create(id, rect, osds[id].opal);
                    cvi_region_setbitmap(id, &bitmap);
                    break;
#endif
            }
            free(bitmap.data);
        }
    }
    else if (EMPTY(osds[id].text) && osds[id].updt)
    {
        char img[64] = {0};
#ifdef DIVINUS_HISI_V5
        if (EMPTY(osds[id].img)) return v5_region_remove(id);
#endif
        if (EMPTY(osds[id].img))
            sprintf(img, "/tmp/osd%d.bmp", id);
        else strncpy(img, osds[id].img, sizeof(osds[id].img) - 1);
        if (!access(img, F_OK))
        {
            hal_bitmap bitmap;
            int ret;
            if (ENDS_WITH(img, ".png"))
                ret = region_prepare_image(img, &bitmap);
            else
                ret = region_prepare_bitmap(img, &bitmap);
            if (ret) return ret;
            {
                hal_rect rect = { .height = bitmap.dim.height, .width = bitmap.dim.width,
                    .x = osds[id].posx, .y = osds[id].posy };
                switch (plat) {
#ifdef DIVINUS_HISI_V5
                    case HAL_PLATFORM_V5:
                        if ((rc = v5_region_set(id, rect, osds[id].opal, &bitmap)))
                            HAL_DANGER("osd", "Cannot display region %d\n", id);
                        break;
#elif defined(__ARM_PCS_VFP)
                    case HAL_PLATFORM_I6:
                        i6_region_create(id, rect, osds[id].opal);
                        i6_region_setbitmap(id, &bitmap);
                        break;
                    case HAL_PLATFORM_I6C:
                        i6c_region_create(id, rect, osds[id].opal);
                        i6c_region_setbitmap(id, &bitmap);
                        break;
                    case HAL_PLATFORM_M6:
                        m6_region_create(id, rect, osds[id].opal);
                        m6_region_setbitmap(id, &bitmap);
                        break;
                    case HAL_PLATFORM_RK:
                        rk_region_create(id, rect, osds[id].opal);
                        rk_region_setbitmap(id, &bitmap);
                        break;
#elif defined(__arm__) && !defined(__ARM_PCS_VFP)
                    case HAL_PLATFORM_GM:
                        gm_region_create(id, rect, osds[id].opal);
                        gm_region_setbitmap(id, &bitmap);
                        break;
                    case HAL_PLATFORM_V1:
                        v1_region_create(id, rect, osds[id].opal);
                        v1_region_setbitmap(id, &bitmap);
                        break;
                    case HAL_PLATFORM_V2:
                        v2_region_create(id, rect, osds[id].opal);
                        v2_region_setbitmap(id, &bitmap);
                        break;
                    case HAL_PLATFORM_V3:
                        v3_region_create(id, rect, osds[id].opal);
                        v3_region_setbitmap(id, &bitmap);
                        break;
                    case HAL_PLATFORM_V4:
                        v4_region_create(id, rect, osds[id].opal);
                        v4_region_setbitmap(id, &bitmap);
                        break;
                    case HAL_PLATFORM_AK:
                        ak_region_create(id, rect, osds[id].opal);
                        ak_region_setbitmap(id, &bitmap);
                        break;
                    #if __ARM_ARCH == 6
                    case HAL_PLATFORM_F1:
                        f1_region_create(&osds[id].hand, rect, osds[id].opal);
                        f1_region_setbitmap(&osds[id].hand, &bitmap);
                        break;
                    case HAL_PLATFORM_F2:
                        f2_region_create(&osds[id].hand, rect, osds[id].opal);
                        f2_region_setbitmap(&osds[id].hand, &bitmap);
                        break;
                    #endif
#elif defined(__mips__)
                    case HAL_PLATFORM_T31:
                        t31_region_create(&osds[id].hand, rect, osds[id].opal);
                        t31_region_setbitmap(&osds[id].hand, &bitmap);
                        break;
#elif defined(__riscv) || defined(__riscv__)
                    case HAL_PLATFORM_CVI:
                        cvi_region_create(id, rect, osds[id].opal);
                        cvi_region_setbitmap(id, &bitmap);
                        break;
#endif
                }
                free(bitmap.data);
            }
        }
        else
            switch (plat) {
#ifdef DIVINUS_HISI_V5
                case HAL_PLATFORM_V5: rc = v5_region_remove(id); break;
#elif defined(__ARM_PCS_VFP)
                case HAL_PLATFORM_I6:  i6_region_destroy(id); break;
                case HAL_PLATFORM_I6C: i6c_region_destroy(id); break;
                case HAL_PLATFORM_M6:  m6_region_destroy(id); break;
                case HAL_PLATFORM_RK:  rk_region_destroy(id); break;
#elif defined(__arm__) && !defined(__ARM_PCS_VFP)
                case HAL_PLATFORM_GM:  gm_region_destroy(id); break;
                case HAL_PLATFORM_V1:  v1_region_destroy(id); break;
                case HAL_PLATFORM_V2:  v2_region_destroy(id); break;
                case HAL_PLATFORM_V3:  v3_region_destroy(id); break;
                case HAL_PLATFORM_V4:  v4_region_destroy(id); break;
                case HAL_PLATFORM_AK:  ak_region_destroy(id); break;
                #if __ARM_ARCH == 6
                case HAL_PLATFORM_F1:  f1_region_destroy(&osds[id].hand); break;
                case HAL_PLATFORM_F2:  f2_region_destroy(&osds[id].hand); break;
                #endif
#elif defined(__mips__)
                case HAL_PLATFORM_T31: t31_region_destroy(&osds[id].hand); break;
#elif defined(__riscv) || defined(__riscv__)
                case HAL_PLATFORM_CVI: cvi_region_destroy(id); break;
#endif
            }
    }
    return rc;
}

#ifdef DIVINUS_HISI_V5
static pthread_mutex_t overlay_lock = PTHREAD_MUTEX_INITIALIZER;
static bool overlay_ready;

void region_set_time_format(const char *fmt)
{
    pthread_mutex_lock(&overlay_lock);
    snprintf(timefmt, sizeof(timefmt), "%s", fmt);
    pthread_mutex_unlock(&overlay_lock);
}

osd region_current(char id)
{
    pthread_mutex_lock(&overlay_lock);
    osd current = osds[id];
    pthread_mutex_unlock(&overlay_lock);
    return current;
}

/* Render a complete edit on the HTTP thread under the same lock as
 * periodic substitutions. A rejected edit must leave the previous layer. */
int region_replace(char id, const osd *next)
{
    pthread_mutex_lock(&overlay_lock);
    int rc = -1;
    if (overlay_ready && keepRunning) {
        osd previous = osds[id];
        osds[id] = *next;
        osds[id].updt = 1;
        rc = region_update(id);
        if (rc) {
            osds[id] = previous;
            osds[id].updt = 1;
            rc = region_update(id) ? -2 : -1;
        }
        osds[id].updt = 0;
    }
    pthread_mutex_unlock(&overlay_lock);
    return rc;
}
#endif

void *region_thread(void) {
    switch (plat) {
#if defined(__ARM_PCS_VFP)
        case HAL_PLATFORM_I6:  i6_region_init(); break;
        case HAL_PLATFORM_I6C: i6c_region_init(); break;
        case HAL_PLATFORM_M6:  m6_region_init(); break;
#endif
    }

#ifndef DIVINUS_HISI_V5
    for (char id = 0; id < MAX_OSD; id++)
    {
        if (!EMPTY(osds[id].text) || !EMPTY(osds[id].img)) continue;
        region_defaults(&osds[id], id);
        osds[id].text[0] = '\0';
        osds[id].img[0] = '\0';
    }

#else
    pthread_mutex_lock(&overlay_lock);
    overlay_ready = true;
    pthread_mutex_unlock(&overlay_lock);
#endif
    while (keepRunning) {
        for (char id = 0; id < MAX_OSD; id++) {
#ifdef DIVINUS_HISI_V5
            pthread_mutex_lock(&overlay_lock);
#endif
            region_update(id);
            osds[id].updt = 0;
#ifdef DIVINUS_HISI_V5
            pthread_mutex_unlock(&overlay_lock);
#endif
        }
        sleep(1);
    }
#ifdef DIVINUS_HISI_V5
    pthread_mutex_lock(&overlay_lock);
    overlay_ready = false;
    pthread_mutex_unlock(&overlay_lock);
#endif

    switch (plat) {
#ifdef DIVINUS_HISI_V5
        case HAL_PLATFORM_V5: v5_region_stop(); break;
#elif defined(__ARM_PCS_VFP)
        case HAL_PLATFORM_I6:  i6_region_deinit(); break;
        case HAL_PLATFORM_I6C: i6c_region_deinit(); break;
        case HAL_PLATFORM_M6:  m6_region_deinit(); break;
#endif
    }
    return NULL;
}

int region_start() {
    pthread_attr_t thread_attr;
    pthread_attr_init(&thread_attr);
    size_t stacksize;
    pthread_attr_getstacksize(&thread_attr, &stacksize);
    size_t new_stacksize = 320 * 1024;
    if (pthread_attr_setstacksize(&thread_attr, new_stacksize))
        HAL_DANGER("region", "Can't set stack size %zu\n", new_stacksize);
    if (pthread_create(
            &regionPid, &thread_attr, (void *(*)(void *))region_thread, NULL))
        HAL_DANGER("region", "Starting the handler thread failed!\n");
    if (pthread_attr_setstacksize(&thread_attr, stacksize))
        HAL_DANGER("region", "Can't set stack size %zu\n", stacksize);
    pthread_attr_destroy(&thread_attr);
}

void region_stop() {
    pthread_join(regionPid, NULL);
}
