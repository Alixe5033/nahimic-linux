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
#include <string.h>

#define NH_CTL_MAGIC 0x4E484D31u  /* "NHM1" */
#define NH_CTL_PATH "/dev/shm/nahimic-linux-ctl"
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

#endif
