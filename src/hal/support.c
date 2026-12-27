#include "support.h"
#include <math.h>
#include <pthread.h>

void *aud_thread = NULL;
void *isp_thread = NULL;
void *vid_thread = NULL;

char chnCount = 0;
hal_chnstate *chnState = NULL;

char chip[16] = "unknown";
char family[32] = {0};
hal_platform plat = HAL_PLATFORM_UNK;
char sensor[16] = "unidentified";
int series = 0;

void hal_identify(void) {
#if defined(DIVINUS_HISI_V5)
    v5_system_identify();
#elif defined(__ARM_PCS_VFP)
    if (i6_system_identify()) return;
    if (i6c_system_identify()) return;
    if (m6_system_identify()) return;
    if (i3_system_identify()) return;
    if (rk_system_identify()) return;
#elif defined(__arm__) && !defined(__ARM_PCS_VFP)
#if __ARM_ARCH == 6
    if (f1_system_identify()) return;
    if (f2_system_identify()) return;
#endif
    if (gm_system_identify()) return;
    if (ak_system_identify()) return;
    if (v1_system_identify()) return;
    if (v2_system_identify()) return;
    if (v3_system_identify()) return;
    if (v4_system_identify()) return;
#elif defined(__mips__)
    if (t31_system_identify()) return;
#elif defined(__riscv) || defined(__riscv__)
    if (cvi_system_identify()) return;
#endif
}

static float thermal_zone_read(void) {
    FILE *file = fopen("/sys/class/thermal/thermal_zone0/temp", "r");
    if (!file) return NAN;

    char line[32], *end;
    bool ok = fgets(line, sizeof(line), file) != NULL;
    fclose(file);
    if (!ok) return NAN;

    errno = 0;
    long mc = strtol(line, &end, 10);
    if (errno || end == line || (*end && strcmp(end, "\n")) ||
        mc < INT32_MIN || mc > INT32_MAX)
        return NAN;
    return mc / 1000.0f;
}

static float read_temperature(void) {
    switch (plat) {
#if defined(DIVINUS_HISI_V5)
        case HAL_PLATFORM_V5: {
            float temp = thermal_zone_read();
            return isfinite(temp) ? temp : v5_system_readtemp();
        }
#elif defined(__ARM_PCS_VFP)
        case HAL_PLATFORM_I6:  return i6_system_readtemp();
        case HAL_PLATFORM_I6C: return i6c_system_readtemp();
        case HAL_PLATFORM_M6:  return m6_system_readtemp();
#elif defined(__arm__) && !defined(__ARM_PCS_VFP)
        case HAL_PLATFORM_V2: return v2_system_readtemp();
        case HAL_PLATFORM_V3: return v3_system_readtemp();
        case HAL_PLATFORM_V4: return v4_system_readtemp();
#endif
        default: return thermal_zone_read();
    }
}

float hal_temperature_read(void) {
    /* Status and OSD share the same sample. Retry failed reads immediately. */
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static unsigned int last;
    static float cached = NAN;
    pthread_mutex_lock(&lock);
    unsigned int now = millis();
    if (!isfinite(cached) || now - last >= 5000) {
        cached = read_temperature();
        last = now;
    }
    float temp = cached;
    pthread_mutex_unlock(&lock);
    return temp;
}
