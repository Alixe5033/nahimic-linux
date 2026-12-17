/* Deterministic output to compare the default backend with an independently
 * compiled scalar build. Does not need a device profile or an audio server. */
#include "dsp.h"

#include <fenv.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static float sample(void)
{
    static uint32_t seed = 1435;
    seed = 1664525u * seed + 1013904223u;
    return (float)(int32_t)seed * 0x1p-31f;
}

static void emit(const float *x, int n)
{
    /* Inputs are bounded by one, so even the longest complex transform
     * is bounded by 4096 * sqrt(2). Reject non-finite or broken output. */
    for (int i = 0; i < n; ++i) {
        if (!(fabsf(x[i]) < 8192.f)) {
            fprintf(stderr, "Invalid DSP output at index %d of %d\n", i, n);
            exit(EXIT_FAILURE);
        }
    }
    if (fwrite(x, sizeof(float), n, stdout) != (size_t)n) exit(EXIT_FAILURE);
}

#ifndef NH_ONLY_ROUNDING
static void transforms(int n)
{
    nh_fft_t f;
    float x[4096], y[4096], re[4096], im[4096];
    if (nh_fft_init(&f, n)) exit(EXIT_FAILURE);
    for (int i = 0; i < n; ++i) x[i] = sample();
    nh_fft_run(&f, x, NULL, re, im, 0);
    nh_fft_run(&f, re, im, re, im, 1);
    for (int i = 0; i < n; ++i) {
        if (!(fabsf(re[i] - x[i]) < 1e-5f && fabsf(im[i]) < 1e-5f)) {
            fprintf(stderr, "FFT round trip failed at size %d, index %d\n", n, i);
            exit(EXIT_FAILURE);
        }
    }

    for (int trial = 0; trial < 4; ++trial) {
        for (int j = 0; j < n; ++j) {
            x[j] = sample() * (trial != 0);
            y[j] = sample() * (trial != 0);
        }
        for (int inverse = 0; inverse <= 1; ++inverse) {
            for (int use_im = 0; use_im <= 1; ++use_im) {
                const float *iy = use_im ? y : NULL;
                nh_fft_run(&f, x, iy, re, im, inverse);
                emit(re, n);
                emit(im, n);
                memcpy(re, x, n * sizeof(float));
                nh_fft_run(&f, re, iy, re, NULL, inverse);
                emit(re, n);
            }
        }
    }
    nh_fft_free(&f);
}

static void convolution(int block, int length)
{
    float taps[8192], x[2048], out[2048];
    nh_conv_t c;
    for (int i = 0; i < length; ++i) taps[i] = sample() * .01f;
    if (nh_conv_init(&c, taps, length, block)) exit(EXIT_FAILURE);
    /* Wrap the ring, then reset it and check the full impulse response. */
    int reset = 2 * c.parts + 3;
    for (int rep = 0; rep < 2 * reset; ++rep) {
        if (rep == reset) nh_conv_reset(&c);
        for (int j = 0; j < block; ++j)
            x[j] = rep < reset ? sample() : (float)(rep == reset && j == 0);
        float *dest = rep & 1 ? out : x;
        nh_conv_run(&c, x, dest);
        if (rep >= reset) {
            for (int j = 0; j < block; ++j) {
                int i = (rep - reset) * block + j;
                float expected = i < length ? taps[i] : 0.f;
                if (!(fabsf(dest[j] - expected) < 1e-6f)) {
                    fprintf(stderr, "FIR mismatch at block %d, length %d, index %d\n",
                            block, length, i);
                    exit(EXIT_FAILURE);
                }
            }
        }
        emit(dest, block);
    }
    nh_conv_free(&c);
}
#endif

static void fir_fail(const char *what)
{
    fprintf(stderr, "Synthetic FIR test failed: %s\n", what);
    exit(EXIT_FAILURE);
}

typedef struct {
    float *hr, *hi;
    size_t len;
} spectra_snapshot_t;

static void snapshot_spectra(const nh_conv_t *c, spectra_snapshot_t *s)
{
    s->len = (size_t)c->parts * (size_t)c->n;
    s->hr = malloc(s->len * sizeof(float));
    s->hi = malloc(s->len * sizeof(float));
    if (!s->hr || !s->hi) fir_fail("out of memory");
    memcpy(s->hr, c->hr, s->len * sizeof(float));
    memcpy(s->hi, c->hi, s->len * sizeof(float));
}

static void require_spectra(const nh_conv_t *c, const spectra_snapshot_t *s)
{
    if (memcmp(c->hr, s->hr, s->len * sizeof(float)) != 0 ||
        memcmp(c->hi, s->hi, s->len * sizeof(float)) != 0)
        fir_fail("original partition spectra hr/hi changed");
}

static void free_spectra(spectra_snapshot_t *s)
{
    free(s->hr);
    free(s->hi);
    s->hr = s->hi = NULL;
}

static void run_pair(nh_conv_t *c, nh_conv_t *ci, const float *in, float *out,
                     float *alias, float *saved, int block)
{
    size_t bytes = (size_t)block * sizeof(float);
    memcpy(alias, in, bytes);
    memcpy(saved, in, bytes);
    nh_conv_run(c, in, out);
    if (memcmp(saved, in, bytes) != 0) fir_fail("input buffer was modified");
    nh_conv_run(ci, alias, alias);
    if (memcmp(out, alias, bytes) != 0)
        fir_fail("in-place output differs from out-of-place output");
    emit(out, block);
}

/* A synthetic FIR run that does not depend on the device profile. It exercises
 * impulse responses before and after reset, silence, noise wrapping the
 * partition ring, in-place aliasing, optional non-nearest rounding and the
 * immutability of the pre-transformed hr/hi partition spectra. */
static void run_fir_case(int block, int length, int rounding, float impulse_tol)
{
    int parts = (length + block - 1) / block;
    int old_round = fegetround();

    float *taps = malloc((size_t)length * sizeof(float));
    if (!taps) fir_fail("out of memory");
    for (int i = 0; i < length; ++i) taps[i] = sample() * .02f;

    if (rounding >= 0) {
        if (old_round < 0 || fesetround(rounding) != 0 ||
            fegetround() != rounding) {
            if (old_round >= 0) fesetround(old_round);
            free(taps);
            return; /* rounding mode unsupported on this target */
        }
    }

    nh_conv_t c, ci;
    if (nh_conv_init(&c, taps, length, block) != 0 ||
        nh_conv_init(&ci, taps, length, block) != 0)
        fir_fail("nh_conv_init failed");
    if (c.parts != parts || c.block != block || c.n != block * 2)
        fir_fail("unexpected partitioned convolution geometry");

    spectra_snapshot_t sc, sci;
    snapshot_spectra(&c, &sc);
    snapshot_spectra(&ci, &sci);

    size_t bytes = (size_t)block * sizeof(float);
    float *x = malloc(bytes), *out = malloc(bytes);
    float *alias = malloc(bytes), *saved = malloc(bytes);
    if (!x || !out || !alias || !saved) fir_fail("out of memory");

    /* Fresh impulse response, including the zero tail of a partial partition. */
    for (int rep = 0; rep <= parts; ++rep) {
        for (int j = 0; j < block; ++j)
            x[j] = (rep == 0 && j == 0) ? 1.f : 0.f;
        run_pair(&c, &ci, x, out, alias, saved, block);
        for (int j = 0; j < block; ++j) {
            int idx = rep * block + j;
            float expected = idx < length ? taps[idx] : 0.f;
            if (!(fabsf(out[j] - expected) < impulse_tol)) {
                fprintf(stderr, "Synthetic FIR impulse mismatch at block %d, "
                        "length %d, rounding %d, index %d\n",
                        block, length, rounding, idx);
                exit(EXIT_FAILURE);
            }
        }
    }
    require_spectra(&c, &sc);
    require_spectra(&ci, &sci);

    /* Noise long enough to wrap the input spectrum ring. */
    for (int rep = 0; rep < parts + 3; ++rep) {
        for (int j = 0; j < block; ++j) x[j] = sample();
        run_pair(&c, &ci, x, out, alias, saved, block);
    }
    require_spectra(&c, &sc);
    require_spectra(&ci, &sci);

    /* Reset must drop all history and leave the partition spectra untouched. */
    nh_conv_reset(&c);
    nh_conv_reset(&ci);
    require_spectra(&c, &sc);
    require_spectra(&ci, &sci);
    for (int rep = 0; rep < 2; ++rep) {
        memset(x, 0, bytes);
        run_pair(&c, &ci, x, out, alias, saved, block);
        for (int j = 0; j < block; ++j) {
            if (out[j] != 0.f) {
                fprintf(stderr, "Synthetic FIR silence not zero at block %d, "
                        "length %d, rounding %d, index %d\n",
                        block, length, rounding, j);
                exit(EXIT_FAILURE);
            }
        }
    }
    for (int rep = 0; rep <= parts; ++rep) {
        for (int j = 0; j < block; ++j)
            x[j] = (rep == 0 && j == 0) ? 1.f : 0.f;
        run_pair(&c, &ci, x, out, alias, saved, block);
        for (int j = 0; j < block; ++j) {
            int idx = rep * block + j;
            float expected = idx < length ? taps[idx] : 0.f;
            if (!(fabsf(out[j] - expected) < impulse_tol)) {
                fprintf(stderr, "Synthetic FIR post-reset impulse mismatch at "
                        "block %d, length %d, rounding %d, index %d\n",
                        block, length, rounding, idx);
                exit(EXIT_FAILURE);
            }
        }
    }
    require_spectra(&c, &sc);
    require_spectra(&ci, &sci);

    free(x); free(out); free(alias); free(saved);
    free_spectra(&sc);
    free_spectra(&sci);
    nh_conv_free(&c);
    nh_conv_free(&ci);
    free(taps);
    if (rounding >= 0) fesetround(old_round);
}

#ifndef NH_ONLY_ROUNDING
static void synthetic_fir(void)
{
    const int blocks[] = {16, 32, 64, 128, 256};
    const int parts[] = {31, 32, 33, 65};
    const int short_lengths[] = {31, 32, 33, 65};

    for (size_t bi = 0; bi < sizeof(blocks) / sizeof(blocks[0]); ++bi) {
        int block = blocks[bi];
        int tail = block - (block / 4 + 1);
        for (size_t pi = 0; pi < sizeof(parts) / sizeof(parts[0]); ++pi) {
            int length = (parts[pi] - 1) * block + tail;
            run_fir_case(block, length, -1, 1e-5f);
        }
    }
    for (size_t i = 0; i < sizeof(short_lengths) / sizeof(short_lengths[0]); ++i)
        run_fir_case(16, short_lengths[i], -1, 1e-5f);
}
#else
static void rounding_fir(void)
{
#if defined(FE_DOWNWARD) && defined(FE_UPWARD) && defined(FE_TOWARDZERO)
    const int modes[] = {FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO};
    const int block = 64;
    const int length = 65 * block - 13;
    for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); ++i)
        run_fir_case(block, length, modes[i], 2e-4f);
#endif
}
#endif

int main(void)
{
#ifdef NH_ONLY_ROUNDING
    rounding_fir();
#else
    const int lengths[] = {1, 129, 256, 678, 2048, 8192};
    for (int n = 8; n <= 4096; n *= 2) transforms(n);
    for (int block = 16; block <= 2048; block *= 2)
        for (size_t i = 0; i < sizeof(lengths) / sizeof(lengths[0]); ++i)
            convolution(block, lengths[i]);
    synthetic_fir();
#endif
    return fflush(stdout) == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
