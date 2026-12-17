/* Private to dsp.c. Only the kernels use AVX, so the same binary runs
 * on older CPUs. Each lane follows the scalar radix-2 operation order. */
#include <immintrin.h>

#define NH_AVX __attribute__((target("avx")))
#define NH_AVX_INLINE static inline NH_AVX __attribute__((always_inline))

static int fft_use_avx(int n)
{
    /* Eight groups of eight samples are needed for the initial transpose. */
    return n >= 64 && __builtin_cpu_supports("avx");
}

NH_AVX_INLINE void transpose_store(float *base, const int *rev, const __m256 v[8])
{
    __m256 pairs[8], quad[8];
    for (int i = 0; i < 8; i += 2) {
        pairs[i] = _mm256_unpacklo_ps(v[i], v[i + 1]);
        pairs[i + 1] = _mm256_unpackhi_ps(v[i], v[i + 1]);
    }
    for (int i = 0; i < 8; i += 4) {
        quad[i] = _mm256_shuffle_ps(pairs[i], pairs[i + 2], 0x44);
        quad[i + 1] = _mm256_shuffle_ps(pairs[i], pairs[i + 2], 0xee);
        quad[i + 2] = _mm256_shuffle_ps(pairs[i + 1], pairs[i + 3], 0x44);
        quad[i + 3] = _mm256_shuffle_ps(pairs[i + 1], pairs[i + 3], 0xee);
    }
    for (int i = 0; i < 4; i++) {
        _mm256_storeu_ps(base + rev[i], _mm256_permute2f128_ps(quad[i], quad[i + 4], 0x20));
        _mm256_storeu_ps(base + rev[i + 4], _mm256_permute2f128_ps(quad[i], quad[i + 4], 0x31));
    }
}

NH_AVX_INLINE void butterfly(__m256 *ur, __m256 *ui, __m256 *xr, __m256 *xi,
                              __m256 wr, __m256 wi)
{
    __m256 tr = *xr * wr - *xi * wi, ti = *xr * wi + *xi * wr;
    *xr = *ur - tr;
    *xi = *ui - ti;
    *ur += tr;
    *ui += ti;
}

/* Evaluate eight independent 8-point subtransforms using unit-stride
 * loads, then transpose once into bit-reversed group order. Thus the first
 * three radix-2 stages and bit reversal need only one pass over the data. */
NH_AVX_INLINE void first_three(nh_fft_t *f, const float *xr, const float *xi, __m256 sign)
{
    const int stride = f->n / 8;
    const int order[8] = {0, 4, 2, 6, 1, 5, 3, 7};
    __m256 wr[4], wi[4];
    for (int k = 0; k < 4; k++) {
        wr[k] = _mm256_set1_ps(f->cos_t[k * stride]);
        wi[k] = _mm256_xor_ps(_mm256_set1_ps(f->sin_t[k * stride]), sign);
    }
    for (int i = 0; i < stride; i += 8) {
        __m256 r[8], im[8];
        for (int k = 0; k < 8; k++) {
            int off = i + order[k] * stride;
            r[k] = _mm256_loadu_ps(xr + off);
            im[k] = xi ? _mm256_loadu_ps(xi + off) : _mm256_setzero_ps();
        }
#define BF(A, B, K) butterfly(&r[A], &im[A], &r[B], &im[B], wr[K], wi[K])
        BF(0, 1, 0); BF(2, 3, 0); BF(4, 5, 0); BF(6, 7, 0);
        BF(0, 2, 0); BF(1, 3, 2); BF(4, 6, 0); BF(5, 7, 2);
        BF(0, 4, 0); BF(1, 5, 1); BF(2, 6, 2); BF(3, 7, 3);
#undef BF
        transpose_store(f->re, f->rev + i, r);
        transpose_store(f->im, f->rev + i, im);
    }
}

NH_AVX_INLINE void fft_stage(nh_fft_t *f, int h, __m256 sign,
                             float *lo, float *hi, float *imag, __m256 scale)
{
    const int n = f->n;
    for (int i = 0; i < n; i += 2 * h) {
        for (int j = 0; j < h; j += 8) {
            int k = n - 2 * h + j;
            __m256 wr = _mm256_loadu_ps(f->cos_t + k);
            __m256 wi = _mm256_xor_ps(_mm256_loadu_ps(f->sin_t + k), sign);
            float *r = f->re + i + j, *im = f->im + i + j;
            __m256 ur = _mm256_loadu_ps(r), ui = _mm256_loadu_ps(im);
            __m256 xr = _mm256_loadu_ps(r + h), xi = _mm256_loadu_ps(im + h);
            butterfly(&ur, &ui, &xr, &xi, wr, wi);
            if (lo) _mm256_storeu_ps(lo + i + j, ur * scale);
            _mm256_storeu_ps(hi + i + j, xr * scale);
            if (imag) {
                _mm256_storeu_ps(imag + i + j, ui * scale);
                _mm256_storeu_ps(imag + i + j + h, xi * scale);
            }
        }
    }
}

static NH_AVX void nh_fft_avx(nh_fft_t *f, const float *in_re, const float *in_im,
                              float *out_re, float *out_im, int inverse, int tail_only)
{
    const int n = f->n;
    /* Negate the sine for a forward transform, including sin(0). */
    const __m256 sign = _mm256_castsi256_ps(_mm256_set1_epi32(inverse ? 0 : INT32_MIN));
    first_three(f, in_re, in_im, sign);

    for (int h = 8; h < n / 2; h *= 2)
        fft_stage(f, h, sign, f->re, f->re + h, f->im, _mm256_set1_ps(1.f));

    /* Fuse the last stage with scaling and the copy to the caller. */
    __m256 scale = _mm256_set1_ps(inverse ? 1.f / n : 1.f);
    if (tail_only) fft_stage(f, n / 2, sign, NULL, out_re, NULL, scale);
    else fft_stage(f, n / 2, sign, out_re, out_re + n / 2, out_im, scale);
}

/* Accumulate one partition across bins, preserving the order per bin. */
static NH_AVX void cmac_avx(float *ar, float *ai, const float *xr, const float *xi,
                            const float *hr, const float *hi, int n)
{
    for (int k = 0; k < n; k += 8) {
        __m256 r = _mm256_loadu_ps(xr + k), i = _mm256_loadu_ps(xi + k);
        __m256 a = _mm256_loadu_ps(hr + k), b = _mm256_loadu_ps(hi + k);
        _mm256_storeu_ps(ar + k, _mm256_loadu_ps(ar + k) + (r * a - i * b));
        _mm256_storeu_ps(ai + k, _mm256_loadu_ps(ai + k) + (r * b + i * a));
    }
}

#undef NH_AVX_INLINE
#undef NH_AVX
