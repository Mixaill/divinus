#ifdef DIVINUS_HISI_V5
#include "v5_ircut.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/gpio.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

/* SIP-K585K5 GPIO9_0 (72) inserts the filter, GPIO9_1 (73) removes it.
 * Own both lines together. Never energize them during acquisition. */
static int lines = -1;

int v5_ircut_open(void)
{
    if (lines >= 0) return 0;
    for (unsigned i = 0; i < 32; ++i) {
        char path[40];
        snprintf(path, sizeof(path), "/dev/gpiochip%u", i);
        int chip = open(path, O_RDONLY | O_CLOEXEC);
        if (chip < 0) continue;
        struct gpiochip_info info = {0};
        if (ioctl(chip, GPIO_GET_CHIPINFO_IOCTL, &info) || info.lines != 8 ||
            strcmp(info.label, "11099000.gpio_chip")) {
            close(chip);
            continue;
        }
        struct gpiohandle_request req = {
            .lineoffsets = {0, 1}, .lines = 2,
            .flags = GPIOHANDLE_REQUEST_OUTPUT, .consumer_label = "divinus-ircut"
        };
        int rc = ioctl(chip, GPIO_GET_LINEHANDLE_IOCTL, &req);
        close(chip);
        if (rc) return -1;
        lines = req.fd;
        return 0;
    }
    return -1;
}

static int drive(unsigned day, unsigned night)
{
    struct gpiohandle_data data = {.values = {day, night}};
    int rc;
    do rc = ioctl(lines, GPIOHANDLE_SET_LINE_VALUES_IOCTL, &data);
    while (rc < 0 && errno == EINTR);
    return rc;
}

static int idle(void)
{
    for (unsigned i = 0; i < 3; ++i) {
        struct gpiohandle_data data = {0};
        if (!drive(0, 0) && !ioctl(lines, GPIOHANDLE_GET_LINE_VALUES_IOCTL, &data) &&
            !data.values[0] && !data.values[1]) return 0;
    }
    return -1;
}

int v5_ircut_pulse(bool inserted)
{
    if (lines < 0 || idle()) return -1;
    int rc = drive(inserted, !inserted);
    if (!rc) {
        struct timespec delay = {.tv_nsec = 160000000};
        while ((rc = nanosleep(&delay, &delay)) < 0 && errno == EINTR) {}
    }
    /* Always park both outputs, including on an interrupted or failed write. */
    if (idle()) return -1;
    return rc;
}

void v5_ircut_close(void)
{
    if (lines < 0) return;
    if (idle()) fprintf(stderr, "Cannot confirm both IR-cut outputs are low\n");
    close(lines);
    lines = -1;
}
#endif
