#ifdef DIVINUS_HISI_V5
#include "v5_hal.h"
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* OT MPP B040 exposes the current die temperature in whole degrees C.
 * Use the running PM driver without reconfiguring its sensor or clocks. */
float v5_system_readtemp(void)
{
    FILE *pm = fopen("/proc/umap/pm", "r");
    if (!pm) return NAN;

    char line[256];
    float temp = NAN;
    while (fgets(line, sizeof(line), pm)) {
        const char *field = line + strspn(line, " \t");
        if (strncmp(field, "cur_temp:", 9)) continue;
        field += 9;
        char *end;
        errno = 0;
        long value = strtol(field, &end, 10);
        /* The DV500 conversion spans -40..125 C. A missing conversion
         * can produce 158 in cur_temp, even with the driver loaded. */
        if (!errno && end != field && (!*end || strchr(" \t\r\n", *end)) &&
            value >= -40 && value <= 125)
            temp = value;
        break;
    }
    fclose(pm);
    return temp;
}
#endif
