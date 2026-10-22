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
    float *cos_t, *sin_t; /* twiddles, size n/2 */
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

#endif
