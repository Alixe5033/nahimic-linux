/* nahimic-linux: microphone chain as a second LADSPA plugin.
 *
 * Follows the capture side of the original: noise gate, ten band capture EQ,
 * a two band capture compressor (200 Hz split, -36 dB threshold, -12 dB
 * reference, 0.5 rate, the values the shipped profiles use) and mute.
 * Ambient noise reduction, AEC and beamforming are separate features and are
 * not part of this chain.
 *
 * The whole chain is off unless the control block says otherwise, so loading
 * it changes nothing until it is switched on.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>

#include "ctl.h"
#include "device.h"
#include "dsp.h"
#include "ini.h"
#include "ladspa.h"
#include "profiles.h"

#define MIC_HOP 256

static const LADSPA_PortDescriptor mic_ports[] = {
    LADSPA_PORT_INPUT | LADSPA_PORT_AUDIO,
    LADSPA_PORT_INPUT | LADSPA_PORT_AUDIO,
    LADSPA_PORT_OUTPUT | LADSPA_PORT_AUDIO,
    LADSPA_PORT_OUTPUT | LADSPA_PORT_AUDIO,
};

static const char *mic_port_names[] = { "Input L", "Input R", "Output L", "Output R" };
static const LADSPA_PortRangeHint mic_hints[] = { { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 } };

typedef struct mic_inst mic_inst_t;

typedef struct {
    float in_gain_db, out_gain_db;
    int enabled, nr_on, gate_on, eq_on, comp_on, mute;
    float nr_over, nr_floor;
    float gate_thr_db, gate_offset_db, gate_depth_db, gate_atk_s, gate_rel_s;
    int gate_auto;
    float eq_db[NH_MIC_BANDS];
    float comp_thr_db, comp_ref_db, comp_rate, comp_pre_db;
} mic_params_t;

struct mic_inst {
    float fs;
    const float *in[2];
    float *out[2];

    nh_mic_ctl_t *ctl;
    int ctl_fd;
    ino_t ctl_ino;
    nh_ini_t ini;

    nh_nr_t nr;
    int nr_ready;
    float a_nr_over, a_nr_floor;
    float inb[2][MIC_HOP], outb[2][MIC_HOP];
    int fill;
    nh_gate_t gate;
    nh_bq_t eq[NH_MIC_BANDS][2];
    nh_mbcomp_t comp;
    nh_xover_t comp_xo[2];

    float a_in_gain, a_out_gain;
    float a_eq[NH_MIC_BANDS];
    int a_comp_on;

    float peak[2];
    double cpu_acc;
    struct timespec cpu_win_start;
    int have_win;
};

/* ------------------------------------------------------------- control */

static void mic_ctl_close(mic_inst_t *s)
{
    if (s->ctl) munmap(s->ctl, sizeof(nh_mic_ctl_t));
    if (s->ctl_fd >= 0) close(s->ctl_fd);
    s->ctl = NULL;
    s->ctl_fd = -1;
}

static void mic_ctl_open(mic_inst_t *s)
{
    mic_ctl_close(s);
    int fd = open(nh_mic_ctl_path(), O_RDWR);
    int created = 0;
    if (fd < 0) { fd = open(nh_mic_ctl_path(), O_RDWR | O_CREAT, 0666); created = 1; }
    if (fd < 0) return;
    struct stat st;
    if (fstat(fd, &st) != 0) { close(fd); return; }
    if ((size_t)st.st_size < sizeof(nh_mic_ctl_t)) {
        if (ftruncate(fd, (off_t)sizeof(nh_mic_ctl_t)) != 0) { close(fd); return; }
        created = 1;
    }
    void *p = mmap(NULL, sizeof(nh_mic_ctl_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) { close(fd); return; }
    s->ctl = p;
    s->ctl_fd = fd;
    s->ctl_ino = st.st_ino;
    if (created || s->ctl->magic != NH_MIC_MAGIC) nh_mic_ctl_defaults(s->ctl);
    s->ctl->sample_rate = s->fs;
    s->ctl->alive = 1;
}

static void mic_ctl_maybe_reopen(mic_inst_t *s)
{
    struct stat st;
    if (stat(nh_mic_ctl_path(), &st) != 0) { if (s->ctl) mic_ctl_close(s); return; }
    if (!s->ctl || st.st_ino != s->ctl_ino) {
        mic_ctl_open(s);
        /* the render side publishes the machine's id; reuse it for display */
        if (s->ctl && s->ctl->magic == NH_MIC_MAGIC && !s->ctl->device[0]) {
            char hwid[64];
            if (nh_device_select(hwid, sizeof hwid))
                snprintf(s->ctl->device, NH_NAME_LEN, "%.*s", NH_NAME_LEN - 1, hwid);
        }
    }
}

static void mic_read_params(mic_inst_t *s, mic_params_t *p)
{
    memset(p, 0, sizeof(*p));
    if (s->ctl && s->ctl->magic == NH_MIC_MAGIC && s->ctl->tui_attached) {
        p->enabled = s->ctl->enabled;
        p->nr_on = s->ctl->sw[NH_MIC_NR];
        p->nr_over = s->ctl->nr_over;
        p->nr_floor = s->ctl->nr_floor;
        p->gate_on = s->ctl->sw[NH_MIC_GATE];
        p->eq_on = s->ctl->sw[NH_MIC_EQ];
        p->comp_on = s->ctl->sw[NH_MIC_COMP];
        p->mute = s->ctl->sw[NH_MIC_MUTE];
        p->gate_auto = s->ctl->gate_auto;
        p->gate_thr_db = s->ctl->gate_thr_db;
        p->gate_offset_db = s->ctl->gate_offset_db;
        p->gate_depth_db = s->ctl->gate_depth_db;
        p->gate_atk_s = s->ctl->gate_atk_s;
        p->gate_rel_s = s->ctl->gate_rel_s;
        for (int i = 0; i < NH_MIC_BANDS; i++) p->eq_db[i] = s->ctl->eq_gain[i];
        p->comp_thr_db = s->ctl->comp_thr_db;
        p->comp_ref_db = s->ctl->comp_ref_db;
        p->comp_rate = s->ctl->comp_rate;
        p->comp_pre_db = s->ctl->comp_pre_db;
        p->in_gain_db = s->ctl->in_gain_db;
        p->out_gain_db = s->ctl->out_gain_db;
        return;
    }
    /* config file fallback: everything off unless the file says otherwise */
    p->enabled = nh_ini_get_int(&s->ini, "mic_enabled", 0);
    p->nr_on = nh_ini_get_int(&s->ini, "mic_nr", 1);
    p->nr_over = nh_ini_get_float(&s->ini, "mic_nr_over", 1.5f);
    p->nr_floor = nh_ini_get_float(&s->ini, "mic_nr_floor", 0.0316f);
    p->gate_on = nh_ini_get_int(&s->ini, "mic_gate", 1);
    p->eq_on = nh_ini_get_int(&s->ini, "mic_eq", 1);
    p->comp_on = nh_ini_get_int(&s->ini, "mic_comp", 1);
    p->mute = nh_ini_get_int(&s->ini, "mic_mute", 0);
    p->gate_auto = nh_ini_get_int(&s->ini, "mic_gate_auto", 1);
    p->gate_thr_db = nh_ini_get_float(&s->ini, "mic_gate_thr_db", -45.f);
    p->gate_offset_db = nh_ini_get_float(&s->ini, "mic_gate_offset_db", 10.f);
    p->gate_depth_db = nh_ini_get_float(&s->ini, "mic_gate_depth_db", 24.f);
    p->gate_atk_s = nh_ini_get_float(&s->ini, "mic_gate_attack_s", 0.005f);
    p->gate_rel_s = nh_ini_get_float(&s->ini, "mic_gate_release_s", 0.15f);
    for (int i = 0; i < NH_MIC_BANDS; i++) {
        char key[32];
        snprintf(key, sizeof key, "mic_eq_band%d", i);
        p->eq_db[i] = nh_ini_get_float(&s->ini, key, 0.f);
    }
    p->comp_thr_db = nh_ini_get_float(&s->ini, "mic_comp_thr_db", -36.f);
    p->comp_ref_db = nh_ini_get_float(&s->ini, "mic_comp_ref_db", -12.f);
    p->comp_rate = nh_ini_get_float(&s->ini, "mic_comp_rate", 0.5f);
    p->comp_pre_db = nh_ini_get_float(&s->ini, "mic_comp_pre_db", 0.f);
    p->in_gain_db = nh_ini_get_float(&s->ini, "mic_in_gain_db", 0.f);
    p->out_gain_db = nh_ini_get_float(&s->ini, "mic_out_gain_db", 0.f);
}

/* ------------------------------------------------------------- processing */

static void mic_apply(mic_inst_t *s, const mic_params_t *p)
{
    const double fs = s->fs;
    if (p->in_gain_db != s->a_in_gain) { s->a_in_gain = p->in_gain_db; }
    if (p->out_gain_db != s->a_out_gain) { s->a_out_gain = p->out_gain_db; }

    for (int b = 0; b < NH_MIC_BANDS; b++) {
        if (p->eq_db[b] != s->a_eq[b]) {
            for (int ch = 0; ch < 2; ch++)
                s->eq[b][ch].c = nh_bq_design(BQ_PEAK, nahimic_eq_band_hz[b], 1.4,
                                              p->eq_db[b], 1.0, fs);
            s->a_eq[b] = p->eq_db[b];
        }
    }

    if (p->nr_over != s->a_nr_over || p->nr_floor != s->a_nr_floor) {
        nh_nr_cfg_t nc = { .floor_gain = p->nr_floor > 0.f ? p->nr_floor : 0.0316f,
                           .over_factor = p->nr_over, .wonder_wall = 1.f,
                           .comp_gain_db = 0.f, .stat_period_s = 0.3f,
                           .pow_avg_s = 0.3f, .snr_avg_s = 0.5f };
        if (nh_nr_init(&s->nr, s->fs, &nc) == 0) s->nr_ready = 1;
        s->a_nr_over = p->nr_over;
        s->a_nr_floor = p->nr_floor;
    }

    nh_gate_cfg_t gc = { .manual_thr_db = p->gate_thr_db, .offset_db = p->gate_offset_db,
                         .depth_db = p->gate_depth_db, .atk_s = p->gate_atk_s,
                         .rel_s = p->gate_rel_s, .auto_thr = p->gate_auto };
    /* keep the gate's gain when only the threshold moved, re-init otherwise */
    if (gc.depth_db != s->gate.cfg.depth_db || gc.atk_s != s->gate.cfg.atk_s ||
        gc.rel_s != s->gate.cfg.rel_s) {
        float keep = s->gate.gain_lin;
        nh_gate_init(&s->gate, s->fs, &gc);
        s->gate.gain_lin = keep;
    } else {
        s->gate.cfg = gc;
    }

    if (p->comp_on != s->a_comp_on) {
        nh_mbcomp_band_t cfg[2] = {
            { .thr_db = p->comp_thr_db, .ref_db = p->comp_ref_db, .rate = p->comp_rate,
              .pre_gain_db = p->comp_pre_db, .atk_s = 0.01f, .rel_s = 0.15f },
            { .thr_db = p->comp_thr_db, .ref_db = p->comp_ref_db, .rate = p->comp_rate,
              .pre_gain_db = p->comp_pre_db, .atk_s = 0.005f, .rel_s = 0.05f },
        };
        float xo[1] = { 200.f };
        nh_mbcomp_init(&s->comp, s->fs, 2, xo, cfg, 0.f);
        s->a_comp_on = p->comp_on;
    }
}

/* One hop: noise reduction works on the block, the rest stays per sample. */
static void mic_process_hop(mic_inst_t *s)
{
    const int n = MIC_HOP;
    mic_params_t p;
    mic_read_params(s, &p);

    if (!p.enabled) {
        for (int i = 0; i < n; i++) {
            s->outb[0][i] = s->inb[0][i];
            s->outb[1][i] = s->inb[1][i];
        }
        return;
    }

    mic_apply(s, &p);

    if (p.nr_on && s->nr_ready) nh_nr_run(&s->nr, s->inb[0], s->inb[1]);

    float gl = nh_db_to_lin(p.in_gain_db) * (p.mute ? 0.f : 1.f);
    float go = nh_db_to_lin(p.out_gain_db);
    float gpeak = 0.f;
    for (int i = 0; i < n; i++) {
        float xl = s->inb[0][i] * gl, xr = s->inb[1][i] * gl;
        if (p.gate_on) nh_gate_run(&s->gate, &xl, &xr, s->fs);
        if (p.eq_on) {
            for (int b = 0; b < NH_MIC_BANDS; b++) {
                xl = nh_bq_run(&s->eq[b][0], xl);
                xr = nh_bq_run(&s->eq[b][1], xr);
            }
        }
        if (p.comp_on) nh_mbcomp_run(&s->comp, &xl, &xr);
        xl *= go;
        xr *= go;
        s->outb[0][i] = xl;
        s->outb[1][i] = xr;
        float a = fabsf(xl) > fabsf(xr) ? fabsf(xl) : fabsf(xr);
        if (a > gpeak) gpeak = a;
    }
    s->peak[0] = gpeak;
    s->peak[1] = gpeak;
}

/* ----------------------------------------------------------------- LADSPA */

static LADSPA_Handle mic_instantiate(const LADSPA_Descriptor *d, unsigned long fs);
static void mic_connect_port(LADSPA_Handle h, unsigned long port, float *data);
static void mic_activate(LADSPA_Handle h);
static void mic_run(LADSPA_Handle h, unsigned long n)
{
    mic_inst_t *s = h;
    if (!s->out[0] || !s->out[1]) return;
    static float zeros[MIC_HOP];
    const float *il = s->in[0] ? s->in[0] : zeros;
    const float *ir = s->in[1] ? s->in[1] : zeros;

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (unsigned long i = 0; i < n; i++) {
        if (s->fill == MIC_HOP) {
            mic_process_hop(s);
            s->fill = 0;
        }
        s->out[0][i] = s->outb[0][s->fill];
        s->out[1][i] = s->outb[1][s->fill];
        s->inb[0][s->fill] = il[i];
        s->inb[1][s->fill] = ir[i];
        s->fill++;
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);

    if (s->ctl && s->ctl->magic == NH_MIC_MAGIC) {
        s->ctl->meter_peak_l = s->peak[0];
        s->ctl->meter_peak_r = s->peak[1];
        s->ctl->meter_gate_db = s->gate.gain_db;
        s->ctl->meter_nr_db = s->nr_ready ? s->nr.nr_db : 0.f;
        s->ctl->floor_db = s->gate.floor_db;
        s->ctl->floor_estimating = s->gate.cfg.auto_thr && s->gate.floor_db < -80.f;
        s->ctl->sample_rate = s->fs;
        s->ctl->alive = 1;

        double dt = (double)(t1.tv_sec - t0.tv_sec) + 1e-9 * (double)(t1.tv_nsec - t0.tv_nsec);
        if (!s->have_win) { s->cpu_win_start = t1; s->have_win = 1; s->cpu_acc = 0.0; }
        s->cpu_acc += dt;
        double wall = (double)(t1.tv_sec - s->cpu_win_start.tv_sec) +
                      1e-9 * (double)(t1.tv_nsec - s->cpu_win_start.tv_nsec);
        if (wall > 0.25) {
            s->ctl->cpu_load = (float)(s->cpu_acc / wall > 1.0 ? 1.0 : s->cpu_acc / wall);
            s->cpu_win_start = t1;
            s->cpu_acc = 0.0;
        }
    }
    mic_ctl_maybe_reopen(s);
}

static void mic_cleanup(LADSPA_Handle h);

static const LADSPA_Descriptor mic_descriptor = {
    0x4E484D02, "nahimic_capture_chain", LADSPA_PROPERTY_HARD_RT_CAPABLE,
    "Nahimic capture chain (gate, EQ, compressor)", "nahimic-linux", "GPL-2.0-or-later",
    4, mic_ports, mic_port_names, mic_hints, NULL,
    mic_instantiate, mic_connect_port, mic_activate, mic_run, NULL, NULL, NULL, mic_cleanup,
};

static LADSPA_Handle mic_instantiate(const LADSPA_Descriptor *d, unsigned long fs)
{
    (void)d;
    mic_inst_t *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->fs = (float)fs;
    s->ctl_fd = -1;
    nh_ini_init(&s->ini);
    nh_ini_load(&s->ini, nh_config_path());

    nh_nr_cfg_t nc = { .floor_gain = 0.0316f, .over_factor = 1.5f, .wonder_wall = 1.f,
                       .comp_gain_db = 0.f, .stat_period_s = 0.3f, .pow_avg_s = 0.3f,
                       .snr_avg_s = 0.5f };
    if (nh_nr_init(&s->nr, s->fs, &nc) == 0) s->nr_ready = 1;
    s->a_nr_over = 1.5f;
    s->a_nr_floor = 0.0316f;

    nh_gate_cfg_t gc = { .manual_thr_db = -45.f, .offset_db = 10.f, .depth_db = 24.f,
                         .atk_s = 0.005f, .rel_s = 0.15f, .auto_thr = 1 };
    nh_gate_init(&s->gate, s->fs, &gc);

    nh_mbcomp_band_t cfg[2] = {
        { .thr_db = -36.f, .ref_db = -12.f, .rate = 0.5f, .pre_gain_db = 0.f,
          .atk_s = 0.01f, .rel_s = 0.15f },
        { .thr_db = -36.f, .ref_db = -12.f, .rate = 0.5f, .pre_gain_db = 0.f,
          .atk_s = 0.005f, .rel_s = 0.05f },
    };
    float xo[1] = { 200.f };
    nh_mbcomp_init(&s->comp, s->fs, 2, xo, cfg, 0.f);
    s->a_comp_on = 1;

    for (int b = 0; b < NH_MIC_BANDS; b++) s->a_eq[b] = 1e9f;

    mic_ctl_open(s);
    if (getenv("NAHIMIC_MIC_DEBUG"))
        fprintf(stderr, "nahimic mic: instantiated fs=%lu ctl=%p inited=%d\n",
                fs, (void *)s->ctl, s->comp.bands);
    return s;
}

static void mic_connect_port(LADSPA_Handle h, unsigned long port, float *data)
{
    mic_inst_t *s = h;
    switch (port) {
    case 0: s->in[0] = data; break;
    case 1: s->in[1] = data; break;
    case 2: s->out[0] = data; break;
    case 3: s->out[1] = data; break;
    default: break;
    }
}

static void mic_activate(LADSPA_Handle h)
{
    mic_inst_t *s = h;
    nh_gate_reset(&s->gate);
    nh_mbcomp_reset(&s->comp);
    if (s->nr_ready) nh_nr_reset(&s->nr);
    s->fill = 0;
    memset(s->inb, 0, sizeof s->inb);
    memset(s->outb, 0, sizeof s->outb);
    for (int b = 0; b < NH_MIC_BANDS; b++) { nh_bq_reset(&s->eq[b][0]); nh_bq_reset(&s->eq[b][1]); }
}

static void mic_cleanup(LADSPA_Handle h)
{
    mic_inst_t *s = h;
    if (!s) return;
    if (s->ctl) s->ctl->alive = 0;
    mic_ctl_close(s);
    nh_ini_free(&s->ini);
    if (s->nr_ready) nh_nr_free(&s->nr);
    free(s);
}

/* PipeWire's filter-chain only picks up the first descriptor of a plugin
 * library, so the capture chain ships as its own .so with its own export. */
__attribute__((visibility("default")))
const LADSPA_Descriptor *ladspa_descriptor(unsigned long index)
{
    return index == 0 ? &mic_descriptor : NULL;
}
