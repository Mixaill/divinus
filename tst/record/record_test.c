#include "record.h"
#include <assert.h>
#include <glob.h>

struct AppConfig app_config = {.record_path="segments", .record_segment_size=1};

static void frame(bool key) {
    const char slice[] = {key ? 40 : 2, 1, 2, 3};
    assert(mp4_set_slice(slice, sizeof(slice), key) == BUF_OK);
    record_ingest_fragment(key);
}

int main(void) {
    mp4_set_config(3840, 2160, 30, 0, 0, 0, 0);
    mp4_set_vps("vps", 3);
    mp4_set_sps("fake sps", 8, 1);
    mp4_set_pps("pps", 3, 1);
    assert(record_start());
    assert(!record_reserve_restart());
    frame(false);
    frame(true);
    frame(false);
    frame(true);
    record_stop();
    assert(!record_active());
    assert(record_reserve_restart());
    assert(!record_start() && !record_reserve_restart());
    glob_t files;
    assert(!glob("segments/*.mp4", 0, NULL, &files));
    assert(files.gl_pathc == 2);
    int total = 0;
    for (size_t i = 0; i < files.gl_pathc; ++i) {
        FILE *f = fopen(files.gl_pathv[i], "rb");
        assert(f);
        unsigned char box[8];
        int samples = 0;
        while (fread(box, 1, 8, f) == 8) {
            unsigned size = (box[0]<<24) | (box[1]<<16) | (box[2]<<8) | box[3];
            assert(size >= 8);
            if (!memcmp(box + 4, "mdat", 4)) {
                unsigned char payload[8];
                assert(size == 16 && fread(payload, 1, 8, f) == 8);
                assert(payload[4] == (samples ? 2 : 40));
                ++samples;
            } else assert(!fseek(f, size - 8, SEEK_CUR));
        }
        assert(samples && !ferror(f));
        total += samples;
        fclose(f);
    }
    assert(total == 3);
    globfree(&files);
    return 0;
}
