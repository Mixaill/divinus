#include "check.h"
#include "hal/support.h"
#include <limits.h>
#include <math.h>

static unsigned int now, pm_reads;
static const char *zone, *pm;

unsigned int millis(void) { return now; }
void v5_system_identify(void) { plat = HAL_PLATFORM_V5; }

FILE *__wrap_fopen(const char *path, const char *mode) {
    const char *contents;
    CHECK(!strcmp(mode, "r"));
    if (!strcmp(path, "/sys/class/thermal/thermal_zone0/temp")) {
        contents = zone;
    } else {
        CHECK(!strcmp(path, "/proc/umap/pm"));
        pm_reads++;
        contents = pm;
    }
    if (!contents) return NULL;
    FILE *file = tmpfile();
    if (!file) abort();
    fputs(contents, file);
    rewind(file);
    return file;
}

int main(void) {
    pm = "    core_temp_comp: 1\n   cur_temp:    42    core_cur_volt: 1002\n";
    CHECK(isnan(hal_temperature_read()));
    CHECK(!pm_reads); /* Don't probe OT files on other platforms. */
    hal_identify();
    CHECK(hal_temperature_read() == 42); /* first call at uptime < 5 s */
    pm = "cur_temp: -6\n";
    now = 4999;
    CHECK(hal_temperature_read() == 42 && pm_reads == 1);
    now++;
    CHECK(hal_temperature_read() == -6);
    now += 5000;
    const char *bad[] = { NULL, "", "start_cur_temp: 23", "cur_temp:",
        "cur_temp: 25abc", "cur_temp: 158", "cur_temp: -41", "cur_temp: 99999999999999999999" };
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        pm = bad[i];
        CHECK(isnan(hal_temperature_read()));
    }
    zone = "bad\n";
    pm = "cur_temp: 0\n";
    CHECK(hal_temperature_read() == 0);
    zone = "48500\n";
    now = UINT_MAX - 1000;
    CHECK(hal_temperature_read() == 48.5f);
    zone = "";
    now = 3998;
    CHECK(hal_temperature_read() == 48.5f);
    now++;
    CHECK(hal_temperature_read() == 0);
    CHECK_DONE();
}
