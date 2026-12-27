#include "check.h"
#include "hal/hisi/v5_ircut.h"
#include <errno.h>
#include <linux/gpio.h>
#include <stdarg.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>

static int state, edges[20], count, handles, bad_label, fail_high, fail_idle, interrupted;
int __wrap_open(const char *path, int flags, ...)
{
    (void)flags;
    return !strcmp(path, "/dev/gpiochip4") ? 10 : -1;
}
int __wrap_close(int fd)
{
    if (fd == 11) handles--;
    return 0;
}
int __wrap_ioctl(int fd, unsigned long op, ...)
{
    va_list ap;
    va_start(ap, op);
    void *p = va_arg(ap, void *);
    va_end(ap);
    if (op == GPIO_GET_CHIPINFO_IOCTL) {
        struct gpiochip_info *info = p;
        info->lines = 8;
        strcpy(info->label, bad_label ? "11098000.gpio_chip" : "11099000.gpio_chip");
    } else if (op == GPIO_GET_LINEHANDLE_IOCTL) {
        struct gpiohandle_request *req = p;
        CHECK(fd == 10 && req->lines == 2 && req->flags == GPIOHANDLE_REQUEST_OUTPUT);
        CHECK(req->lineoffsets[0] == 0 && req->lineoffsets[1] == 1);
        CHECK(!req->default_values[0] && !req->default_values[1]);
        req->fd = 11;
        handles++;
    } else {
        struct gpiohandle_data *data = p;
        CHECK(fd == 11 && handles == 1);
        if (op == GPIOHANDLE_GET_LINE_VALUES_IOCTL) {
            data->values[0] = state & 1;
            data->values[1] = state >> 1;
        } else {
            CHECK(op == GPIOHANDLE_SET_LINE_VALUES_IOCTL);
            int next = data->values[0] + 2 * data->values[1];
            CHECK(next != 3 && (!next || !state));
            if (state && !next && fail_idle) {
                fail_idle--;
                errno = EIO;
                return -1;
            }
            if (state != next) edges[count++] = state = next;
            if (next && fail_high) {
                errno = EIO;
                return -1;
            }
        }
    }
    return 0;
}

int __wrap_nanosleep(const struct timespec *delay, struct timespec *left)
{
    CHECK(delay->tv_sec == 0 && delay->tv_nsec == 160000000);
    CHECK(state == 1 || state == 2);
    if (!interrupted++) {
        *left = *delay;
        errno = EINTR;
        return -1;
    }
    return 0;
}

int main(void)
{
    bad_label = 1;
    CHECK(v5_ircut_open() && !handles && v5_ircut_pulse(true));
    bad_label = 0;
    CHECK(!v5_ircut_open() && !v5_ircut_open() && handles == 1);
    CHECK(!v5_ircut_pulse(true) && interrupted == 2);
    fail_idle = 2;
    CHECK(!v5_ircut_pulse(false));
    CHECK(!state && count == 4 && edges[0] == 1 && edges[1] == 0 && edges[2] == 2 && edges[3] == 0);
    fail_high = 1;
    CHECK(v5_ircut_pulse(true) && !state && count == 6);
    v5_ircut_close();
    CHECK(!handles && !state && v5_ircut_pulse(false));
    CHECK_DONE();
}
