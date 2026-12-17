/* nahimic-linux: DSP primitives.
 *
 * Biquad coefficients mirror SignalPrimitives::BiQuadParameters::GenTaps
 * from NahimicAPO4.dll (RBJ cookbook, double precision, three alpha paths).
 */
#include "dsp.h"

#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#define LIMIT_CEIL_LOCAL 0.891f

#define HOP_STATIC 256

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

#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__)) \
    && !defined(NH_NO_SIMD) && !defined(__FAST_MATH__)
#define NH_HAVE_AVX 1
#include "dsp_avx.h"
#include "dsp_avx512.h"
#endif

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

    int twiddles = n / 2;
#ifdef NH_HAVE_AVX
    if (fft_use_avx(n)) twiddles = n;
#endif
    f->re = calloc((size_t)n, sizeof(float));
    f->im = calloc((size_t)n, sizeof(float));
    f->cos_t = calloc((size_t)twiddles, sizeof(float));
    f->sin_t = calloc((size_t)twiddles, sizeof(float));
    f->rev = calloc((size_t)n, sizeof(int));
    if (!f->re || !f->im || !f->cos_t || !f->sin_t || !f->rev) return -1;

    for (int i = 0; i < n / 2; i++) {
        double a = 2.0 * M_PI * i / n;
        f->cos_t[i] = (float)cos(a);
        f->sin_t[i] = (float)sin(a);
    }
    /* Pack the strided stages after the original table. A stage with h
     * butterflies starts at n - 2*h, including the final one at offset 0. */
    if (twiddles == n) {
        for (int h = 8; h < n / 2; h *= 2) {
            int step = n / (2 * h);
            for (int j = 0; j < h; ++j) {
                f->cos_t[n - 2 * h + j] = f->cos_t[j * step];
                f->sin_t[n - 2 * h + j] = f->sin_t[j * step];
            }
        }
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
#ifdef NH_HAVE_AVX
    if (fft_use_avx(n)) {
        nh_fft_avx(f, in_re, in_im, out_re, out_im, inverse, 0);
        return;
    }
#endif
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
#ifdef NH_HAVE_AVX512
    nh_avx512_prepare(c);
#endif
    return 0;
}

void nh_conv_free(nh_conv_t *c)
{
    nh_fft_free(&c->fft);
    free(c->hr); free(c->hi); free(c->xr); free(c->xi);
    free(c->ar); free(c->ai); free(c->ytd); free(c->hist);
    free(c->tmp_in); free(c->tmp_out);
    free(c->hr512); free(c->hi512); free(c->ring_sym);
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
    if (c->ring_sym) {
        /* Reset history is all zero, which cannot perturb normal sums. */
        memset(c->ring_sym, 1, (size_t)c->parts);
    }
}

/* Standard uniform partitioned overlap-save: block of E input samples,
 * FFT of [previous block, current block], accumulate X[k-p]*H[p],
 * inverse transform, emit the last E samples. Latency is one block. */
void nh_conv_run(nh_conv_t *c, const float *in, float *out)
{
    const int n = c->n, E = c->block, P = c->parts;

#ifdef NH_HAVE_AVX
    const int use_avx = n == c->fft.n && fft_use_avx(n);
#endif

    /* 50% overlapped frame: hist ++ in */
    memcpy(c->tmp_in, c->hist, (size_t)E * sizeof(float));
    memcpy(c->tmp_in + E, in, (size_t)E * sizeof(float));
    memcpy(c->hist, in, (size_t)E * sizeof(float));

    float *xr = c->xr + (size_t)c->pos * n;
    float *xi = c->xi + (size_t)c->pos * n;
    nh_fft_run(&c->fft, c->tmp_in, NULL, xr, xi, 0);

    int packed = 0;
#ifdef NH_HAVE_AVX512
    if (c->hr512) {
        /* Record the new spectrum before testing the mirror preconditions. */
        nh_avx512_note(c);
        if (nh_avx512_can_mirror(c)) {
            const int cut = n / 32 + 1; /* first 16-bin tile past Nyquist */
            nh_avx512_accum_tiles(c, 0, cut);
            if (nh_avx512_output_normal(c)) {
                nh_avx512_reflect(c->ar, c->ai, n, n / 2 - 16);
            } else {
                /* Keep the exact order and finish the unmirrored tiles. */
                nh_avx512_accum_tiles(c, cut, n / 16);
            }
            packed = 1;
        }
    }
#endif
    if (!packed) {
        memset(c->ar, 0, (size_t)n * sizeof(float));
        memset(c->ai, 0, (size_t)n * sizeof(float));
        for (int p = 0; p < P; p++) {
            int idx = c->pos - p;
            if (idx < 0) idx += P;
            const float *pfr = c->xr + (size_t)idx * n;
            const float *pfi = c->xi + (size_t)idx * n;
            const float *phr = c->hr + (size_t)p * n;
            const float *phi = c->hi + (size_t)p * n;
#ifdef NH_HAVE_AVX
            if (use_avx) {
                cmac_avx(c->ar, c->ai, pfr, pfi, phr, phi, n);
                continue;
            }
#endif
            for (int k = 0; k < n; k++) {
                c->ar[k] += pfr[k] * phr[k] - pfi[k] * phi[k];
                c->ai[k] += pfr[k] * phi[k] + pfi[k] * phr[k];
            }
        }
    }

#ifdef NH_HAVE_AVX
    if (use_avx) {
        /* Only the real tail of the inverse transform survives overlap-save. */
        nh_fft_avx(&c->fft, c->ar, c->ai, out, NULL, 1, 1);
    } else
#endif
    {
        nh_fft_run(&c->fft, c->ar, c->ai, c->ytd, NULL, 1);
        memcpy(out, c->ytd + E, (size_t)E * sizeof(float));
    }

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
    if (bands > NH_MB_BANDS) bands = NH_MB_BANDS;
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
    for (int i = 0; i < NH_MB_BANDS - 1; i++) {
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
    if (bands > NH_MB_BANDS) bands = NH_MB_BANDS;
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
    float bl[NH_MB_BANDS], br[NH_MB_BANDS];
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

/* ------------------------------------------------- noise reduction (STFT) */

int nh_nr_init(nh_nr_t *nr, float fs, const nh_nr_cfg_t *cfg)
{
    memset(nr, 0, sizeof(*nr));
    nr->cfg = *cfg;
    nr->n = 512;
    nr->hop = nr->n / 2;
    nr->bins = nr->n / 2 + 1;
    if (nh_fft_init(&nr->fft, nr->n) != 0) return -1;

    nr->win = calloc((size_t)nr->n, sizeof(float));
    for (int ch = 0; ch < 2; ch++) {
        nr->frame[ch] = calloc((size_t)nr->n, sizeof(float));
        nr->wframe[ch] = calloc((size_t)nr->n, sizeof(float));
        nr->ola[ch] = calloc((size_t)nr->n, sizeof(float));
        nr->re[ch] = calloc((size_t)nr->n, sizeof(float));
        nr->im[ch] = calloc((size_t)nr->n, sizeof(float));
    }
    nr->npsd = calloc((size_t)nr->bins, sizeof(float));
    nr->gprev = calloc((size_t)nr->bins, sizeof(float));
    nr->gamma = calloc((size_t)nr->bins, sizeof(float));
    nr->gamma_prev = calloc((size_t)nr->bins, sizeof(float));
    nr->gsnr = calloc((size_t)nr->bins, sizeof(float));
    for (int ch = 0; ch < 2; ch++)
        if (!nr->frame[ch] || !nr->wframe[ch] || !nr->ola[ch] || !nr->re[ch] || !nr->im[ch])
            return -1;
    if (!nr->win || !nr->npsd || !nr->gprev || !nr->gamma ||
        !nr->gamma_prev || !nr->gsnr) return -1;

    /* sqrt-Hann analysis and synthesis: the product is a periodic Hann, which
     * sums to exactly one at 50 % overlap, so the overlap-add needs no scaling */
    for (int i = 0; i < nr->n; i++) {
        double h = 0.5 * (1.0 - cos(2.0 * M_PI * i / nr->n));
        nr->win[i] = (float)sqrt(h);
    }

    nr->alpha_n = cfg->stat_period_s > 0.f
        ? (float)(1.0 - exp(-(double)nr->hop / (cfg->stat_period_s * fs))) : 1.f;
    nr->alpha_g = cfg->pow_avg_s > 0.f
        ? (float)(1.0 - exp(-(double)nr->hop / (cfg->pow_avg_s * fs))) : 1.f;
    nr->alpha_snr = cfg->snr_avg_s > 0.f
        ? (float)(1.0 - exp(-(double)nr->hop / (cfg->snr_avg_s * fs))) : 1.f;

    nh_nr_reset(nr);
    return 0;
}

void nh_nr_free(nh_nr_t *nr)
{
    nh_fft_free(&nr->fft);
    free(nr->win);
    for (int ch = 0; ch < 2; ch++) {
        free(nr->frame[ch]); free(nr->wframe[ch]);
        free(nr->ola[ch]); free(nr->re[ch]); free(nr->im[ch]);
    }
    free(nr->npsd); free(nr->gprev); free(nr->gamma);
    free(nr->gamma_prev); free(nr->gsnr);
    memset(nr, 0, sizeof(*nr));
}

void nh_nr_reset(nh_nr_t *nr)
{
    for (int ch = 0; ch < 2; ch++) {
        memset(nr->frame[ch], 0, (size_t)nr->n * sizeof(float));
        memset(nr->wframe[ch], 0, (size_t)nr->n * sizeof(float));
        memset(nr->ola[ch], 0, (size_t)nr->n * sizeof(float));
    }
    memset(nr->npsd, 0, (size_t)nr->bins * sizeof(float));
    memset(nr->gamma, 0, (size_t)nr->bins * sizeof(float));
    memset(nr->gamma_prev, 0, (size_t)nr->bins * sizeof(float));
    memset(nr->gsnr, 0, (size_t)nr->bins * sizeof(float));
    for (int k = 0; k < nr->bins; k++) nr->gprev[k] = 1.f;
    nr->primed = 0;
    nr->prime_count = 0;
    nr->frame_snr = 1.f;
    nr->floor_db = -90.f;
    nr->nr_db = 0.f;
}

/* One hop per call. Both channels are transformed, the gain comes from the
 * louder channel and is applied to both, so the stereo image stays put. */
void nh_nr_run(nh_nr_t *nr, float *l, float *r)
{
    const int n = nr->n, hop = nr->hop, bins = nr->bins;

    for (int ch = 0; ch < 2; ch++) {
        const float *src = ch ? r : l;
        for (int i = 0; i < n - hop; i++) nr->frame[ch][i] = nr->frame[ch][i + hop];
        for (int i = 0; i < hop; i++) nr->frame[ch][n - hop + i] = src[i];
        /* window a copy: the history must stay raw or the next frame would be
         * windowed twice */
        for (int i = 0; i < n; i++) nr->wframe[ch][i] = nr->frame[ch][i] * nr->win[i];
        nh_fft_run(&nr->fft, nr->wframe[ch], NULL, nr->re[ch], nr->im[ch], 0);
    }

    float pow_sum = 0.f, noise_sum = 0.f;
    /* the first eight frames are averaged so the floor does not start from a
     * single periodogram draw */
    const int priming = nr->prime_count < 8;
    for (int k = 0; k < bins; k++) {
        float pl = nr->re[0][k] * nr->re[0][k] + nr->im[0][k] * nr->im[0][k];
        float pr = nr->re[1][k] * nr->re[1][k] + nr->im[1][k] * nr->im[1][k];
        float p = pl > pr ? pl : pr;
        if (priming) {
            nr->npsd[k] += (p - nr->npsd[k]) / (float)(nr->prime_count + 1);
        }
        pow_sum += p;
        noise_sum += nr->npsd[k];
        nr->gamma[k] = p / (nr->npsd[k] + 1e-20f);
    }
    if (priming) {
        nr->prime_count++;
        if (nr->prime_count >= 8) nr->primed = 1;
    }

    /* frame level ratio: below 1.5 the frame looks like noise and the floor
     * estimate may follow it */
    float frame_gamma = (noise_sum > 0.f) ? pow_sum / noise_sum : 1.f;
    nr->frame_snr += (frame_gamma - nr->frame_snr) * nr->alpha_snr;
    /* noise only frames follow the floor quickly, speech frames leak upwards
     * very slowly so a wrong start can still recover */
    {
        float rate = (frame_gamma < 3.f) ? nr->alpha_n : nr->alpha_n * 0.05f;
        if (!priming) {
            for (int k = 0; k < bins; k++) {
                float pl = nr->re[0][k] * nr->re[0][k] + nr->im[0][k] * nr->im[0][k];
                float pr = nr->re[1][k] * nr->re[1][k] + nr->im[1][k] * nr->im[1][k];
                float p = pl > pr ? pl : pr;
                nr->npsd[k] += (p - nr->npsd[k]) * rate;
            }
        }
    }

    /* over_factor 0 means "no subtraction", which is a legitimate setting for
     * checking the transform is transparent */
    float over = nr->cfg.over_factor * nr->cfg.wonder_wall;
    float floor_g = nr->cfg.floor_gain > 0.f ? nr->cfg.floor_gain : 0.0316f;
    /* five bin smoothing, then a decision directed a priori SNR: the plain
     * per-bin subtraction chatters on stationary noise because a single frame's
     * periodogram has far too much variance */
    for (int k = 0; k < bins; k++) {
        float acc = 0.f;
        int cnt = 0;
        for (int d = -2; d <= 2; d++) {
            int j = k + d;
            if (j < 0) j = 0;
            if (j >= bins) j = bins - 1;
            acc += nr->gamma[j];
            cnt++;
        }
        nr->gsnr[k] = acc / (float)cnt;
    }

    const float dd = 0.94f;   /* decision directed weight */
    float gsum = 0.f;
    for (int k = 0; k < bins; k++) {
        float gs = nr->gsnr[k] / (over > 0.f ? over : 1.f);
        float ml = gs > 1.f ? gs - 1.f : 0.f;
        float xi = dd * nr->gprev[k] * nr->gprev[k] * nr->gamma_prev[k] + (1.f - dd) * ml;
        float g = xi / (1.f + xi);
        if (g < floor_g) g = floor_g;
        if (g > 1.f) g = 1.f;
        /* the decision directed recursion already smooths in time; a second
         * one pole here only slows convergence towards the floor */
        nr->gprev[k] = g;
        nr->gamma_prev[k] = gs;
        gsum += nr->gprev[k];

        /* apply to both channels, including the mirrored upper half */
        for (int ch = 0; ch < 2; ch++) {
            nr->re[ch][k] *= nr->gprev[k];
            nr->im[ch][k] *= nr->gprev[k];
            if (k > 0 && k < n - k) {
                nr->re[ch][n - k] *= nr->gprev[k];
                nr->im[ch][n - k] *= nr->gprev[k];
            }
        }
    }
    nr->nr_db = nh_lin_to_db(gsum / (float)bins);
    nr->floor_db = nh_lin_to_db(sqrtf(noise_sum / (pow_sum + 1e-20f)));

    float makeup = nh_db_to_lin(nr->cfg.comp_gain_db);
    for (int ch = 0; ch < 2; ch++) {
        float out[1024];
        nh_fft_run(&nr->fft, nr->re[ch], nr->im[ch], out, NULL, 1);
        for (int i = 0; i < n; i++) nr->ola[ch][i] += out[i] * nr->win[i];
    }
    for (int i = 0; i < hop; i++) {
        l[i] = nr->ola[0][i] * makeup;
        r[i] = nr->ola[1][i] * makeup;
    }
    for (int ch = 0; ch < 2; ch++) {
        for (int i = 0; i < n - hop; i++) nr->ola[ch][i] = nr->ola[ch][i + hop];
        for (int i = n - hop; i < n; i++) nr->ola[ch][i] = 0.f;
    }
}

/* ---------------------------------------------- spectral speaker protection */

void nh_prot_default_edges(float *edges, int *nbands)
{
    /* 40 Hz to 16 kHz, eighteen bands: a ratio of about 1.4, half an octave */
    const int nb = NH_PROT_BANDS;
    const double lo = 40.0, hi = 16000.0;
    double ratio = pow(hi / lo, 1.0 / (double)nb);
    for (int i = 0; i <= nb; i++) edges[i] = (float)(lo * pow(ratio, (double)i));
    if (nbands) *nbands = nb;
}

int nh_prot_init(nh_prot_t *p, float fs, int hop, const nh_prot_cfg_t *cfg)
{
    memset(p, 0, sizeof(*p));
    p->cfg = *cfg;
    if (hop < 64) hop = 256;
    p->hop = hop;
    p->n = hop * 2;
    p->bins = p->n / 2 + 1;
    if (nh_fft_init(&p->fft, p->n) != 0) return -1;

    p->win = calloc((size_t)p->n, sizeof(float));
    for (int ch = 0; ch < 2; ch++) {
        p->frame[ch] = calloc((size_t)p->n, sizeof(float));
        p->wframe[ch] = calloc((size_t)p->n, sizeof(float));
        p->ola[ch] = calloc((size_t)p->n, sizeof(float));
        p->re[ch] = calloc((size_t)p->n, sizeof(float));
        p->im[ch] = calloc((size_t)p->n, sizeof(float));
        if (!p->frame[ch] || !p->wframe[ch] || !p->ola[ch] || !p->re[ch] || !p->im[ch])
            return -1;
    }
    if (!p->win) return -1;
    for (int i = 0; i < p->n; i++) {
        double h = 0.5 * (1.0 - cos(2.0 * M_PI * i / p->n));
        p->win[i] = (float)sqrt(h);
    }

    float edges[NH_PROT_BANDS + 1];
    int nb = 0;
    nh_prot_default_edges(edges, &nb);
    float bin_hz = fs / (float)p->n;
    for (int b = 0; b < NH_PROT_BANDS; b++) {
        int lo = (int)ceilf(edges[b] / bin_hz);
        int hi = (int)floorf(edges[b + 1] / bin_hz);
        if (lo < 1) lo = 1;
        if (hi < lo) hi = lo;
        if (hi > p->bins - 1) hi = p->bins - 1;
        p->bin_start[b] = lo;
        p->bin_count[b] = hi - lo + 1;
    }

    double wsum = 0.0;
    for (int i = 0; i < p->n; i++) wsum += p->win[i];
    p->win_sum = (float)wsum;

    p->alpha_atk = cfg->attack_s > 0.f
        ? (float)(1.0 - exp(-(double)p->hop / (cfg->attack_s * fs))) : 1.f;
    p->alpha_rel = cfg->release_s > 0.f
        ? (float)(1.0 - exp(-(double)p->hop / (cfg->release_s * fs))) : 1.f;

    nh_prot_reset(p);
    return 0;
}

void nh_prot_free(nh_prot_t *p)
{
    nh_fft_free(&p->fft);
    free(p->win);
    for (int ch = 0; ch < 2; ch++) {
        free(p->frame[ch]); free(p->wframe[ch]); free(p->ola[ch]);
        free(p->re[ch]); free(p->im[ch]);
    }
    memset(p, 0, sizeof(*p));
}

void nh_prot_reset(nh_prot_t *p)
{
    for (int ch = 0; ch < 2; ch++) {
        memset(p->frame[ch], 0, (size_t)p->n * sizeof(float));
        memset(p->wframe[ch], 0, (size_t)p->n * sizeof(float));
        memset(p->ola[ch], 0, (size_t)p->n * sizeof(float));
    }
    for (int ch = 0; ch < 2; ch++)
        for (int b = 0; b < NH_PROT_BANDS; b++) { p->env[ch][b] = 0.f; p->gain_db[ch][b] = 0.f; }
}

float nh_prot_worst_db(const nh_prot_t *p)
{
    float worst = 0.f;
    for (int ch = 0; ch < 2; ch++)
        for (int b = 0; b < NH_PROT_BANDS; b++)
            if (p->gain_db[ch][b] < worst) worst = p->gain_db[ch][b];
    return worst;
}

void nh_prot_run(nh_prot_t *p, float *l, float *r)
{
    const int n = p->n, hop = p->hop;

    for (int ch = 0; ch < 2; ch++) {
        const float *src = ch ? r : l;
        for (int i = 0; i < n - hop; i++) p->frame[ch][i] = p->frame[ch][i + hop];
        for (int i = 0; i < hop; i++) p->frame[ch][n - hop + i] = src[i];
        for (int i = 0; i < n; i++) p->wframe[ch][i] = p->frame[ch][i] * p->win[i];
        nh_fft_run(&p->fft, p->wframe[ch], NULL, p->re[ch], p->im[ch], 0);
    }

    /* band levels from the bin powers, then one gain per band */
    float band_gain[2][NH_PROT_BANDS];
    for (int b = 0; b < NH_PROT_BANDS; b++) {
        int lo = p->bin_start[b], cnt = p->bin_count[b];
        float lvl[2];
        for (int ch = 0; ch < 2; ch++) {
            float acc = 0.f;
            for (int k = lo; k < lo + cnt; k++)
                acc += p->re[ch][k] * p->re[ch][k] + p->im[ch][k] * p->im[ch][k];
            /* a bin centred sine of amplitude A gives |X| = A * sum(w) / 2, so
             * this turns the band power back into a dBFS level */
            float amp = 2.f * sqrtf(acc) / (p->win_sum > 0.f ? p->win_sum : 1.f);
            float pw = amp * amp;
            /* one pole envelope, fast up slow down */
            float a = pw > p->env[ch][b] ? p->alpha_atk : p->alpha_rel;
            p->env[ch][b] += (pw - p->env[ch][b]) * a;
            lvl[ch] = nh_lin_to_db(sqrtf(p->env[ch][b]));
        }

        for (int ch = 0; ch < 2; ch++) {
            /* with stereo reduction the linked level decides for both
             * channels, otherwise each channel protects itself */
            float use = p->cfg.stereo_reduction ? fmaxf(lvl[0], lvl[1]) : lvl[ch];
            float target = p->cfg.threshold_db[b] - use;
            if (target > 0.f) target = 0.f;
            if (target < -p->cfg.max_atten_db) target = -p->cfg.max_atten_db;
            float a = target < p->gain_db[ch][b] ? 0.35f : p->alpha_rel;
            p->gain_db[ch][b] += (target - p->gain_db[ch][b]) * a;
            band_gain[ch][b] = nh_db_to_lin(p->gain_db[ch][b]);
        }
    }

    for (int b = 0; b < NH_PROT_BANDS; b++) {
        int lo = p->bin_start[b], cnt = p->bin_count[b];
        for (int ch = 0; ch < 2; ch++) {
            float g = band_gain[ch][b];
            for (int k = lo; k < lo + cnt; k++) {
                p->re[ch][k] *= g;
                p->im[ch][k] *= g;
                if (k > 0 && k < n - k) {
                    p->re[ch][n - k] *= g;
                    p->im[ch][n - k] *= g;
                }
            }
        }
    }

    for (int ch = 0; ch < 2; ch++) {
        float out[2048];
        nh_fft_run(&p->fft, p->re[ch], p->im[ch], out, NULL, 1);
        for (int i = 0; i < n; i++) p->ola[ch][i] += out[i] * p->win[i];
    }
    for (int i = 0; i < hop; i++) {
        l[i] = p->ola[0][i];
        r[i] = p->ola[1][i];
    }
    for (int ch = 0; ch < 2; ch++) {
        for (int i = 0; i < n - hop; i++) p->ola[ch][i] = p->ola[ch][i + hop];
        for (int i = n - hop; i < n; i++) p->ola[ch][i] = 0.f;
    }
}

/* ------------------------------------------------ two band dynamic control */

void nh_drc_init(nh_drc_t *d, float fs, const nh_drc_cfg_t *cfg)
{
    memset(d, 0, sizeof(*d));
    d->cfg = *cfg;
    float xo[1] = { cfg->xover_hz > 0.f ? cfg->xover_hz : 250.f };
    for (int ch = 0; ch < 2; ch++) nh_xover_init(&d->xo[ch], fs, 2, xo);
    for (int ch = 0; ch < 2; ch++) {
        nh_env_init(&d->low_env[ch], cfg->low_attack_s, cfg->low_release_s, fs);
        nh_env_init(&d->hi_env[ch][0], cfg->short_attack_s, cfg->short_release_s, fs);
        nh_env_init(&d->hi_env[ch][1], cfg->mid_attack_s, cfg->mid_release_s, fs);
        nh_env_init(&d->hi_env[ch][2], cfg->long_attack_s, cfg->long_release_s, fs);
    }
    nh_drc_reset(d);
}

void nh_drc_reset(nh_drc_t *d)
{
    for (int ch = 0; ch < 2; ch++) {
        nh_xover_reset(&d->xo[ch]);
        d->low_env[ch].env = 0.f;
        for (int k = 0; k < 3; k++) d->hi_env[ch][k].env = 0.f;
        d->low_gain_db[ch] = 0.f;
        d->hi_gain_db[ch] = 0.f;
    }
}

float nh_drc_worst_db(const nh_drc_t *d)
{
    float worst = 0.f;
    for (int ch = 0; ch < 2; ch++) {
        if (d->low_gain_db[ch] < worst) worst = d->low_gain_db[ch];
        if (d->hi_gain_db[ch] < worst) worst = d->hi_gain_db[ch];
    }
    return worst;
}

/* static curve: below the threshold the band passes, above it the excess is
 * multiplied by the rate */
static inline float nh_drc_curve(const nh_drc_cfg_t *cfg, float lvl_db)
{
    if (lvl_db <= cfg->threshold_db) return 0.f;
    float slope = 1.f - cfg->rate;
    if (slope < 0.f) slope = 0.f;
    if (slope > 1.f) slope = 1.f;
    return -(lvl_db - cfg->threshold_db) * slope;
}

void nh_drc_run(nh_drc_t *d, float *l, float *r)
{
    const float makeup = nh_db_to_lin(d->cfg.output_gain_db);
    float band[2][2];
    nh_xover_run(&d->xo[0], *l, band[0]);
    nh_xover_run(&d->xo[1], *r, band[1]);

    float yl = 0.f, yr = 0.f;
    for (int ch = 0; ch < 2; ch++) {
        /* low band: one slow detector */
        float pl = nh_env_run(&d->low_env[ch], band[ch][0]);
        float gr = nh_drc_curve(&d->cfg, nh_lin_to_db(pl));
        float a = gr < d->low_gain_db[ch] ? 0.5f : 0.02f;
        d->low_gain_db[ch] += (gr - d->low_gain_db[ch]) * a;

        /* high band: three detectors, the most restrictive wins */
        float worst = 0.f;
        for (int k = 0; k < 3; k++) {
            float pk = nh_env_run(&d->hi_env[ch][k], band[ch][1]);
            float g = nh_drc_curve(&d->cfg, nh_lin_to_db(pk));
            if (g < worst) worst = g;
        }
        a = worst < d->hi_gain_db[ch] ? 0.5f : 0.02f;
        d->hi_gain_db[ch] += (worst - d->hi_gain_db[ch]) * a;

        float out = band[ch][0] * nh_db_to_lin(d->low_gain_db[ch]) +
                    band[ch][1] * nh_db_to_lin(d->hi_gain_db[ch]);
        if (ch == 0) yl = out * makeup;
        else yr = out * makeup;
    }
    *l = yl;
    *r = yr;
}

/* ------------------------------------------------- binaural spatial (HRTF) */

int nh_hrir_load(nh_hrir_t *h, const char *path)
{
    memset(h, 0, sizeof(*h));
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    unsigned char head[32];
    if (fread(head, 1, sizeof head, f) != sizeof head) { fclose(f); return -1; }
    if (memcmp(head, "NHRI", 4) != 0) { fclose(f); return -1; }
    uint32_t version, ndirs, taps, rate;
    float first_az, step;
    uint32_t flags;
    memcpy(&version, head + 4, 4);
    memcpy(&ndirs, head + 8, 4);
    memcpy(&taps, head + 12, 4);
    memcpy(&rate, head + 16, 4);
    memcpy(&first_az, head + 20, 4);
    memcpy(&step, head + 24, 4);
    memcpy(&flags, head + 28, 4);
    if (version != 1 || ndirs < 2 || taps < 8) { fclose(f); return -1; }
    size_t want = (size_t)ndirs * 2 * taps;
    h->data = malloc(want * sizeof(float));
    if (!h->data) { fclose(f); return -1; }
    if (fread(h->data, sizeof(float), want, f) != want) {
        fclose(f); free(h->data); h->data = NULL; return -1;
    }
    fclose(f);
    h->ndirs = (int)ndirs;
    h->taps = (int)taps;
    h->rate = (int)rate;
    h->first_az = first_az;
    h->step = step;
    (void)flags;
    return 0;
}

void nh_hrir_free(nh_hrir_t *h)
{
    free(h->data);
    memset(h, 0, sizeof(*h));
}

int nh_hrir_interp(const nh_hrir_t *h, float azimuth, float *left, float *right)
{
    if (!h || !h->data) return -1;
    float pos = (azimuth - h->first_az) / h->step;
    /* wrap into the grid, which covers the full circle */
    int n = h->ndirs;
    float span = (float)n;
    while (pos < 0.f) pos += span;
    while (pos >= span) pos -= span;
    int i0 = (int)pos;
    int i1 = (i0 + 1) % n;
    float f = pos - (float)i0;
    const float *d0 = h->data + (size_t)i0 * 2 * h->taps;
    const float *d1 = h->data + (size_t)i1 * 2 * h->taps;
    for (int t = 0; t < h->taps; t++) {
        left[t] = d0[t] * (1.f - f) + d1[t] * f;
        right[t] = d0[h->taps + t] * (1.f - f) + d1[h->taps + t] * f;
    }
    return 0;
}

int nh_spatial_init(nh_spatial_t *sp, float fs, int hop, const nh_spatial_cfg_t *cfg,
                    const nh_hrir_t *hrir)
{
    memset(sp, 0, sizeof(*sp));
    if (!hrir || !hrir->data) return -1;
    sp->cfg = *cfg;
    sp->hrir = hrir;
    sp->hop = hop;
    if (hop < 64) hop = 256;
    sp->hop = hop;

    int taps = hrir->taps;
    float *lir = malloc((size_t)taps * sizeof(float));
    float *rir = malloc((size_t)taps * sizeof(float));
    float *tmp = calloc((size_t)taps, sizeof(float));
    if (!lir || !rir || !tmp) { free(lir); free(rir); free(tmp); return -1; }

    for (int s = 0; s < NH_SPATIAL_MAX_SRC; s++) {
        sp->src[s] = calloc((size_t)hop, sizeof(float));
        if (!sp->src[s]) { free(lir); free(rir); free(tmp); return -1; }
        if (nh_hrir_interp(hrir, cfg->speaker_azimuth[s], lir, rir) != 0) {
            free(lir); free(rir); free(tmp); return -1;
        }
        /* the convolver needs block aligned taps; pad the interpolation result */
        memset(tmp, 0, (size_t)taps * sizeof(float));
        memcpy(tmp, lir, (size_t)taps * sizeof(float));
        if (nh_conv_init(&sp->conv[s][0], tmp, taps, hop) != 0) {
            free(lir); free(rir); free(tmp); return -1;
        }
        memcpy(tmp, rir, (size_t)taps * sizeof(float));
        if (nh_conv_init(&sp->conv[s][1], tmp, taps, hop) != 0) {
            free(lir); free(rir); free(tmp); return -1;
        }
    }
    free(lir); free(rir); free(tmp);

    /* rear pair delay and the low pass used for the LFE channel */
    float dr_ms = cfg->rear_delay_ms > 0.f ? cfg->rear_delay_ms : 12.f;
    sp->delay_len = (int)(dr_ms * 0.001f * fs);
    if (sp->delay_len < 1) sp->delay_len = 1;
    if (sp->delay_len > 4096) sp->delay_len = 4096;
    sp->delay = calloc((size_t)sp->delay_len, sizeof(float));
    if (!sp->delay) return -1;
    for (int ch = 0; ch < 2; ch++)
        sp->lfe_lp[ch].c = nh_bq_design(BQ_LPF, 120.0, 0.7071, 0, 1, fs);

    sp->ready = 1;
    return 0;
}

void nh_spatial_free(nh_spatial_t *sp)
{
    for (int s = 0; s < NH_SPATIAL_MAX_SRC; s++) {
        nh_conv_free(&sp->conv[s][0]);
        nh_conv_free(&sp->conv[s][1]);
        free(sp->src[s]);
    }
    free(sp->delay);
    memset(sp, 0, sizeof(*sp));
}

void nh_spatial_reset(nh_spatial_t *sp)
{
    for (int s = 0; s < NH_SPATIAL_MAX_SRC; s++) {
        nh_conv_reset(&sp->conv[s][0]);
        nh_conv_reset(&sp->conv[s][1]);
        memset(sp->src[s], 0, (size_t)sp->hop * sizeof(float));
    }
    if (sp->delay) memset(sp->delay, 0, (size_t)sp->delay_len * sizeof(float));
    sp->delay_pos = 0;
    for (int ch = 0; ch < 2; ch++) nh_bq_reset(&sp->lfe_lp[ch]);
}

/* upmix stereo into the eight source signals, then place each one binaurally */
void nh_spatial_run(nh_spatial_t *sp, float *l, float *r)
{
    if (!sp->ready || !sp->cfg.enabled) return;
    const int hop = sp->hop;
    const nh_spatial_cfg_t *c = &sp->cfg;

    for (int i = 0; i < hop; i++) {
        float ls = l[i], rs = r[i];
        float centre = 0.5f * (ls + rs) * c->center_gain;
        float side = 0.5f * (ls - rs) * c->side_gain;

        /* rear pair reads the side signal through a short delay line */
        float delayed = sp->delay[sp->delay_pos];
        sp->delay[sp->delay_pos] = side;
        if (++sp->delay_pos >= sp->delay_len) sp->delay_pos = 0;

        float lfe = nh_bq_run(&sp->lfe_lp[0], 0.5f * (ls + rs)) * c->lfe_gain;

        sp->src[0][i] = ls - 0.5f * centre;      /* front left  */
        sp->src[1][i] = rs - 0.5f * centre;      /* front right */
        sp->src[2][i] = centre;                  /* centre      */
        sp->src[3][i] = lfe;                     /* LFE         */
        sp->src[4][i] = side;                    /* side left   */
        sp->src[5][i] = -side;                   /* side right  */
        sp->src[6][i] = delayed * c->rear_gain;  /* rear left   */
        sp->src[7][i] = -delayed * c->rear_gain; /* rear right  */
    }

    float acc_l[HOP_STATIC], acc_r[HOP_STATIC];
    for (int i = 0; i < hop && i < HOP_STATIC; i++) { acc_l[i] = 0.f; acc_r[i] = 0.f; }

    for (int s = 0; s < NH_SPATIAL_MAX_SRC; s++) {
        float outl[HOP_STATIC], outr[HOP_STATIC];
        nh_conv_run(&sp->conv[s][0], sp->src[s], outl);
        nh_conv_run(&sp->conv[s][1], sp->src[s], outr);
        for (int i = 0; i < hop; i++) { acc_l[i] += outl[i]; acc_r[i] += outr[i]; }
    }

    float g = c->output_gain > 0.f ? c->output_gain : 1.f;
    for (int i = 0; i < hop; i++) { l[i] = acc_l[i] * g; r[i] = acc_r[i] * g; }
}
