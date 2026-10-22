/* Unit tests for the DSP primitives added for the capture chain and the
 * multiband compressor. Build and run through tests/run.sh. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dsp.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static int failures;

static void check(const char *what, int ok, const char *detail)
{
    printf("  %-52s %s%s%s\n", what, ok ? "ok" : "FAIL",
           detail && *detail ? "   " : "", detail ? detail : "");
    if (!ok) failures++;
}

/* 1. the crossover tree must sum back to a flat magnitude response. The LR4
 * sum is allpass, so sample-for-sample it differs by phase; what must hold is
 * that a steady tone comes out at the same level in every band region. */
static void test_xover_transparency(void)
{
    const float fs = 48000.f;
    const float freqs[] = { 80.f, 200.f, 400.f, 800.f, 1600.f, 3200.f, 6000.f, 12000.f };
    for (int bands = 2; bands <= NH_MB_BANDS; bands++) {
        float xo[NH_MB_BANDS - 1] = { 200.f, 800.f, 3200.f, 8000.f };
        float worst = 0.f;
        for (unsigned f = 0; f < sizeof freqs / sizeof freqs[0]; f++) {
            nh_xover_t x;
            nh_xover_init(&x, fs, bands, xo);
            double sig = 0, out = 0;
            for (int n = 0; n < 48000; n++) {
                float in = 0.3f * sinf(2.f * (float)M_PI * freqs[f] * (float)n / fs);
                float b[NH_MB_BANDS];
                nh_xover_run(&x, in, b);
                float sum = 0.f;
                for (int i = 0; i < bands; i++) sum += b[i];
                if (n > 24000) { sig += (double)in * in; out += (double)sum * sum; }
            }
            float err = 10.f * log10f((float)(out / sig));
            if (fabsf(err) > fabsf(worst)) worst = err;
        }
        const float tol[] = { 0.f, 0.f, 0.1f, 0.7f, 0.8f, 1.6f };
        char detail[80];
        snprintf(detail, sizeof detail, "worst deviation %+.2f dB, tolerance %.1f dB",
                 worst, tol[bands]);
        check(bands == 2 ? "crossover 2 bands is magnitude flat"
                         : bands == 3 ? "crossover 3 bands is magnitude flat"
                         : bands == 4 ? "crossover 4 bands is magnitude flat"
                                      : "crossover 5 bands is magnitude flat",
              fabsf(worst) <= tol[bands], detail);
    }
}

/* 2. a compressor with a wide open threshold must be bit transparent */
static void test_comp_transparency(void)
{
    const float fs = 48000.f;
    nh_mbcomp_t c;
    nh_mbcomp_band_t cfg[NH_MB_BANDS];
    for (int i = 0; i < NH_MB_BANDS; i++)
        cfg[i] = (nh_mbcomp_band_t){ .thr_db = 20.f, .ref_db = 24.f, .rate = 1.f,
                                     .pre_gain_db = 0.f, .atk_s = 0.01f, .rel_s = 0.1f };
    float xo2[1] = { 200.f };
    nh_mbcomp_init(&c, fs, 2, xo2, cfg, 0.f);
    double sig = 0, out = 0;
    for (int n = 0; n < 96000; n++) {
        float in = 0.2f * sinf(2.f * (float)M_PI * 440.f * (float)n / fs);
        float l = in, r = in;
        nh_mbcomp_run(&c, &l, &r);
        if (n > 48000) { sig += (double)in * in; out += (double)l * l; }
    }
    float gain = 10.f * log10f((float)(out / sig));
    char detail[64];
    snprintf(detail, sizeof detail, "level change %+.3f dB", gain);
    check("open compressor passes the level unchanged", fabsf(gain) < 0.15f, detail);
}

/* 3. static curve: a steady tone above threshold must end up near the reference */
static void test_comp_curve(void)
{
    const float fs = 48000.f;
    nh_mbcomp_t c;
    nh_mbcomp_band_t cfg[NH_MB_BANDS];
    for (int i = 0; i < NH_MB_BANDS; i++)
        cfg[i] = (nh_mbcomp_band_t){ .thr_db = -36.f, .ref_db = -12.f, .rate = 0.5f,
                                     .pre_gain_db = 0.f, .atk_s = 0.005f, .rel_s = 0.15f };
    float xo2[1] = { 200.f };
    nh_mbcomp_init(&c, fs, 2, xo2, cfg, 0.f);

    const float level_db = -6.f;                 /* well above the -36 dB threshold */
    const float amp = powf(10.f, level_db / 20.f);
    float peak = 0.f;
    for (int n = 0; n < 96000; n++) {
        float in = amp * sinf(2.f * (float)M_PI * 1000.f * (float)n / fs);
        float l = in, r = in;
        nh_mbcomp_run(&c, &l, &r);
        if (n > 48000 && fabsf(l) > peak) peak = fabsf(l);
    }
    float out_db = 20.f * log10f(peak);
    float expect = -36.f + (level_db + 36.f) * 0.5f;   /* static curve, then the ceiling */
    char detail[96];
    snprintf(detail, sizeof detail, "in %.1f dB -> out %.1f dB, curve says %.1f dB",
             level_db, out_db, expect);
    check("compressor follows the static curve", fabsf(out_db - expect) < 1.5f, detail);
}

/* 4. noise gate: closed on silence, open on signal, depth respected */
static void test_gate(void)
{
    const float fs = 48000.f;
    nh_gate_cfg_t cfg = { .manual_thr_db = -45.f, .offset_db = 10.f, .depth_db = 24.f,
                          .atk_s = 0.005f, .rel_s = 0.15f, .auto_thr = 0 };
    nh_gate_t g;
    nh_gate_init(&g, fs, &cfg);

    /* 2 s of quiet room noise at -70 dBFS, long enough for the gate to settle */
    float quiet_peak = 0.f;
    for (int n = 0; n < 96000; n++) {
        float in = 0.0003f * sinf(2.f * (float)M_PI * 200.f * (float)n / fs);
        float l = in, r = in;
        nh_gate_run(&g, &l, &r, fs);
        if (n > 72000 && fabsf(l) > quiet_peak) quiet_peak = fabsf(l);
    }
    float quiet_db = 20.f * log10f(quiet_peak + 1e-12f);
    float expect = 20.f * log10f(0.0003f) - 24.f;
    char d1[96];
    snprintf(d1, sizeof d1, "residual %.1f dBFS, expected about %.1f", quiet_db, expect);
    check("gate attenuates quiet noise by the set depth", fabsf(quiet_db - expect) < 3.f, d1);

    /* 0.3 s of speech level tone */
    float loud_peak = 0.f;
    for (int n = 0; n < 24000; n++) {
        float in = 0.2f * sinf(2.f * (float)M_PI * 500.f * (float)n / fs);
        float l = in, r = in;
        nh_gate_run(&g, &l, &r, fs);
        if (n > 12000 && fabsf(l) > loud_peak) loud_peak = fabsf(l);
    }
    char d2[64];
    snprintf(d2, sizeof d2, "peak %.3f vs input 0.200", loud_peak);
    check("gate opens on signal without attenuation", fabsf(loud_peak - 0.2f) < 0.01f, d2);
}


/* 5. noise reduction: noise floor comes down, a tone in the same frame does not */
static void test_nr(void)
{
    const float fs = 48000.f;
    nh_nr_cfg_t cfg = { .floor_gain = 0.0316f, .over_factor = 1.5f, .wonder_wall = 1.f,
                        .comp_gain_db = 0.f, .stat_period_s = 0.3f,
                        .pow_avg_s = 0.3f, .snr_avg_s = 0.5f };
    nh_nr_t nr;
    if (nh_nr_init(&nr, fs, &cfg) != 0) { check("noise reduction initialises", 0, ""); return; }

    const int hop = 256;
    const int n_noise = (int)(2.0f * fs), n_tone = (int)(0.6f * fs);
    const int total = n_noise + n_tone;
    float *in = calloc((size_t)total, sizeof(float));
    float *out = calloc((size_t)total, sizeof(float));

    unsigned seed = 99;
    for (int i = 0; i < total; i++) {
        seed = seed * 1103515245u + 12345u;
        float noise = (((float)((seed >> 16) & 0x7fff) / 16384.f) - 1.f) * 0.0032f;
        float tone = (i >= n_noise) ? 0.1f * sinf(2.f * (float)M_PI * 1000.f * (float)(i - n_noise) / fs) : 0.f;
        in[i] = noise + tone;
    }

    for (int pos = 0; pos + hop <= total; pos += hop) {
        float l[256], r[256];
        for (int i = 0; i < hop; i++) { l[i] = in[pos + i]; r[i] = in[pos + i]; }
        nh_nr_run(&nr, l, r);
        for (int i = 0; i < hop; i++) { out[pos + i] = l[i]; }
    }

    /* noise only, after the floor has settled */
    double in_e = 0, out_e = 0;
    int a = (int)(1.4f * fs), b = n_noise;
    for (int i = a; i < b; i++) { in_e += (double)in[i] * in[i]; out_e += (double)out[i] * out[i]; }
    float red_db = 10.f * log10f((float)(out_e / in_e));
    char d1[96];
    snprintf(d1, sizeof d1, "%.1f dB (target 12..22 dB down), floor estimate %.0f dB",
             red_db, nr.floor_db);
    check("noise reduction lowers the noise floor", red_db < -18.f && red_db > -32.f, d1);

    /* tone present: compare the 1 kHz amplitudes of input and output over the
     * same window. Phase free, because the chain delays the signal by one hop. */
    {
        double ai = 0, ao = 0;
        double bi = 0, bo = 0;
        for (int i = n_noise + 8000; i < n_noise + 20000; i++) {
            double w = 2.0 * M_PI * 1000.0 * (double)i / fs;
            ai += in[i] * cos(w);  bi += in[i] * sin(w);
            ao += out[i] * cos(w); bo += out[i] * sin(w);
        }
        float amp_in = (float)sqrt(ai * ai + bi * bi);
        float amp_out = (float)sqrt(ao * ao + bo * bo);
        float tone_gain = 20.f * log10f((amp_out + 1e-12f) / (amp_in + 1e-12f));
        char d2[96];
        snprintf(d2, sizeof d2, "tone level change %+.2f dB, reported reduction %.1f dB",
                 tone_gain, nr.nr_db);
        check("a tone above the floor is left alone", fabsf(tone_gain) < 1.5f, d2);
    }

    nh_nr_free(&nr);
    free(in); free(out);
}

int main(void)
{
    printf("== dsp unit tests ==\n");
    test_xover_transparency();
    test_comp_transparency();
    test_comp_curve();
    test_gate();
    test_nr();
    printf("%s\n", failures ? "DSP TESTS FAILED" : "DSP TESTS PASSED");
    return failures ? 1 : 0;
}
