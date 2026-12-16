/* Deterministic output to compare the default backend with an independently
 * compiled scalar build. Does not need a device profile or an audio server. */
#include "dsp.h"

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

int main(void)
{
    const int lengths[] = {1, 129, 256, 678, 2048, 8192};
    for (int n = 8; n <= 4096; n *= 2) transforms(n);
    for (int block = 16; block <= 2048; block *= 2)
        for (size_t i = 0; i < sizeof(lengths) / sizeof(lengths[0]); ++i)
            convolution(block, lengths[i]);
    return fflush(stdout) == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
