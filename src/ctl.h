/* nahimic-linux: control block shared between the LADSPA plugin and the TUI.
 *
 * The block lives in a POSIX shm object /dev/shm/nahimic-linux-ctl so the
 * plugin can be a plain signal processor with only four audio ports, while
 * the terminal UI changes mode and switches live. Writes from either side
 * are guarded by a seqlock (odd seq while a writer is active).
 */
#ifndef NH_CTL_H
#define NH_CTL_H

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define NH_CTL_MAGIC 0x4E484D31u  /* "NHM1" */
#define NH_CTL_PATH "/dev/shm/nahimic-linux-ctl"

/* Overridable so tests and debugging sessions do not fight the live instance. */
static inline const char *nh_ctl_path(void)
{
    const char *p = getenv("NAHIMIC_CTL_PATH");
    return (p && *p) ? p : NH_CTL_PATH;
}
#define NH_MAX_MODES 4
#define NH_MAX_BANDS 10
#define NH_MAX_PRESETS 32
#define NH_PRESET_CUSTOM (-1)
#define NH_NAME_LEN 32

enum {
    NH_SW_BYPASS = 0,
    NH_SW_MUTE,
    NH_SW_BASS,
    NH_SW_TREBLE,
    NH_SW_VOICE,
    NH_SW_EQ,
    NH_SW_DRC,
    NH_SW_PROTECT,
    NH_SW_LIMITER,
    NH_SW_COMP,        /* multiband compressor (stream stage) */
    NH_SW_SPATIAL,     /* upmix + binaural placement */
    NH_SW_WIDEN,       /* stereo widening */
    NH_SW_VBOOST,      /* volume boost */
    NH_SW_PEQ,         /* parametric correction EQ */
    NH_SW_COUNT
};

typedef struct {
    uint32_t magic;
    uint32_t version;

    /* ---- written by the TUI, read by the plugin ---- */
    volatile int32_t seq;
    int32_t mode;                       /* 0..NH_MAX_MODES-1 */
    int32_t sw[NH_SW_COUNT];            /* 0/1 toggles */
    int32_t eq_preset;                  /* index, or NH_PRESET_CUSTOM */
    float eq_custom[NH_MAX_BANDS];      /* dB, used when preset == custom */
    float bass_gain_db;
    float treble_gain_db;
    float voice_gain_db;
    float in_gain_db;
    float out_gain_db;
    float volume;                       /* 0..1, sink volume for bass enhancement */
    int32_t comp_bands;                 /* 2..5, defaults to 2 like the profiles */
    float spatial_angle;                /* virtual speaker angle in degrees */
    float widen_width;                  /* 0..1, side boost for stereo widening */
    float vboost_db;                    /* volume boost in dB */
    /* parametric correction EQ, ten slots, edited from the third panel page */
    int32_t peq_count;
    int32_t peq_on[NH_MAX_BANDS];
    int32_t peq_type[NH_MAX_BANDS];
    float peq_freq[NH_MAX_BANDS];
    float peq_gain[NH_MAX_BANDS];
    float peq_q[NH_MAX_BANDS];

    /* ---- written by the plugin, read by the TUI ---- */
    volatile int32_t alive;
    volatile int32_t tui_attached;      /* 1 while a TUI owns the control block */
    volatile float meter_peak_l, meter_peak_r;
    volatile float meter_rms_l, meter_rms_r;
    volatile float meter_gr_db;         /* current gain reduction */
    volatile float meter_prot_db;       /* protection attenuation */
    volatile float cpu_load;            /* 0..1 of the audio thread budget */
    volatile float sample_rate;         /* rate the host negotiated */
    volatile int32_t hop;               /* internal block size in frames */
    volatile int32_t xruns;

    char device[NH_NAME_LEN];           /* HWID of the loaded profile */
    char mode_name[NH_MAX_MODES][NH_NAME_LEN];
    char preset_name[NH_MAX_PRESETS][NH_NAME_LEN];
    int32_t preset_mode[NH_MAX_PRESETS];
    float preset_gain[NH_MAX_PRESETS][NH_MAX_BANDS];
    int32_t num_presets;
    int32_t num_modes;
} nh_ctl_t;

static inline void nh_ctl_defaults(nh_ctl_t *c)
{
    memset(c, 0, sizeof(*c));
    c->magic = NH_CTL_MAGIC;
    c->version = 1;
    c->mode = 0;
    c->sw[NH_SW_BASS] = 1;
    c->sw[NH_SW_TREBLE] = 1;
    c->sw[NH_SW_VOICE] = 1;
    c->sw[NH_SW_EQ] = 1;
    c->sw[NH_SW_DRC] = 1;
    c->sw[NH_SW_PROTECT] = 1;
    c->sw[NH_SW_LIMITER] = 1;
    c->eq_preset = NH_PRESET_CUSTOM;
    c->volume = 1.0f;
    c->comp_bands = 2;
    c->spatial_angle = 30.f;
    c->widen_width = 0.5f;
    c->vboost_db = 6.f;
    c->peq_count = NH_MAX_BANDS;
    for (int i = 0; i < NH_MAX_BANDS; i++) {
        c->peq_on[i] = 0;
        c->peq_type[i] = 7;          /* BQ_PEAK */
        c->peq_freq[i] = 1000.f;
        c->peq_gain[i] = 0.f;
        c->peq_q[i] = 1.f;
    }
}

/* Lock-free-ish snapshot helpers. A torn read is possible in theory but the
 * fields are independent scalars and the worst case is one block of stale
 * values, which is inaudible for the parameters we expose. */
static inline int nh_ctl_lock(nh_ctl_t *c)
{
    if (!c || c->magic != NH_CTL_MAGIC) return 0;
    c->seq++;
    __sync_synchronize();
    return 1;
}
static inline void nh_ctl_unlock(nh_ctl_t *c)
{
    __sync_synchronize();
    c->seq++;
}

/* ---------------------------------------------------------------- capture */
/* The microphone chain uses its own block so the render side stays untouched
 * and a mic filter can be loaded without a render filter or vice versa. */
#define NH_MIC_CTL_PATH "/dev/shm/nahimic-linux-mic"

static inline const char *nh_mic_ctl_path(void)
{
    const char *p = getenv("NAHIMIC_MIC_CTL_PATH");
    return (p && *p) ? p : NH_MIC_CTL_PATH;
}
#define NH_MIC_MAGIC 0x4E484D32u  /* "NHM2" */
#define NH_MIC_BANDS 10

enum {
    NH_MIC_NR = 0,      /* noise reduction runs before the gate, as in the original */
    NH_MIC_GATE,
    NH_MIC_EQ,
    NH_MIC_COMP,
    NH_MIC_MUTE,
    NH_MIC_SW_COUNT
};

typedef struct {
    uint32_t magic, version;

    /* written by the TUI */
    volatile int32_t seq;
    int32_t enabled;                 /* whole mic chain, off by default */
    int32_t sw[NH_MIC_SW_COUNT];
    int32_t gate_auto;
    float gate_thr_db;
    float gate_offset_db;
    float gate_depth_db;
    float gate_atk_s, gate_rel_s;
    float nr_over;                   /* subtraction strength */
    float nr_floor;                  /* gain floor, 0.0316 = -30 dB */
    float eq_gain[NH_MIC_BANDS];
    float comp_thr_db, comp_ref_db, comp_rate, comp_pre_db;
    float in_gain_db, out_gain_db;

    /* written by the plugin */
    volatile int32_t alive;
    volatile int32_t tui_attached;
    volatile float meter_peak_l, meter_peak_r;
    volatile float meter_gate_db;      /* current gate attenuation */
    volatile float meter_nr_db;        /* current noise reduction gain */
    volatile float meter_comp_gr_db;   /* current compressor reduction */
    volatile float floor_db;
    volatile int32_t floor_estimating;
    volatile float cpu_load;
    volatile float sample_rate;
    char device[NH_NAME_LEN];
} nh_mic_ctl_t;

static inline void nh_mic_ctl_defaults(nh_mic_ctl_t *c)
{
    memset(c, 0, sizeof(*c));
    c->magic = NH_MIC_MAGIC;
    c->version = 1;
    c->enabled = 0;                  /* the user asked for off by default */
    c->sw[NH_MIC_NR] = 1;
    c->sw[NH_MIC_GATE] = 1;
    c->sw[NH_MIC_EQ] = 1;
    c->sw[NH_MIC_COMP] = 1;
    c->sw[NH_MIC_MUTE] = 0;
    c->gate_auto = 1;
    c->gate_thr_db = -45.f;
    c->gate_offset_db = 10.f;
    c->gate_depth_db = 24.f;
    c->gate_atk_s = 0.005f;
    c->gate_rel_s = 0.15f;
    c->nr_over = 1.5f;
    c->nr_floor = 0.0316f;           /* the value in the shipped Global.nsx */
    c->comp_thr_db = -36.f;
    c->comp_ref_db = -12.f;
    c->comp_rate = 0.5f;
    c->comp_pre_db = 0.f;
}

#endif
