#include <assert.h>
#include <stdlib.h>
#include "moof.h"

int main(void)
{
    struct BitBuf a = {0}, b = {0};
    struct MoofPositions first, second;
    const struct SampleInfo samples[] = {{6000, 4, 0}, {6000, 8, 65536}};
    assert(!write_moof(&first, &a, 2, 0, 128, 6000, samples, 1, samples + 1, 1));
    struct MoofPositions saved = first;
    assert(!write_moof(&second, &b, 3, 0, 144, 6000, samples, 2, NULL, 0));
    assert(!memcmp(&saved, &first, sizeof(first)));
    assert(first.audio_media_decode_time && !second.audio_media_decode_time);
    assert(a.buf[first.sequence_number + 3] == 2);
    assert(b.buf[second.sequence_number + 3] == 3);
    assert((uint8_t)a.buf[first.audio_media_decode_time + 7] == 128);
    assert((uint8_t)b.buf[second.video_media_decode_time + 7] == 144);
    free(a.buf);
    free(b.buf);
}
