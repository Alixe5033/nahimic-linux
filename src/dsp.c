/* nahimic-linux: DSP primitives.
 *
 * Biquad coefficients mirror SignalPrimitives::BiQuadParameters::GenTaps
 * from NahimicAPO4.dll (RBJ cookbook, double precision, three alpha paths).
 */
#include "dsp.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#define LIMIT_CEIL_LOCAL 0.891f

#ifndef M_LN2
#define M_LN2 0.69314718055994530942
#endif

/* ---------------------------------------------------------------- biquad */

nh_bq_coef_t nh_bq_design(int type, double freq, double q_or_bw, double gain_db,
                          double shelf_s, double fs)
{
    nh_bq_coef_t c = { 1.f, 0.f, 0.f, 0.f, 0.f };
    double nyq = fs * 0.5;

    if (freq < 1.0) freq = 1.0;
    if (freq > nyq * 0.999) freq = nyq * 0.999;
    if (q_or_bw <= 0.0) q_or_bw = 0.7071067811865476;

    double w0 = 2.0 * M_PI * freq / fs;
    double cw = cos(w0), sw = sin(w0);
    double A = pow(10.0, gain_db / 40.0);
    double alpha, b0, b1, b2, a0, a1, a2;

    switch (type) {
    case BQ_LPF:
    case BQ_HPF:
    case BQ_APF:
        alpha = sw / (2.0 * q_or_bw);            /* Q form */
        break;
    case BQ_BPF_SKIRT:
    case BQ_BPF_PEAK:
    case BQ_NOTCH:
    case BQ_PEAK:
        /* bandwidth in octaves, same as the original sinh() path */
        alpha = sw * sinh(0.5 * M_LN2 * q_or_bw * w0 / sw);
        break;
    case BQ_LOWSHELF:
    case BQ_HIGHSHELF: {
        double S = shelf_s > 0.0 ? shelf_s : 1.0;
        double r = (A + 1.0 / A) * (1.0 / S - 1.0) + 2.0;
        if (r < 0.0) r = 0.0;
        alpha = sw * 0.5 * sqrt(r);              /* S form */
    } break;
    default:
        alpha = sw / (2.0 * q_or_bw);
        break;
    }

    switch (type) {
    case BQ_LPF:
        b0 = b2 = (1.0 - cw) * 0.5; b1 = 1.0 - cw;
        a0 = 1.0 + alpha; a1 = -2.0 * cw; a2 = 1.0 - alpha;
        break;
    case BQ_HPF:
        b0 = b2 = (1.0 + cw) * 0.5; b1 = -(1.0 + cw);
        a0 = 1.0 + alpha; a1 = -2.0 * cw; a2 = 1.0 - alpha;
        break;
    case BQ_BPF_SKIRT:
        b0 = sw * 0.5; b1 = 0.0; b2 = -sw * 0.5;
        a0 = 1.0 + alpha; a1 = -2.0 * cw; a2 = 1.0 - alpha;
        break;
    case BQ_BPF_PEAK:
        b0 = alpha; b1 = 0.0; b2 = -alpha;
        a0 = 1.0 + alpha; a1 = -2.0 * cw; a2 = 1.0 - alpha;
        break;
    case BQ_NOTCH:
        b0 = 1.0; b1 = -2.0 * cw; b2 = 1.0;
        a0 = 1.0 + alpha; a1 = -2.0 * cw; a2 = 1.0 - alpha;
        break;
    case BQ_APF:
        b0 = 1.0 - alpha; b1 = -2.0 * cw; b2 = 1.0 + alpha;
        a0 = 1.0 + alpha; a1 = -2.0 * cw; a2 = 1.0 - alpha;
        break;
    case BQ_PEAK:
        b0 = 1.0 + alpha * A; b1 = -2.0 * cw; b2 = 1.0 - alpha * A;
        a0 = 1.0 + alpha / A; a1 = -2.0 * cw; a2 = 1.0 - alpha / A;
        break;
    case BQ_LOWSHELF: {
        double sa = 2.0 * sqrt(A) * alpha;
        b0 = A * ((A + 1.0) - (A - 1.0) * cw + sa);
        b1 = 2.0 * A * ((A - 1.0) - (A + 1.0) * cw);
        b2 = A * ((A + 1.0) - (A - 1.0) * cw - sa);
        a0 = (A + 1.0) + (A - 1.0) * cw + sa;
        a1 = -2.0 * ((A - 1.0) + (A + 1.0) * cw);
        a2 = (A + 1.0) + (A - 1.0) * cw - sa;
    } break;
    case BQ_HIGHSHELF: {
        double sa = 2.0 * sqrt(A) * alpha;
        b0 = A * ((A + 1.0) + (A - 1.0) * cw + sa);
        b1 = -2.0 * A * ((A - 1.0) + (A + 1.0) * cw);
        b2 = A * ((A + 1.0) + (A - 1.0) * cw - sa);
        a0 = (A + 1.0) - (A - 1.0) * cw + sa;
        a1 = 2.0 * ((A - 1.0) - (A + 1.0) * cw);
        a2 = (A + 1.0) - (A - 1.0) * cw - sa;
    } break;
    default:
        return c;
    }

    if (a0 == 0.0) return c;
    c.b0 = (float)(b0 / a0);
    c.b1 = (float)(b1 / a0);
    c.b2 = (float)(b2 / a0);
    c.a1 = (float)(a1 / a0);
    c.a2 = (float)(a2 / a0);
    return c;
}

/* ------------------------------------------------------------------- fft */

static int next_pow2(int n)
{
    int p = 1;
    while (p < n) p <<= 1;
    return p;
}

int nh_fft_init(nh_fft_t *f, int n)
{
    memset(f, 0, sizeof(*f));
    n = next_pow2(n);
    if (n < 8) n = 8;
    f->n = n;
    f->log2n = 0;
    while ((1 << f->log2n) < n) f->log2n++;

    f->re = calloc((size_t)n, sizeof(float));
    f->im = calloc((size_t)n, sizeof(float));
    f->cos_t = calloc((size_t)(n / 2), sizeof(float));
    f->sin_t = calloc((size_t)(n / 2), sizeof(float));
    f->rev = calloc((size_t)n, sizeof(int));
    if (!f->re || !f->im || !f->cos_t || !f->sin_t || !f->rev) return -1;

    for (int i = 0; i < n / 2; i++) {
        double a = 2.0 * M_PI * i / n;
        f->cos_t[i] = (float)cos(a);
        f->sin_t[i] = (float)sin(a);
    }
    for (int i = 0; i < n; i++) {
        unsigned r = 0, x = (unsigned)i;
        for (int b = 0; b < f->log2n; b++) { r = (r << 1) | (x & 1u); x >>= 1; }
        f->rev[i] = (int)r;
    }
    return 0;
}

void nh_fft_free(nh_fft_t *f)
{
    free(f->re); free(f->im); free(f->cos_t); free(f->sin_t); free(f->rev);
    memset(f, 0, sizeof(*f));
}

void nh_fft_run(nh_fft_t *f, const float *in_re, const float *in_im,
                float *out_re, float *out_im, int inverse)
{
    const int n = f->n;
    for (int i = 0; i < n; i++) {
        f->re[i] = in_re[f->rev[i]];
        f->im[i] = in_im ? in_im[f->rev[i]] : 0.f;
    }
    for (int len = 2; len <= n; len <<= 1) {
        int half = len >> 1;
        int step = n / len;
        for (int i = 0; i < n; i += len) {
            for (int j = 0, k = 0; j < half; j++, k += step) {
                float wr = f->cos_t[k];
                float wi = inverse ? f->sin_t[k] : -f->sin_t[k];
                float xr = f->re[i + j + half], xi = f->im[i + j + half];
                float tr = xr * wr - xi * wi;
                float ti = xr * wi + xi * wr;
                float ur = f->re[i + j], ui = f->im[i + j];
                f->re[i + j] = ur + tr; f->im[i + j] = ui + ti;
                f->re[i + j + half] = ur - tr; f->im[i + j + half] = ui - ti;
            }
        }
    }
    float scale = inverse ? 1.f / (float)n : 1.f;
    for (int i = 0; i < n; i++) {
        out_re[i] = f->re[i] * scale;
        if (out_im) out_im[i] = f->im[i] * scale;
    }
}

/* ------------------------------------------------ partitioned convolution */

int nh_conv_init(nh_conv_t *c, const float *taps, int ntaps, int block)
{
    memset(c, 0, sizeof(*c));
    if (!taps || ntaps <= 0 || block <= 0) return -1;
    c->block = block;
    c->n = block * 2;
    c->parts = (ntaps + block - 1) / block;

    if (nh_fft_init(&c->fft, c->n) != 0) return -1;

    const int pn = c->parts * c->n;
    c->hr = calloc((size_t)pn, sizeof(float));
    c->hi = calloc((size_t)pn, sizeof(float));
    c->xr = calloc((size_t)pn, sizeof(float));
    c->xi = calloc((size_t)pn, sizeof(float));
    c->ar = calloc((size_t)c->n, sizeof(float));
    c->ai = calloc((size_t)c->n, sizeof(float));
    c->ytd = calloc((size_t)c->n, sizeof(float));
    c->hist = calloc((size_t)block, sizeof(float));
    c->tmp_in = calloc((size_t)c->n, sizeof(float));
    c->tmp_out = calloc((size_t)c->n, sizeof(float));
    if (!c->hr || !c->hi || !c->xr || !c->xi || !c->ar || !c->ai ||
        !c->ytd || !c->hist || !c->tmp_in || !c->tmp_out)
        return -1;

    /* pre-transform each impulse response partition, zero padded to n */
    for (int p = 0; p < c->parts; p++) {
        int off = p * block;
        int len = ntaps - off;
        if (len > block) len = block;
        memset(c->tmp_in, 0, (size_t)c->n * sizeof(float));
        for (int i = 0; i < len; i++) c->tmp_in[i] = taps[off + i];
        nh_fft_run(&c->fft, c->tmp_in, NULL, c->hr + (size_t)p * c->n,
                   c->hi + (size_t)p * c->n, 0);
    }
    c->pos = 0;
    return 0;
}

void nh_conv_free(nh_conv_t *c)
{
    nh_fft_free(&c->fft);
    free(c->hr); free(c->hi); free(c->xr); free(c->xi);
    free(c->ar); free(c->ai); free(c->ytd); free(c->hist);
    free(c->tmp_in); free(c->tmp_out);
    memset(c, 0, sizeof(*c));
}

void nh_conv_reset(nh_conv_t *c)
{
    const size_t pn = (size_t)c->parts * c->n;
    memset(c->xr, 0, pn * sizeof(float));
    memset(c->xi, 0, pn * sizeof(float));
    memset(c->ar, 0, (size_t)c->n * sizeof(float));
    memset(c->ai, 0, (size_t)c->n * sizeof(float));
    memset(c->hist, 0, (size_t)c->block * sizeof(float));
    c->pos = 0;
}

/* Standard uniform partitioned overlap-save: block of E input samples,
 * FFT of [previous block, current block], accumulate X[k-p]*H[p],
 * inverse transform, emit the last E samples. Latency is one block. */
void nh_conv_run(nh_conv_t *c, const float *in, float *out)
{
    const int n = c->n, E = c->block, P = c->parts;

    /* 50% overlapped frame: hist ++ in */
    memcpy(c->tmp_in, c->hist, (size_t)E * sizeof(float));
    memcpy(c->tmp_in + E, in, (size_t)E * sizeof(float));
    memcpy(c->hist, in, (size_t)E * sizeof(float));

    float *xr = c->xr + (size_t)c->pos * n;
    float *xi = c->xi + (size_t)c->pos * n;
    nh_fft_run(&c->fft, c->tmp_in, NULL, xr, xi, 0);

    memset(c->ar, 0, (size_t)n * sizeof(float));
    memset(c->ai, 0, (size_t)n * sizeof(float));
    for (int p = 0; p < P; p++) {
        int idx = c->pos - p;
        if (idx < 0) idx += P;
        const float *pfr = c->xr + (size_t)idx * n;
        const float *pfi = c->xi + (size_t)idx * n;
        const float *phr = c->hr + (size_t)p * n;
        const float *phi = c->hi + (size_t)p * n;
        for (int k = 0; k < n; k++) {
            c->ar[k] += pfr[k] * phr[k] - pfi[k] * phi[k];
            c->ai[k] += pfr[k] * phi[k] + pfi[k] * phr[k];
        }
    }

    nh_fft_run(&c->fft, c->ar, c->ai, c->ytd, NULL, 1);
    memcpy(out, c->ytd + E, (size_t)E * sizeof(float));

    c->pos++;
    if (c->pos >= P) c->pos = 0;
}

/* --------------------------------------------------------------- splitter */

static void split_cascade(nh_bq_t *pair, const nh_bq_coef_t *c)
{
    pair[0].c = *c; pair[0].z1 = pair[0].z2 = 0.f;
    pair[1].c = *c; pair[1].z1 = pair[1].z2 = 0.f;
}

void nh_split_init(nh_split_t *s, float fs, float lo, float hi)
{
    const double q = 0.7071067811865476; /* Butterworth, cascaded twice = LR4 */
    nh_bq_coef_t clp = nh_bq_design(BQ_LPF, lo, q, 0, 1, fs);
    nh_bq_coef_t chp = nh_bq_design(BQ_HPF, lo, q, 0, 1, fs);
    nh_bq_coef_t clph = nh_bq_design(BQ_LPF, hi, q, 0, 1, fs);
    nh_bq_coef_t chph = nh_bq_design(BQ_HPF, hi, q, 0, 1, fs);

    split_cascade(s->lplo, &clp);
    split_cascade(s->hplo, &chp);
    split_cascade(s->lphi, &clph);
    split_cascade(s->hphi, &chph);
}

void nh_split_reset(nh_split_t *s)
{
    for (int i = 0; i < 2; i++) {
        nh_bq_reset(&s->lplo[i]); nh_bq_reset(&s->hplo[i]);
        nh_bq_reset(&s->lphi[i]); nh_bq_reset(&s->hphi[i]);
    }
}

void nh_split_run(nh_split_t *s, float x, float *low, float *mid, float *high)
{
    float l = nh_bq_run(&s->lplo[0], x);
    l = nh_bq_run(&s->lplo[1], l);

    float h = nh_bq_run(&s->hplo[0], x);
    h = nh_bq_run(&s->hplo[1], h);

    float m = nh_bq_run(&s->lphi[0], h);
    m = nh_bq_run(&s->lphi[1], m);

    float hi = nh_bq_run(&s->hphi[0], h);
    hi = nh_bq_run(&s->hphi[1], hi);

    *low = l; *mid = m; *high = hi;
}

/* ------------------------------------------------------- N band crossover */

void nh_xover_init(nh_xover_t *x, float fs, int bands, const float *xover)
{
    memset(x, 0, sizeof(*x));
    if (bands < 2) bands = 2;
    if (bands > NH_MAX_BANDS) bands = NH_MAX_BANDS;
    x->bands = bands;
    const double q = 0.7071067811865476;
    for (int i = 0; i < bands - 1; i++) {
        x->xover[i] = xover[i];
        nh_bq_coef_t lp = nh_bq_design(BQ_LPF, xover[i], q, 0, 1, fs);
        nh_bq_coef_t hp = nh_bq_design(BQ_HPF, xover[i], q, 0, 1, fs);
        for (int k = 0; k < 2; k++) {
            x->lp[i][k].c = lp; x->lp[i][k].z1 = x->lp[i][k].z2 = 0.f;
            x->hp[i][k].c = hp; x->hp[i][k].z1 = x->hp[i][k].z2 = 0.f;
        }
    }
}

void nh_xover_reset(nh_xover_t *x)
{
    for (int i = 0; i < NH_MAX_BANDS - 1; i++) {
        for (int k = 0; k < 2; k++) {
            nh_bq_reset(&x->lp[i][k]);
            nh_bq_reset(&x->hp[i][k]);
        }
    }
}

void nh_xover_run(nh_xover_t *x, float in, float *out)
{
    float rest = in;
    for (int i = 0; i < x->bands - 1; i++) {
        float lp = nh_bq_run(&x->lp[i][0], rest);
        lp = nh_bq_run(&x->lp[i][1], lp);
        float hp = nh_bq_run(&x->hp[i][0], rest);
        hp = nh_bq_run(&x->hp[i][1], hp);
        out[i] = lp;
        rest = hp;
    }
    out[x->bands - 1] = rest;
}

/* ------------------------------------------------- multiband compressor */

void nh_mbcomp_init(nh_mbcomp_t *c, float fs, int bands, const float *xover,
                    const nh_mbcomp_band_t *cfg, float out_gain_db)
{
    memset(c, 0, sizeof(*c));
    if (bands < 1) bands = 1;
    if (bands > NH_MAX_BANDS) bands = NH_MAX_BANDS;
    c->bands = bands;
    c->out_gain_db = out_gain_db;
    for (int b = 0; b < bands; b++) {
        c->cfg[b] = cfg[b];
        nh_env_init(&c->env[b], cfg[b].atk_s, cfg[b].rel_s, fs);
    }
    for (int ch = 0; ch < 2; ch++) nh_xover_init(&c->xo[ch], fs, bands, xover);
}

void nh_mbcomp_reset(nh_mbcomp_t *c)
{
    for (int b = 0; b < c->bands; b++) {
        c->env[b].env = 0.f;
        c->gr_db[b] = 0.f;
    }
    for (int ch = 0; ch < 2; ch++) nh_xover_reset(&c->xo[ch]);
}

/* Split both channels, derive one gain per band from the louder channel, then
 * recombine. Keeping the gain stereo linked avoids image shift. */
void nh_mbcomp_run(nh_mbcomp_t *c, float *l, float *r)
{
    float bl[NH_MAX_BANDS], br[NH_MAX_BANDS];
    const float out_gain = nh_db_to_lin(c->out_gain_db);

    nh_xover_run(&c->xo[0], *l, bl);
    nh_xover_run(&c->xo[1], *r, br);

    float yl = 0.f, yr = 0.f;
    for (int b = 0; b < c->bands; b++) {
        const nh_mbcomp_band_t *k = &c->cfg[b];
        float pk = fmaxf(fabsf(bl[b]), fabsf(br[b]));
        float env = nh_env_run(&c->env[b], pk);
        float lvl = nh_lin_to_db(env);
        float gr = 0.f;
        if (lvl > k->thr_db) {
            float out_level = k->thr_db + (lvl - k->thr_db) * k->rate;
            if (out_level > k->ref_db) out_level = k->ref_db;   /* reference ceiling */
            gr = out_level - lvl;
        }
        if (gr < c->gr_db[b]) c->gr_db[b] += (gr - c->gr_db[b]) * 0.35f;   /* clamp fast */
        else c->gr_db[b] += (gr - c->gr_db[b]) * 0.02f;                    /* recover slow */

        float g = nh_db_to_lin(c->gr_db[b] + k->pre_gain_db);
        yl += bl[b] * g;
        yr += br[b] * g;
    }

    /* fast per-band style peak protection on the sum, then the output gain */
    float pk = fmaxf(fabsf(yl), fabsf(yr));
    if (pk > LIMIT_CEIL_LOCAL) {
        float want = LIMIT_CEIL_LOCAL / pk;
        yl *= want;
        yr *= want;
    }
    *l = yl * out_gain;
    *r = yr * out_gain;
}

/* ------------------------------------------------------------ noise gate */

void nh_gate_init(nh_gate_t *g, float fs, const nh_gate_cfg_t *cfg)
{
    memset(g, 0, sizeof(*g));
    g->cfg = *cfg;
    nh_env_init(&g->env, 0.001f, 0.05f, fs);
    g->atk = cfg->atk_s > 0.f ? (float)(1.0 - exp(-1.0 / (cfg->atk_s * (double)fs))) : 1.f;
    g->rel = cfg->rel_s > 0.f ? (float)(1.0 - exp(-1.0 / (cfg->rel_s * (double)fs))) : 0.0001f;
    g->gain_lin = 1.f;
    g->floor_db = -90.f;
    g->open = 1;
}

void nh_gate_reset(nh_gate_t *g)
{
    g->env.env = 0.f;
    g->gain_lin = 1.f;
    g->floor_db = -90.f;
    g->open = 1;
}

void nh_gate_run(nh_gate_t *g, float *l, float *r, float fs)
{
    (void)fs;
    float pk = fmaxf(fabsf(*l), fabsf(*r));
    float env = nh_env_run(&g->env, pk);
    float lvl = nh_lin_to_db(env);

    /* track the noise floor: fall instantly, rise slowly (about 6 dB/s) */
    if (lvl < g->floor_db) g->floor_db = lvl;
    else g->floor_db += 0.0002f;

    float thr = g->cfg.auto_thr ? g->floor_db + g->cfg.offset_db : g->cfg.manual_thr_db;

    /* 3 dB hysteresis so the gate does not chatter on steady noise */
    if (!g->open && lvl > thr) g->open = 1;
    else if (g->open && lvl < thr - 3.f) g->open = 0;

    float target = g->open ? 1.f : nh_db_to_lin(-g->cfg.depth_db);
    float k = (target > g->gain_lin) ? g->atk : g->rel;
    g->gain_lin += (target - g->gain_lin) * k;
    g->gain_db = nh_lin_to_db(g->gain_lin);

    *l *= g->gain_lin;
    *r *= g->gain_lin;
}
