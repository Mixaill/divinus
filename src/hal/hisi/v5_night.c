#ifdef DIVINUS_HISI_V5
#include "../../app_config.h"
#include "v5_night.h"
#include "v5_ircut.h"
#include "ss_mpi_ae.h"
#include "ss_mpi_isp.h"
#include <pthread.h>
#include <time.h>

enum mode { DAY, NIGHT, AUTO };
enum filter { FOLLOW, INSERT, REMOVE };
static const char *const modes[] = {"day", "night", "auto"};
static const char *const filters[] = {"follow", "in", "out"};

struct policy {
    enum mode mode;
    enum filter filter;
    unsigned day_gain, night_gain, day_delay, night_delay;
};

#define NIGHT_FIELDS { \
    {"night_mode", "mode", NULL}, {"night_mode", "filter", NULL}, \
    {"night_mode", "day_gain", NULL}, {"night_mode", "night_gain", NULL}, \
    {"night_mode", "day_delay", NULL}, {"night_mode", "night_delay", NULL} }
enum { N_FIELDS = 6 };

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct policy cfg, saved;
static struct {
    bool ready, fault, gray, inserted, known;
    unsigned saturation, gain, day_pulses, night_pulses;
    uint64_t since, last, last_pulse;
} state;

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool decode(const struct v5_field *fields, struct policy *p)
{
    unsigned m = 0, f = 0;
    while (m < 3 && strcmp(fields[0].value, modes[m])) ++m;
    while (f < 3 && strcmp(fields[1].value, filters[f])) ++f;
    if (m == 3 || f == 3) return false;
    p->mode = m;
    p->filter = f;
    return v5_number(fields[2].value, 1, 255, &p->day_gain) &&
           v5_number(fields[3].value, 2, 256, &p->night_gain) &&
           p->day_gain < p->night_gain &&
           v5_number(fields[4].value, 1, 600, &p->day_delay) &&
           v5_number(fields[5].value, 1, 600, &p->night_delay);
}

bool v5_night_configure(struct IniConfig *ini)
{
    struct v5_field fields[] = NIGHT_FIELDS;
    char values[N_FIELDS][20];
    for (unsigned i = 0; i < N_FIELDS; ++i) {
        if (parse_param_value_n(ini, fields[i].section, fields[i].key,
                                values[i], sizeof(values[i]))) return false;
        fields[i].value = values[i];
    }
    if (!decode(fields, &cfg)) return false;
    saved = cfg;
    return true;
}

/* Change only the output saturation. Leave sensor WB, CCM and the
 * calibration tables alone, including on the way back to daylight. */
static bool grayscale(bool gray)
{
    if (state.gray == gray) return true;
    ot_isp_csc_attr csc, check;
    if (ss_mpi_isp_get_csc_attr(0, &csc) || !csc.enable) return false;
    unsigned old = csc.satu;
    csc.satu = gray ? 0 : state.saturation;
    if (ss_mpi_isp_set_csc_attr(0, &csc)) return false;
    if (ss_mpi_isp_get_csc_attr(0, &check) || check.satu != csc.satu) {
        csc.satu = old;
        if (ss_mpi_isp_set_csc_attr(0, &csc)) state.fault = true;
        return false;
    }
    if (gray) state.saturation = old;
    state.gray = gray;
    return true;
}

static enum v5_result change(bool gray, enum filter filter)
{
    bool insert = filter == FOLLOW ? !gray : filter == INSERT;
    bool pulse = !state.known || state.inserted != insert;
    bool old = state.gray;
    if (pulse && state.last_pulse && now_ms() - state.last_pulse < 1000)
        return V5_BUSY;
    if (!grayscale(gray)) return V5_DRIVER_ERROR;
    if (pulse) {
        int rc = v5_ircut_pulse(insert);
        state.last_pulse = now_ms();
        if (rc) {
            state.known = false;
            state.fault = true;
            return grayscale(old) ? V5_DRIVER_ERROR : V5_ROLLBACK_ERROR;
        }
        state.known = true;
        state.inserted = insert;
        if (insert) ++state.day_pulses;
        else ++state.night_pulses;
    }
    state.fault = false;
    return V5_OK;
}

void v5_night_start(void)
{
    pthread_mutex_lock(&lock);
    if (!v5_ircut_open()) {
        state.ready = true;
        if (change(cfg.mode == NIGHT, cfg.filter) != V5_OK) state.fault = true;
    } else state.fault = true;
    if (state.fault) HAL_DANGER("night", "Cannot initialize IR-cut or ISP color control\n");
    pthread_mutex_unlock(&lock);
}

void v5_night_stop(void)
{
    pthread_mutex_lock(&lock);
    if (state.ready) {
        state.ready = false;
        v5_ircut_close();
        if (!grayscale(false)) HAL_DANGER("night", "Cannot restore ISP saturation\n");
    }
    pthread_mutex_unlock(&lock);
}

/* One sample per main-loop iteration. A missing sample, a long pause or
 * an excursion into the hysteresis band breaks the continuous dwell. */
static void monitor(uint64_t ms, unsigned gain)
{
    state.gain = gain;
    if (ms - state.last > 2500) state.since = 0;
    state.last = ms;
    bool dark = !state.gray;
    if (!gain || cfg.mode != AUTO || state.fault ||
        (dark ? gain < cfg.night_gain * 1000 : gain > cfg.day_gain * 1000)) {
        state.since = 0;
        return;
    }
    if (!state.since) state.since = ms;
    if (ms - state.since < (dark ? cfg.night_delay : cfg.day_delay) * 1000) return;
    state.since = 0;
    enum v5_result rc = change(dark, cfg.filter);
    if (rc != V5_OK && rc != V5_BUSY) {
        state.fault = true;
        HAL_DANGER("night", "Automatic transition failed, check the camera\n");
    }
}

void v5_night_tick(void)
{
    pthread_mutex_lock(&lock);
    if (state.ready) {
        ot_isp_exp_info ae;
        unsigned gain = 0;
        if (!ss_mpi_isp_query_exposure_info(0, &ae) &&
            ae.a_gain >= 1024 && ae.d_gain >= 1024 && ae.isp_d_gain >= 1024) {
            double milli = (double)ae.a_gain * ae.d_gain * ae.isp_d_gain * 1000 / 1073741824;
            if (milli <= UINT_MAX) gain = (unsigned)milli;
        }
        monitor(now_ms(), gain);
    }
    pthread_mutex_unlock(&lock);
}

static enum v5_result apply(const struct policy *next, const char *tmp)
{
    if (!state.ready) return V5_DRIVER_ERROR;
    bool old = state.gray;
    enum v5_result rc = change(next->mode == AUTO ? old : next->mode == NIGHT, next->filter);
    if (rc != V5_OK) return rc;
    if (tmp && rename(tmp, app_config_path)) {
        /* Respect the actuator cooldown even if a save fails. */
        if (state.last_pulse) {
            uint64_t elapsed = now_ms() - state.last_pulse;
            if (elapsed < 1000) usleep((1000 - elapsed) * 1000);
        }
        if (change(old, cfg.filter) == V5_OK) return V5_IO_ERROR;
        state.fault = true;
        return V5_ROLLBACK_ERROR;
    }
    cfg = *next;
    if (tmp) saved = cfg;
    state.since = 0;
    return V5_OK;
}

enum v5_result v5_night_write(char *form)
{
    struct v5_field fields[] = NIGHT_FIELDS;
    struct policy next;
    bool save = false;
    char tmp[PATH_MAX + 8];
    if (!v5_parse_form(form, fields, N_FIELDS, &save) || !decode(fields, &next))
        return V5_INVALID;
    if (save && !v5_prepare_yaml(tmp, fields, N_FIELDS)) return V5_IO_ERROR;
    pthread_mutex_lock(&lock);
    enum v5_result rc = apply(&next, save ? tmp : NULL);
    pthread_mutex_unlock(&lock);
    if (save && rc != V5_OK) unlink(tmp);
    return rc;
}

#define BOOL(b) ((b) ? "true" : "false")
int v5_night_status(char *out, size_t size)
{
    pthread_mutex_lock(&lock);
    bool same = cfg.mode == saved.mode && cfg.filter == saved.filter &&
        cfg.day_gain == saved.day_gain && cfg.night_gain == saved.night_gain &&
        cfg.day_delay == saved.day_delay && cfg.night_delay == saved.night_delay;
    int n = snprintf(out, size,
        "\"mode\":\"%s\",\"filter\":\"%s\",\"day_gain\":%u,\"night_gain\":%u,"
        "\"day_delay\":%u,\"night_delay\":%u,\"active\":%s,\"manual\":%s,"
        "\"grayscale\":%s,\"ircut\":%s,\"gain_milli\":%u,\"pending_s\":%u,"
        "\"day_pulses\":%u,\"night_pulses\":%u,\"fault\":%s,\"saved\":%s",
        modes[cfg.mode], filters[cfg.filter], cfg.day_gain, cfg.night_gain,
        cfg.day_delay, cfg.night_delay, BOOL(state.ready), BOOL(cfg.mode != AUTO),
        BOOL(state.gray), state.known ? BOOL(state.inserted) : "null", state.gain,
        state.since ? (unsigned)((state.last - state.since) / 1000) : 0,
        state.day_pulses, state.night_pulses, BOOL(state.fault), BOOL(same));
    pthread_mutex_unlock(&lock);
    return n;
}
#endif
