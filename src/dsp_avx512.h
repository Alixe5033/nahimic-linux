/* Optional AVX-512 accumulation for long partitioned convolutions.
 *
 * Coefficients are pre-ordered as 16-bin tiles followed by partition, so one
 * tile keeps its complex accumulators in registers across the whole ring.
 * The scalar/AVX layouts and every input history spectrum are left untouched.
 * Runtime dispatch is used, so the rest of the binary keeps the baseline ISA.
 * NH_NO_AVX512 removes this optional path without disabling plain AVX. */
#ifndef NH_DSP_AVX512_H
#define NH_DSP_AVX512_H

#if !defined(NH_NO_AVX512) && defined(__x86_64__) \
    && (defined(__GNUC__) || defined(__clang__))
#define NH_HAVE_AVX512 1

#include <immintrin.h>

/* No FMA: the scalar path rounds every product and sum separately. Keep the
 * compiler from contracting either language expressions or intrinsics. */
#if defined(__clang__)
#define NH_AVX512 __attribute__((target("avx512f"), target("no-fma")))
#else
#define NH_AVX512 __attribute__((target("avx512f"), optimize("fp-contract=off")))
#endif

#define NH_AVX512_MIN_PARTS 4
#define NH_AVX512_MIN_N 256
/* Conservative caps: the hot working set of the packed path is four float
 * arrays (packed coefficients plus input ring spectra), 16 bytes per
 * partition-bin, so P*n <= 16384 holds it to 256 KiB (L2-sized). Larger
 * transforms keep the original AVX path instead of allocating this copy. */
#define NH_AVX512_MAX_N 512
#define NH_AVX512_MAX_PN 16384

static inline int nh_avx512_cpu_ok(void)
{
    return __builtin_cpu_supports("avx512f") != 0;
}

/* Bit-exact conjugate symmetry over the bins that can be mirrored.
 * n is a multiple of 32, so m = n/2 - 16 is a multiple of 16 and the range
 * 1..m is covered by complete 16-bin vectors. */
static NH_AVX512 int nh_avx512_symmetric(const float *re, const float *im,
                                         int n, int m)
{
    const __m512i rev = _mm512_set_epi32(0, 1, 2, 3, 4, 5, 6, 7,
                                         8, 9, 10, 11, 12, 13, 14, 15);
    const __m512i sign = _mm512_set1_epi32((int)0x80000000u);
    for (int k = 1; k + 15 <= m; k += 16) {
        __m512i ar = _mm512_loadu_si512(re + k);
        __m512i br = _mm512_loadu_si512(re + n - k - 15);
        br = _mm512_permutexvar_epi32(rev, br);
        if (_mm512_cmpeq_epi32_mask(ar, br) != 0xffff)
            return 0;
        __m512i ai = _mm512_loadu_si512(im + k);
        __m512i bi = _mm512_loadu_si512(im + n - k - 15);
        bi = _mm512_permutexvar_epi32(rev, bi);
        if (_mm512_cmpeq_epi32_mask(_mm512_xor_si512(ai, bi), sign) != 0xffff)
            return 0;
    }
    return 1;
}

/* Reject zero, subnormal and non-finite components, as the original strict
 * mirror condition does before trusting a sign-flipped result. */
static NH_AVX512 int nh_avx512_normal_range(const float *x, int m)
{
    const __m512i expmask = _mm512_set1_epi32(0x7f800000);
    const __m512i zero = _mm512_setzero_si512();
    for (int k = 1; k + 15 <= m; k += 16) {
        __m512i exponent = _mm512_and_si512(_mm512_loadu_si512(x + k), expmask);
        __mmask16 bad = _mm512_cmpeq_epi32_mask(exponent, zero) |
                        _mm512_cmpeq_epi32_mask(exponent, expmask);
        if (bad)
            return 0;
    }
    return 1;
}

static inline void nh_avx512_reflect(float *re, float *im, int n, int m)
{
    for (int k = 1; k <= m; k++) {
        re[n - k] = re[k];
        im[n - k] = -im[k];
    }
}

/* Prepare once at init. On allocation failure the optional path is simply
 * left disabled; the original coefficients stay valid for the fallback. */
static void nh_avx512_prepare(nh_conv_t *c)
{
    if (!nh_avx512_cpu_ok())
        return;
    if (c->n != c->fft.n || c->n < NH_AVX512_MIN_N ||
        c->n > NH_AVX512_MAX_N || c->n % 32 != 0 ||
        c->block % 16 != 0 || c->parts < NH_AVX512_MIN_PARTS)
        return;

    const int n = c->n, P = c->parts;
    const size_t pn = (size_t)P * (size_t)n;
    if (pn > (size_t)NH_AVX512_MAX_PN)
        return;

    const int m = n / 2 - 16;
    for (int p = 0; p < P; p++) {
        size_t off = (size_t)p * (size_t)n;
        if (!nh_avx512_symmetric(c->hr + off, c->hi + off, n, m))
            return;
    }

    float *hr = calloc(pn, sizeof(float));
    float *hi = calloc(pn, sizeof(float));
    unsigned char *sym = calloc((size_t)P, sizeof(unsigned char));
    if (!hr || !hi || !sym) {
        free(hr);
        free(hi);
        free(sym);
        return;
    }

    const int tiles = n / 16;
    for (int t = 0; t < tiles; t++) {
        for (int p = 0; p < P; p++) {
            size_t dst = ((size_t)t * (size_t)P + (size_t)p) * 16;
            size_t src = (size_t)p * (size_t)n + (size_t)t * 16;
            memcpy(hr + dst, c->hr + src, 16 * sizeof(float));
            memcpy(hi + dst, c->hi + src, 16 * sizeof(float));
        }
    }

    c->hr512 = hr;
    c->hi512 = hi;
    c->ring_sym = sym;
    /* Reset history is zero; zero spectra add only signed zero to a normal
     * accumulator, so they may start marked symmetric. */
    memset(sym, 1, (size_t)P);
}

/* Called after the new spectrum has been written into its ring slot. */
static inline void nh_avx512_note(nh_conv_t *c)
{
    const int n = c->n, m = n / 2 - 16;
    const size_t off = (size_t)c->pos * (size_t)n;
    c->ring_sym[c->pos] =
        (unsigned char)nh_avx512_symmetric(c->xr + off, c->xi + off, n, m);
}

/* Strict condition checked before any packed accumulation: allocated
 * symmetric taps, complete symmetric history, nearest rounding, no
 * flush-to-zero mode, and finite normal values in the new spectrum. */
static inline int nh_avx512_can_mirror(const nh_conv_t *c)
{
    if (!c->hr512)
        return 0;
    for (int p = 0; p < c->parts; p++) {
        if (!c->ring_sym[p])
            return 0;
    }
    unsigned csr = _mm_getcsr();
    if ((csr & _MM_ROUND_MASK) != _MM_ROUND_NEAREST)
        return 0;
    if (csr & 0x8040u) /* FTZ or DAZ */
        return 0;

    const int n = c->n, m = n / 2 - 16;
    const size_t off = (size_t)c->pos * (size_t)n;
    return nh_avx512_normal_range(c->xr + off, m) &&
           nh_avx512_normal_range(c->xi + off, m);
}

/* The lower-half accumulators are the values copied by reflection. If any
 * is zero, subnormal or non-finite, finish the upper tiles instead. */
static inline int nh_avx512_output_normal(const nh_conv_t *c)
{
    const int m = c->n / 2 - 16;
    return nh_avx512_normal_range(c->ar, m) &&
           nh_avx512_normal_range(c->ai, m);
}

/* Accumulate one 16-bin tile across all partitions in their original order.
 * Every multiply/subtract/add is a separate instruction, matching scalar. */
static NH_AVX512 void nh_avx512_accum_tiles(nh_conv_t *c, int t0, int t1)
{
    const int n = c->n, P = c->parts, pos = c->pos;
    for (int t = t0; t < t1; t++) {
        const int k = t * 16;
        __m512 ar = _mm512_setzero_ps();
        __m512 ai = _mm512_setzero_ps();
        int idx = pos;
        const size_t roff = (size_t)t * (size_t)P * 16;
        const float *hr = c->hr512 + roff;
        const float *hi = c->hi512 + roff;
        for (int p = 0; p < P; p++) {
            const float *xr = c->xr + (size_t)idx * (size_t)n + k;
            const float *xi = c->xi + (size_t)idx * (size_t)n + k;
            __m512 vr = _mm512_loadu_ps(xr);
            __m512 vi = _mm512_loadu_ps(xi);
            __m512 wr = _mm512_loadu_ps(hr);
            __m512 wi = _mm512_loadu_ps(hi);
            __m512 rr = _mm512_sub_ps(_mm512_mul_ps(vr, wr),
                                      _mm512_mul_ps(vi, wi));
            __m512 ri = _mm512_add_ps(_mm512_mul_ps(vr, wi),
                                      _mm512_mul_ps(vi, wr));
            ar = _mm512_add_ps(ar, rr);
            ai = _mm512_add_ps(ai, ri);
            hr += 16;
            hi += 16;
            if (--idx < 0)
                idx = P - 1;
        }
        _mm512_storeu_ps(c->ar + k, ar);
        _mm512_storeu_ps(c->ai + k, ai);
    }
}

#undef NH_AVX512
#endif /* !NH_NO_AVX512 */
#endif /* NH_DSP_AVX512_H */
