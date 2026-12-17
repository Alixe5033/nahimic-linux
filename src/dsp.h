/* nahimic-linux: DSP primitives
 *
 * Everything here is float32, block based, allocation free after init.
 * Biquads follow the RBJ cookbook in double precision, same as the
 * original SignalPrimitives::BiQuadParameters::GenTaps.
 */
#ifndef NH_DSP_H
#define NH_DSP_H

#include <stdint.h>
#include <stddef.h>
#include <math.h>

/* ---------------------------------------------------------------- biquad */

enum {
    BQ_LPF = 1,
    BQ_HPF,
    BQ_BPF_SKIRT,
    BQ_BPF_PEAK,
    BQ_NOTCH,
    BQ_APF,
    BQ_PEAK,
    BQ_LOWSHELF,
    BQ_HIGHSHELF,
};

typedef struct {
    float b0, b1, b2, a1, a2; /* normalised by a0 */
} nh_bq_coef_t;

typedef struct {
    nh_bq_coef_t c;
    float z1, z2;
} nh_bq_t;

/* design: type is BQ_*, q_or_bw is Q for BQ_LPF/HPF/APF and bandwidth in
 * octaves for the types that use it, gain_db only for BQ_PEAK/shelves,
 * shelf_s is the shelf slope S (ignored for other types). */
nh_bq_coef_t nh_bq_design(int type, double freq, double q_or_bw, double gain_db,
                          double shelf_s, double fs);
static inline float nh_bq_run(nh_bq_t *s, float x)
{
    float y = s->c.b0 * x + s->z1;
    s->z1 = s->c.b1 * x - s->c.a1 * y + s->z2;
    s->z2 = s->c.b2 * x - s->c.a2 * y;
    return y;
}
static inline void nh_bq_reset(nh_bq_t *s) { s->z1 = s->z2 = 0.f; }

/* scale the numerator (gain compensation) */
static inline void nh_bq_scale(nh_bq_coef_t *c, float g)
{
    c->b0 *= g; c->b1 *= g; c->b2 *= g;
}

/* ------------------------------------------------------------------- fft */

typedef struct {
    int n, log2n;
    float *re, *im;      /* scratch, size n */
    float *cos_t, *sin_t; /* n/2 twiddles, plus packed stages for SIMD */
    int *rev;            /* bit reversal table, size n */
} nh_fft_t;

int nh_fft_init(nh_fft_t *f, int n);
void nh_fft_free(nh_fft_t *f);
void nh_fft_run(nh_fft_t *f, const float *in_re, const float *in_im,
                float *out_re, float *out_im, int inverse);

/* ------------------------------------------------ partitioned convolution */

typedef struct {
    int parts;   /* number of partitions */
    int block;   /* hop size E */
    int n;       /* fft size 2*E */
    nh_fft_t fft;
    float *hr, *hi;     /* partition spectra, parts*n */
    float *xr, *xi;     /* input spectra ring, parts*n */
    float *ar, *ai;     /* accumulator, n */
    float *ytd;         /* time-domain tail, n */
    float *hist;        /* last input block, E */
    int pos;
    float *tmp_in, *tmp_out;
    /* Optional AVX-512 path: coefficients ordered by 16-bin tile then
     * partition, allocated once at init only when the size limits fit and
     * all coefficient spectra are bit-exact symmetric; the original
     * spectra above stay intact and the full input ring is still stored. */
    float *hr512, *hi512;
    unsigned char *ring_sym; /* per ring slot exact symmetry flags */
} nh_conv_t;

int nh_conv_init(nh_conv_t *c, const float *taps, int ntaps, int block);
void nh_conv_free(nh_conv_t *c);
void nh_conv_reset(nh_conv_t *c);
/* process one hop of `block` samples; in/out may alias */
void nh_conv_run(nh_conv_t *c, const float *in, float *out);

/* --------------------------------------------------------------- helpers */

typedef struct {
    float target, current, step;
    int settling;
} nh_ramp_t;

static inline void nh_ramp_set(nh_ramp_t *r, float target, float step)
{
    if (target != r->target) { r->target = target; r->step = step; r->settling = 1; }
}
static inline float nh_ramp_next(nh_ramp_t *r)
{
    if (!r->settling) return r->current;
    if (r->current < r->target) {
        r->current += r->step;
        if (r->current >= r->target) { r->current = r->target; r->settling = 0; }
    } else {
        r->current -= r->step;
        if (r->current <= r->target) { r->current = r->target; r->settling = 0; }
    }
    return r->current;
}

static inline float nh_db_to_lin(float db) { return powf(10.f, db * 0.05f); }
static inline float nh_lin_to_db(float lin)
{
    return lin > 1e-12f ? 20.f * log10f(lin) : -240.f;
}

typedef struct {
    float env, atk, rel;
} nh_env_t;

static inline void nh_env_init(nh_env_t *e, float atk_s, float rel_s, float fs)
{
    e->env = 0.f;
    e->atk = atk_s > 0.f ? expf(-1.f / (atk_s * fs)) : 0.f;
    e->rel = rel_s > 0.f ? expf(-1.f / (rel_s * fs)) : 0.f;
}
static inline float nh_env_run(nh_env_t *e, float x)
{
    float a = fabsf(x);
    float k = a > e->env ? e->atk : e->rel;
    e->env = a + k * (e->env - a);
    return e->env;
}

/* Linkwitz-Riley 4th order three-band split: low / mid / high of one channel.
 * 8 biquads: LP@lo, HP@lo, LP@hi, HP@hi, two cascaded sections each. */
typedef struct {
    nh_bq_t lplo[2], hplo[2], lphi[2], hphi[2];
} nh_split_t;

void nh_split_init(nh_split_t *s, float fs, float lo, float hi);
/* writes low/mid/high for one sample; the three outputs sum to flat magnitude */
void nh_split_run(nh_split_t *s, float x, float *low, float *mid, float *high);
void nh_split_reset(nh_split_t *s);

/* ------------------------------------------------------- N band crossover */
/* Cascaded Linkwitz-Riley 4th order tree: band 0 = LP(x1), band i = HP(x_i-1)
 * then LP(x_i), last band = HP(x_N-1). The bands sum to the input (unity
 * magnitude), so an all-unity compressor stays transparent. */
#define NH_MB_BANDS 5

typedef struct {
    int bands;
    float xover[NH_MB_BANDS - 1];
    nh_bq_t lp[NH_MB_BANDS - 1][2];
    nh_bq_t hp[NH_MB_BANDS - 1][2];
} nh_xover_t;

void nh_xover_init(nh_xover_t *x, float fs, int bands, const float *xover);
void nh_xover_reset(nh_xover_t *x);
/* splits one sample into `bands` outputs */
void nh_xover_run(nh_xover_t *x, float in, float *out);

/* ------------------------------------------------- multiband compressor */
/* Per band: static curve (threshold, reference ceiling, rate, pre gain),
 * envelope with attack/release, then a fast peak limiter, then the sum. */
typedef struct {
    float thr_db, ref_db, rate, pre_gain_db, atk_s, rel_s;
} nh_mbcomp_band_t;

typedef struct {
    int bands;
    nh_mbcomp_band_t cfg[NH_MB_BANDS];
    nh_env_t env[NH_MB_BANDS];
    float gr_db[NH_MB_BANDS];      /* smoothed compressor gain reduction */
    nh_xover_t xo[2];               /* per channel band split */
    float out_gain_db;
} nh_mbcomp_t;

void nh_mbcomp_init(nh_mbcomp_t *c, float fs, int bands, const float *xover,
                    const nh_mbcomp_band_t *cfg, float out_gain_db);
void nh_mbcomp_reset(nh_mbcomp_t *c);
/* one stereo sample pair; writes the processed pair */
void nh_mbcomp_run(nh_mbcomp_t *c, float *l, float *r);

/* ------------------------------------------------------------ noise gate */
/* Downward expander with optional automatic threshold tracking the noise
 * floor, and a depth floor instead of hard mute. */
typedef struct {
    float manual_thr_db;
    float offset_db;      /* auto mode: threshold above the tracked floor */
    float depth_db;       /* attenuation when closed */
    float atk_s, rel_s;
    int auto_thr;
} nh_gate_cfg_t;

typedef struct {
    nh_gate_cfg_t cfg;
    nh_env_t env;
    float floor_db;
    float gain_lin;
    float gain_db;
    float open_db;
    int open;
    float atk, rel;
} nh_gate_t;

void nh_gate_init(nh_gate_t *g, float fs, const nh_gate_cfg_t *cfg);
void nh_gate_reset(nh_gate_t *g);
/* stereo linked: pass the louder of the two channels for detection */
void nh_gate_run(nh_gate_t *g, float *l, float *r, float fs);

/* ------------------------------------------------- noise reduction (STFT) */
/* Statistical spectral subtraction with a tracked noise floor, the shape the
 * original capture chain uses (Floor is a gain floor, 0.0316 = -30 dB in the
 * shipped settings, which only makes sense as a multiplier on the gain). */
typedef struct {
    float floor_gain;      /* 0.0316 = -30 dB */
    float over_factor;     /* aggressiveness, 1..3 */
    float wonder_wall;     /* extra aggressiveness multiplier */
    float comp_gain_db;
    float stat_period_s;
    float pow_avg_s;
    float snr_avg_s;
} nh_nr_cfg_t;

typedef struct {
    nh_nr_cfg_t cfg;
    int n, hop, bins;
    nh_fft_t fft;
    float *win;         /* sqrt-Hann, n */
    float *frame[2];    /* n, per channel raw history (unwindowed) */
    float *wframe[2];   /* n, windowed analysis frame */
    float *ola[2];      /* n, per channel overlap-add accumulator */
    float *re[2];       /* n, spectrum scratch */
    float *im[2];
    float *npsd;        /* bins, tracked noise power */
    float *gprev;       /* bins, smoothed gain */
    float *gamma;       /* bins, posterior SNR of the louder channel */
    float *gamma_prev;  /* bins, previous frame posterior SNR */
    float *gsnr;        /* bins, smoothed posterior SNR */
    float alpha_n, alpha_g, alpha_snr;
    int primed;
    int prime_count;
    float frame_snr;
    float floor_db;     /* reported estimate */
    float nr_db;        /* reported current reduction */
} nh_nr_t;

int nh_nr_init(nh_nr_t *nr, float fs, const nh_nr_cfg_t *cfg);
void nh_nr_free(nh_nr_t *nr);
void nh_nr_reset(nh_nr_t *nr);
/* process exactly hop samples in place; the first hop of output is silence
 * (frame latency) */
void nh_nr_run(nh_nr_t *nr, float *l, float *r);

/* ---------------------------------------------- spectral speaker protection */
/* Per band dynamic attenuation in the frequency domain, the shape the
 * endpoint stage uses (fft_fwd_attenuator, attenuator, fft_rev_attenuator).
 * The .nsx profiles carry exactly eighteen thresholds, so the chain runs
 * eighteen bands. */
#define NH_PROT_BANDS 18

typedef struct {
    float threshold_db[NH_PROT_BANDS];
    float max_atten_db;      /* how far a band may be pulled down */
    float attack_s, release_s;
    int stereo_reduction;    /* 1 = pull down only the loud channel */
} nh_prot_cfg_t;

typedef struct {
    nh_prot_cfg_t cfg;
    int n, hop, bins;
    nh_fft_t fft;
    float *win;
    float *frame[2], *wframe[2], *ola[2], *re[2], *im[2];
    int bin_start[NH_PROT_BANDS];
    int bin_count[NH_PROT_BANDS];
    float env[2][NH_PROT_BANDS];
    float gain_db[2][NH_PROT_BANDS];
    float alpha_atk, alpha_rel;
    float win_sum;           /* for turning bin power into dBFS */
} nh_prot_t;

/* band edges 40 Hz to 16 kHz logarithmically spaced, eighteen bands */
void nh_prot_default_edges(float *edges, int *nbands);
/* hop must match the block size the caller processes */
int nh_prot_init(nh_prot_t *p, float fs, int hop, const nh_prot_cfg_t *cfg);
void nh_prot_free(nh_prot_t *p);
void nh_prot_reset(nh_prot_t *p);
/* process exactly hop samples in place (one hop of latency) */
void nh_prot_run(nh_prot_t *p, float *l, float *r);
/* deepest attenuation currently applied, for the meters */
float nh_prot_worst_db(const nh_prot_t *p);

/* ------------------------------------------------ two band dynamic control */
/* The endpoint DRC splits at Limiter1FreqHz (250 Hz in the shipping profiles)
 * and runs a slow compressor on the low band while the high band uses three
 * detectors with the short, medium and long Limiter2 time constants, taking the
 * most restrictive one. That is the shape LimiterMaximizer::MultiBandInstanceData
 * implies; the exact law is approximated by a slope of (1 - rate). */
typedef struct {
    float threshold_db;
    float rate;              /* 0..1, 1 means no compression */
    float output_gain_db;
    float low_attack_s, low_release_s;
    float xover_hz;
    float short_attack_s, short_release_s;
    float mid_attack_s, mid_release_s;
    float long_attack_s, long_release_s;
} nh_drc_cfg_t;

typedef struct {
    nh_drc_cfg_t cfg;
    nh_xover_t xo[2];
    nh_env_t low_env[2];
    nh_env_t hi_env[2][3];
    float low_gain_db[2];
    float hi_gain_db[2];
} nh_drc_t;

void nh_drc_init(nh_drc_t *d, float fs, const nh_drc_cfg_t *cfg);
void nh_drc_reset(nh_drc_t *d);
/* one stereo sample pair, replaced in place */
void nh_drc_run(nh_drc_t *d, float *l, float *r);
/* worst current gain reduction in dB, for the meters */
float nh_drc_worst_db(const nh_drc_t *d);

/* ------------------------------------------------- binaural spatial (HRTF) */
#define NH_SPATIAL_MAX_SRC 8

typedef struct {
    int ndirs, taps, rate;
    float first_az, step;
    float *data;        /* ndirs * 2 * taps, left then right per direction */
} nh_hrir_t;

/* reads the NHRI blob written by tools/hrir_import.py */
int nh_hrir_load(nh_hrir_t *h, const char *path);
void nh_hrir_free(nh_hrir_t *h);
/* interpolate the pair at azimuth (degrees, positive to the left) into taps;
 * returns 0 on success */
int nh_hrir_interp(const nh_hrir_t *h, float azimuth, float *left, float *right);

typedef struct {
    int enabled;
    float center_gain;     /* amount of centre extracted from L+R */
    float side_gain;       /* amount of side signal sent to the surrounds */
    float rear_gain;       /* extra rear pair, fed from the delayed side signal */
    float lfe_gain;        /* low passed L+R */
    float rear_delay_ms;
    float speaker_azimuth[NH_SPATIAL_MAX_SRC];
    float output_gain;
} nh_spatial_cfg_t;

typedef struct {
    nh_spatial_cfg_t cfg;
    const nh_hrir_t *hrir;
    int hop;
    nh_conv_t conv[NH_SPATIAL_MAX_SRC][2];
    int ready;
    nh_bq_t lfe_lp[2];
    float *delay;          /* rear side delay line, mono */
    int delay_len, delay_pos;
    float *src[NH_SPATIAL_MAX_SRC];
} nh_spatial_t;

int nh_spatial_init(nh_spatial_t *s, float fs, int hop, const nh_spatial_cfg_t *cfg,
                    const nh_hrir_t *hrir);
void nh_spatial_free(nh_spatial_t *s);
void nh_spatial_reset(nh_spatial_t *s);
/* one stereo hop in place: L/R become binaural L/R */
void nh_spatial_run(nh_spatial_t *s, float *l, float *r);

#endif
