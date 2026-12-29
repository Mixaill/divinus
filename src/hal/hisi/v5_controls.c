/* IMX585, B040. Keep requested attributes separate from the latest 3A result. */
#ifdef DIVINUS_HISI_V5
#include "../../app_config.h"
#include "v5_controls.h"
#include "v5_sensor.h"
#include "ss_mpi_ae.h"
#include "ss_mpi_awb.h"
#include "ss_mpi_isp.h"
#include "ss_mpi_sys.h"

enum { US, AGAIN, DGAIN, ISP, R, GR, GB, B, NUM };
static const char *const keys[] = {"us","again","dgain","isp_gain","r","gr","gb","b"};
static const char *const profiles[] = {"auto", "grey2178", "classic2178"};
/* Signed magnitude, unity 256. Only the measured Linear 4K30 matrices. */
static const td_u16 matrices[][9] = {
    {394,32845,32829,32939,475,32816,33,33001,456},
    {386,32832,32834,32936,471,32815,25,33002,465}
};

struct controls {
    unsigned ae, wb, ccm, value[NUM];
};
struct attrs {
    ot_isp_exposure_attr ae;
    ot_isp_wb_attr wb;
    ot_isp_color_matrix_attr ccm;
};

static struct controls saved;
static unsigned limit[NUM], rate;
static const unsigned minimum[] = {150,1024,1024,1024,1,1,1,1};
static int sensor_mode;
static bool presets, skipped;

static int read_attrs(struct attrs *a)
{
    return ss_mpi_isp_get_exposure_attr(0, &a->ae) ||
           ss_mpi_isp_get_wb_attr(0, &a->wb) || ss_mpi_isp_get_ccm_attr(0, &a->ccm);
}

int v5_measure(struct v5_reading *out)
{
    ot_isp_exp_info ae = {0};
    ot_isp_wb_info wb = {0};
    td_u64 pts, end;
    if (ss_mpi_sys_get_cur_pts(&pts) || ss_mpi_isp_query_exposure_info(0, &ae) ||
        ss_mpi_isp_query_wb_info(0, &wb) || ss_mpi_sys_get_cur_pts(&end)) return -1;
    int m[9];
    for (unsigned i = 0; i < 9; i++)
        m[i] = wb.ccm[i] & 0x8000 ? -(wb.ccm[i] & 0x7fff) : wb.ccm[i];
    out->start = pts;
    out->end = end;
    int n = snprintf(out->json, sizeof(out->json),
        "{\"pts\":%llu,\"end_pts\":%llu,\"us\":%u,\"again\":%u,\"dgain\":%u,"
        "\"isp_gain\":%u,\"iso\":%u,\"wb\":[%u,%u,%u,%u],\"temperature\":%u,"
        "\"ccm\":[%d,%d,%d,%d,%d,%d,%d,%d,%d]}",
        (unsigned long long)pts, (unsigned long long)end, ae.exp_time, ae.a_gain, ae.d_gain,
        ae.isp_d_gain, ae.iso, wb.r_gain, wb.gr_gain, wb.gb_gain, wb.b_gain, wb.color_temp,
        m[0],m[1],m[2],m[3],m[4],m[5],m[6],m[7],m[8]);
    return n > 0 && (size_t)n < sizeof(out->json) ? 0 : -1;
}

static struct controls from_attrs(const struct attrs *a)
{
    const ot_isp_me_attr *e = &a->ae.manual_attr;
    const ot_isp_mwb_attr *w = &a->wb.manual_attr;
    struct controls c = {
        .ae = a->ae.op_type == OT_OP_MODE_MANUAL,
        .wb = a->wb.op_type == OT_OP_MODE_MANUAL,
        .value = {e->exp_time, e->a_gain, e->d_gain, e->isp_d_gain,
                  w->r_gain, w->gr_gain, w->gb_gain, w->b_gain}
    };
    if (a->ccm.op_type == OT_OP_MODE_MANUAL) {
        c.ccm = 3;
        for (unsigned i = 0; i < 2; i++)
            if (!memcmp(matrices[i], a->ccm.manual_attr.ccm, sizeof(matrices[i]))) c.ccm = i + 1;
    }
    if (!c.ae) {
        c.value[US] = limit[US] < 10000 ? limit[US] : 10000;
        c.value[AGAIN] = c.value[DGAIN] = c.value[ISP] = 1024;
    }
    if (!c.wb) c.value[R] = c.value[GR] = c.value[GB] = c.value[B] = 256;
    return c;
}

static bool equal(const struct controls *a, const struct controls *b)
{
    return a->ae == b->ae && a->wb == b->wb && a->ccm == b->ccm &&
           !memcmp(a->value, b->value, sizeof(a->value));
}

static bool parse(struct controls *c, struct v5_field *f)
{
    unsigned fps;
    if (strcmp(f[0].value, v5_mode_names[sensor_mode]) ||
        !v5_number(f[1].value, rate, rate, &fps)) return false;
    c->ae = !strcmp(f[2].value, "manual");
    c->wb = !strcmp(f[3].value, "manual");
    if ((!c->ae && strcmp(f[2].value, "auto")) || (!c->wb && strcmp(f[3].value, "auto")) ||
        (c->ae && sensor_mode == V5_DOL2)) return false;
    for (c->ccm = 0; c->ccm < 3 && strcmp(f[4].value, profiles[c->ccm]); c->ccm++) {}
    if (c->ccm >= 3 || (c->ccm && !presets)) return false;
    for (unsigned i = 0; i < NUM; i++)
        if (!v5_number(f[i+5].value, minimum[i], limit[i], &c->value[i])) return false;
    return true;
}

static enum v5_result apply(const struct controls *c, bool save, const char *encoded)
{
    struct attrs old, check;
    if (read_attrs(&old) || old.ae.bypass || old.wb.bypass) return V5_DRIVER_ERROR;
    struct attrs a = old;
    const unsigned *v = c->value;
    a.ae.op_type = c->ae ? OT_OP_MODE_MANUAL : OT_OP_MODE_AUTO;
    a.wb.op_type = c->wb ? OT_OP_MODE_MANUAL : OT_OP_MODE_AUTO;
    a.ccm.op_type = c->ccm ? OT_OP_MODE_MANUAL : OT_OP_MODE_AUTO;
    if (c->ae) a.ae.manual_attr = (ot_isp_me_attr){
        .exp_time_op_type = OT_OP_MODE_MANUAL, .a_gain_op_type = OT_OP_MODE_MANUAL,
        .d_gain_op_type = OT_OP_MODE_MANUAL, .ispd_gain_op_type = OT_OP_MODE_MANUAL,
        .exp_time = v[US], .a_gain = v[AGAIN], .d_gain = v[DGAIN], .isp_d_gain = v[ISP]
    };
    if (c->wb) a.wb.manual_attr = (ot_isp_mwb_attr){
        .r_gain = v[R], .gr_gain = v[GR], .gb_gain = v[GB], .b_gain = v[B]
    };
    if (c->ccm) {
        a.ccm.manual_attr.sat_en = TD_FALSE;
        memcpy(a.ccm.manual_attr.ccm, matrices[c->ccm-1], sizeof(matrices[0]));
    }

    enum v5_result rc = V5_DRIVER_ERROR;
    if (ss_mpi_isp_set_exposure_attr(0, &a.ae) || ss_mpi_isp_set_wb_attr(0, &a.wb) ||
        ss_mpi_isp_set_ccm_attr(0, &a.ccm) || read_attrs(&check) ||
        check.ae.bypass || check.wb.bypass || check.ae.op_type != a.ae.op_type ||
        check.wb.op_type != a.wb.op_type || check.ccm.op_type != a.ccm.op_type ||
        (c->ae && memcmp(&check.ae.manual_attr, &a.ae.manual_attr, sizeof(a.ae.manual_attr))) ||
        (c->wb && memcmp(&check.wb.manual_attr, &a.wb.manual_attr, sizeof(a.wb.manual_attr))) ||
        (c->ccm && (check.ccm.manual_attr.sat_en ||
         memcmp(check.ccm.manual_attr.ccm, a.ccm.manual_attr.ccm, sizeof(matrices[0]))))) goto undo;
    if (save) {
        struct v5_field field = {"isp", "controls", encoded};
        rc = v5_save_options(&field, 1);
        if (rc != V5_OK) goto undo;
        saved = from_attrs(&check);
        skipped = false;
    }
    return V5_OK;
undo:
    if (ss_mpi_isp_set_ccm_attr(0, &old.ccm)) rc = V5_ROLLBACK_ERROR;
    if (ss_mpi_isp_set_wb_attr(0, &old.wb)) rc = V5_ROLLBACK_ERROR;
    if (ss_mpi_isp_set_exposure_attr(0, &old.ae)) rc = V5_ROLLBACK_ERROR;
    return rc;
}

void v5_controls_init(int mode, unsigned fps)
{
    sensor_mode = mode;
    rate = fps;
    presets = mode == V5_LINEAR && fps == 30;
    bool clear = mode == V5_HDR12 || mode == V5_HDR16;
    /* Fixed frame rate, SHR minimum 8 (16 in Clear HDR). Restrict the
     * gain combination to the sensor's common code range. */
    unsigned lines = clear || fps > 30 ? 135000 : 67500;
    unsigned vmax = (lines / fps) & ~(clear ? 3u : 1u);
    limit[US] = (unsigned)(((vmax - (clear ? 16 : 8)) * 1000000ULL + lines/2) / lines);
    limit[AGAIN] = clear ? 7333 : 182272;
    limit[DGAIN] = clear ? 1024 : 16384;
    limit[ISP] = 2048;
    for (unsigned i = R; i <= B; i++) limit[i] = 4095;
    struct attrs a;
    skipped = false;
    if (read_attrs(&a)) { skipped = true; return; }
    saved = from_attrs(&a);
    FILE *f = fopen(app_config_path, "r");
    struct IniConfig ini = {0};
    if (!f || !open_config(&ini, &f)) return;
    char data[160];
    bool present = !find_sections(&ini) && !parse_param_value_n(&ini, "isp", "controls", data, sizeof(data));
    free(ini.str);
    if (!present) return;
    struct v5_field fields[5 + NUM];
    char *rest = data;
    for (unsigned i = 0; i < 5 + NUM; i++) {
        fields[i].value = strsep(&rest, "-");
        if (!fields[i].value || !*fields[i].value) { skipped = true; return; }
    }
    struct controls c;
    skipped = rest || !parse(&c, fields) || apply(&c, false, NULL) != V5_OK || read_attrs(&a);
    if (!skipped) saved = from_attrs(&a);
}

enum v5_result v5_controls_write(char *form)
{
    struct v5_field fields[5 + NUM] = {
        {.key="sensor"}, {.key="rate"}, {.key="ae"}, {.key="wb"}, {.key="ccm"}
    };
    for (unsigned i = 0; i < NUM; i++) fields[i+5].key = keys[i];
    struct controls c;
    bool save;
    if (!v5_parse_form(form, fields, 5 + NUM, &save) || !parse(&c, fields)) return V5_INVALID;
    char encoded[160];
    int n = 0;
    for (unsigned i = 0; i < 5 + NUM; i++) {
        int len = snprintf(encoded+n, sizeof(encoded)-n, "%s%s", i ? "-" : "", fields[i].value);
        if (len < 0 || (size_t)len >= sizeof(encoded)-n) return V5_INVALID;
        n += len;
    }
    return apply(&c, save, encoded);
}

int v5_controls_status(char *out, size_t size)
{
    struct attrs a;
    struct v5_reading actual;
    if (v5_measure(&actual) || read_attrs(&a)) return -1;
    struct controls c = from_attrs(&a);
    const unsigned *v = c.value;
    return snprintf(out, size,
        ",\"sensor\":\"%s\",\"rate\":%u,\"manual_ae\":%s,\"presets\":%s,"
        "\"ae\":\"%s\",\"wb\":\"%s\",\"ccm\":\"%s\","
        "\"us\":%u,\"again\":%u,\"dgain\":%u,\"isp_gain\":%u,"
        "\"r\":%u,\"gr\":%u,\"gb\":%u,\"b\":%u,"
        "\"limits\":{\"us\":[150,%u],\"again\":[1024,%u],\"dgain\":[1024,%u],"
        "\"isp_gain\":[1024,2048],\"wb\":[1,4095]},\"actual\":%s,"
        "\"controls_saved\":%s,\"controls_skipped\":%s",
        v5_mode_names[sensor_mode], rate, sensor_mode == V5_DOL2 ? "false" : "true",
        presets ? "true" : "false", c.ae ? "manual" : "auto", c.wb ? "manual" : "auto",
        c.ccm < 3 ? profiles[c.ccm] : "external",
        v[US],v[AGAIN],v[DGAIN],v[ISP],v[R],v[GR],v[GB],v[B],
        limit[US],limit[AGAIN],limit[DGAIN],actual.json,
        !skipped && equal(&c, &saved) ? "true" : "false", skipped ? "true" : "false");
}
#endif
