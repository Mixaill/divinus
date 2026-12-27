#include <assert.h>
#include "app_config.h"

struct AppConfig app_config = {.web_server_thread_stack_size = 524288};
int region_prepare_bitmap(char *, hal_bitmap *);
int region_prepare_image(char *, hal_bitmap *);

static const unsigned char png[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
    0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01,
    0x08, 0x06, 0x00, 0x00, 0x00, 0xf4, 0x22, 0x7f, 0x8a, 0x00, 0x00, 0x00,
    0x0f, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0xf8, 0xcf, 0xc0, 0xf0,
    0x1f, 0x08, 0x19, 0x00, 0x0f, 0xf9, 0x02, 0xfe, 0x2d, 0x47, 0x81, 0xf4,
    0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
};

static void write_image(const void *data, size_t length)
{
    FILE *f = fopen("test.img", "wb");
    assert(f && fwrite(data, 1, length, f) == length);
    assert(!fclose(f));
}

int main(void)
{
    hal_bitmap image = {0};
    for (unsigned len = 0; len < sizeof(png); len += 4) {
        write_image(png, len);
        assert(region_prepare_image("test.img", &image));
        assert(!image.data);
    }
    unsigned char corrupt[sizeof(png)];
    memcpy(corrupt, png, sizeof(png));
    corrupt[41] = 0;
    write_image(corrupt, sizeof(corrupt));
    assert(region_prepare_image("test.img", &image));
    assert(!image.data);
    write_image(png, sizeof(png));
    assert(!region_prepare_image("test.img", &image));
    assert(image.dim.width == 2 && image.dim.height == 1);
    const unsigned short *pixels = image.data;
    assert(pixels[0] == 0xfc00 && pixels[1] == 0x03e0);
    free(image.data);
    unsigned char bmp[62] = {
        [0] = 'B', [1] = 'M', [2] = 62, [10] = 54, [14] = 40,
        [18] = 1, [22] = 2, [26] = 1, [28] = 24,
        [54] = 255, 0, 0, 11, 0, 0, 255, 22
    };
    write_image(bmp, sizeof(bmp));
    assert(!region_prepare_bitmap("test.img", &image));
    pixels = image.data;
    assert(image.dim.width == 1 && image.dim.height == 2);
    assert(pixels[0] == 0xfc00 && pixels[1] == 0x801f);
    free(image.data);
    int top_down = -2;
    memcpy(bmp + 22, &top_down, 4);
    write_image(bmp, sizeof(bmp));
    assert(!region_prepare_bitmap("test.img", &image));
    pixels = image.data;
    assert(pixels[0] == 0x801f && pixels[1] == 0xfc00);
    free(image.data);
    write_image(bmp, sizeof(bmp) - 1);
    assert(region_prepare_bitmap("test.img", &image));
    bmp[28] = 32;
    bmp[30] = 3;
    write_image(bmp, sizeof(bmp));
    assert(region_prepare_bitmap("test.img", &image));
    remove("test.img");
    return 0;
}
