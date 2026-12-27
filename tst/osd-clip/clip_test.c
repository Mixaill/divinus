#include <assert.h>
#include "text.h"

void text_copy_rendered(SFT_Image *, const SFT_Image *, int, int, int);

int main(void)
{
    unsigned char pixels[4] = {255,255,255,255};
    SFT_Image src = {.pixels = pixels, .width = 2, .height = 2};
    for (int y = -3; y < 5; y++) {
        for (int x = -3; x < 5; x++) {
            unsigned short out[9] = {0};
            SFT_Image dst = {.pixels = out, .width = 3, .height = 3};
            text_copy_rendered(&dst, &src, x, y, 0xffff);
            for (int i = 0; i < 9; i++) {
                int dx = i % 3 - x, dy = i / 3 - y;
                assert(out[i] == ((unsigned)dx < 2 && (unsigned)dy < 2 ? 0xffff : 0));
            }
        }
    }
}
