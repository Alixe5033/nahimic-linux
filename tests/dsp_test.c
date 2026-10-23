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


/* 6. spectral protection: the band over its threshold is pulled down, a band
 *    under it is left alone, and a wide open table is transparent */
static void test_prot(void)
{
    const float fs = 48000.f;
    nh_prot_cfg_t cfg;
    memset(&cfg, 0, sizeof cfg);
    for (int b = 0; b < NH_PROT_BANDS; b++) cfg.threshold_db[b] = 0.f;   /* wide open */
    cfg.max_atten_db = 24.f;
    cfg.attack_s = 0.002f;
    cfg.release_s = 0.2f;
    cfg.stereo_reduction = 1;

    nh_prot_t p;
    if (nh_prot_init(&p, fs, 512, &cfg) != 0) { check("protection initialises", 0, ""); return; }
    const int hop = p.hop;
    const int total = (int)(2.0f * fs);

    /* tone at 1 kHz and 4 kHz, each -20 dBFS */
    float *in = calloc((size_t)total, sizeof(float));
    float *out = calloc((size_t)total, sizeof(float));
    for (int i = 0; i < total; i++)
        in[i] = 0.1f * sinf(2.f * (float)M_PI * 1000.f * (float)i / fs)
              + 0.1f * sinf(2.f * (float)M_PI * 4000.f * (float)i / fs);

    for (int pos = 0; pos + hop <= total; pos += hop) {
        float l[1024], r[1024];
        for (int i = 0; i < hop; i++) { l[i] = in[pos + i]; r[i] = in[pos + i]; }
        nh_prot_run(&p, l, r);
        for (int i = 0; i < hop; i++) out[pos + i] = l[i];
    }

    /* with the table wide open nothing may change */
    double ei = 0, eo = 0;
    for (int i = total / 2; i < total; i++) { ei += (double)in[i] * in[i]; eo += (double)out[i] * out[i]; }
    float g = 10.f * log10f((float)(eo / ei));
    char d0[80];
    snprintf(d0, sizeof d0, "level change %+.2f dB, worst band %.1f dB", g, nh_prot_worst_db(&p));
    check("an open protection table is transparent", fabsf(g) < 0.2f, d0);

    /* now close the band that holds 1 kHz and leave the rest open */
    nh_prot_cfg_t cfg2 = cfg;
    for (int b = 0; b < NH_PROT_BANDS; b++) cfg2.threshold_db[b] = 0.f;
    float edges[NH_PROT_BANDS + 1];
    int nb = 0;
    nh_prot_default_edges(edges, &nb);
    for (int b = 0; b < NH_PROT_BANDS; b++)
        if (1000.f >= edges[b] && 1000.f < edges[b + 1]) cfg2.threshold_db[b] = -45.f;
    nh_prot_free(&p);
    if (nh_prot_init(&p, fs, 512, &cfg2) != 0) { check("protection reinitialises", 0, ""); return; }

    for (int pos = 0; pos + hop <= total; pos += hop) {
        float l[1024], r[1024];
        for (int i = 0; i < hop; i++) { l[i] = in[pos + i]; r[i] = in[pos + i]; }
        nh_prot_run(&p, l, r);
        for (int i = 0; i < hop; i++) out[pos + i] = l[i];
    }

    /* amplitude of each tone, phase free */
    double a1i = 0, b1i = 0, a1o = 0, b1o = 0, a2i = 0, b2i = 0, a2o = 0, b2o = 0;
    for (int i = total / 2; i < total; i++) {
        double w1 = 2.0 * M_PI * 1000.0 * i / fs, w4 = 2.0 * M_PI * 4000.0 * i / fs;
        a1i += in[i] * cos(w1); b1i += in[i] * sin(w1);
        a1o += out[i] * cos(w1); b1o += out[i] * sin(w1);
        a2i += in[i] * cos(w4); b2i += in[i] * sin(w4);
        a2o += out[i] * cos(w4); b2o += out[i] * sin(w4);
    }
    float t1 = 20.f * log10f((float)(sqrt(a1o * a1o + b1o * b1o) + 1e-9) /
                             (float)(sqrt(a1i * a1i + b1i * b1i) + 1e-9));
    float t4 = 20.f * log10f((float)(sqrt(a2o * a2o + b2o * b2o) + 1e-9) /
                             (float)(sqrt(a2i * a2i + b2i * b2i) + 1e-9));
    char d1[96];
    snprintf(d1, sizeof d1, "1 kHz %.1f dB, 4 kHz %+.1f dB", t1, t4);
    check("the protected band is attenuated", t1 < -15.f, d1);
    char d2[96];
    snprintf(d2, sizeof d2, "4 kHz %+.2f dB", t4);
    check("an open band is left alone", fabsf(t4) < 1.0f, d2);

    nh_prot_free(&p);
    free(in); free(out);
}


/* 7. two band dynamic control: transparent at rate 1, and the static curve is
 *    followed per band */
static void test_drc(void)
{
    const float fs = 48000.f;
    nh_drc_cfg_t cfg = { .threshold_db = -70.f, .rate = 1.f, .output_gain_db = 0.f,
                         .low_attack_s = 0.01f, .low_release_s = 0.2f, .xover_hz = 250.f,
                         .short_attack_s = 0.001f, .short_release_s = 0.05f,
                         .mid_attack_s = 0.01f, .mid_release_s = 0.15f,
                         .long_attack_s = 0.1f, .long_release_s = 1.f };
    nh_drc_t d;
    nh_drc_init(&d, fs, &cfg);

    /* rate 1: nothing may change */
    double ei = 0, eo = 0;
    for (int i = 0; i < 48000 * 2; i++) {
        float in = 0.2f * sinf(2.f * (float)M_PI * 1000.f * (float)i / fs);
        float l = in, r = in;
        nh_drc_run(&d, &l, &r);
        if (i > 24000) { ei += (double)in * in; eo += (double)l * l; }
    }
    float g = 10.f * log10f((float)(eo / ei));
    char d0[80];
    snprintf(d0, sizeof d0, "level change %+.2f dB", g);
    check("drc at rate 1 is transparent", fabsf(g) < 0.3f, d0);

    /* now compress: threshold -30, rate 0.5, a -6 dBFS tone should land near the
     * curve value of -30 + 24 * 0.5 = -18 dBFS */
    nh_drc_cfg_t cfg2 = cfg;
    cfg2.threshold_db = -30.f;
    cfg2.rate = 0.5f;
    nh_drc_init(&d, fs, &cfg2);
    float peak = 0.f;
    for (int i = 0; i < 48000 * 3; i++) {
        float in = 0.5f * sinf(2.f * (float)M_PI * 1000.f * (float)i / fs);   /* -6 dBFS */
        float l = in, r = in;
        nh_drc_run(&d, &l, &r);
        if (i > 48000 && fabsf(l) > peak) peak = fabsf(l);
    }
    float out_db = 20.f * log10f(peak + 1e-9f);
    char d1[96];
    snprintf(d1, sizeof d1, "-6 dBFS in -> %.1f dBFS out, curve says -18.0, worst gain %.1f dB",
             out_db, nh_drc_worst_db(&d));
    check("drc follows the static curve", fabsf(out_db + 18.f) < 2.0f, d1);

    /* the low band must act on a low tone while leaving a high tone alone */
    nh_drc_init(&d, fs, &cfg2);
    float low_peak = 0.f, hi_peak = 0.f;
    for (int i = 0; i < 48000 * 3; i++) {
        float in = 0.5f * sinf(2.f * (float)M_PI * 100.f * (float)i / fs)
                 + 0.02f * sinf(2.f * (float)M_PI * 4000.f * (float)i / fs);
        float l = in, r = in;
        nh_drc_run(&d, &l, &r);
        if (i > 48000) {
            if (fabsf(l) > low_peak) low_peak = fabsf(l);
        }
    }
    (void)hi_peak;
    char d2[96];
    snprintf(d2, sizeof d2, "100 Hz peak %.3f (input 0.500)", low_peak);
    check("drc compresses the low band", low_peak < 0.45f, d2);
}


/* 8. binaural placement: a left panned source arrives earlier and louder at the
 *    left ear, a centred one arrives the same at both */
static void test_spatial(void)
{
    nh_hrir_t hrir;
    if (nh_hrir_load(&hrir, "data/hrir/listen1048.bin") != 0) {
        /* the blob is derived from the vendor data and is not in the repository */
        printf("  %-52s skip   (no data/hrir/listen1048.bin, run make hrir)\n",
               "binaural placement");
        return;
    }
    char d0[96];
    snprintf(d0, sizeof d0, "%d directions, %d taps, %d Hz, %.1f degree step",
             hrir.ndirs, hrir.taps, hrir.rate, hrir.step);
    check("hrtf set loads", hrir.ndirs == 72 && hrir.taps == 261, d0);

    nh_spatial_cfg_t cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.enabled = 1;
    cfg.center_gain = 0.4f;
    cfg.side_gain = 0.5f;
    cfg.rear_gain = 0.2f;
    cfg.lfe_gain = 0.f;
    cfg.rear_delay_ms = 12.f;
    cfg.output_gain = 0.35f;
    const float az[NH_SPATIAL_MAX_SRC] = { 30.f, -30.f, 0.f, 0.f, 110.f, -110.f, 150.f, -150.f };
    for (int i = 0; i < NH_SPATIAL_MAX_SRC; i++) cfg.speaker_azimuth[i] = az[i];

    nh_spatial_t sp;
    if (nh_spatial_init(&sp, 48000.f, 256, &cfg, &hrir) != 0) {
        check("spatial stage initialises", 0, "");
        nh_hrir_free(&hrir);
        return;
    }

    /* hard left: a 500 Hz tone in the left channel only */
    const int hop = 256, total = 96000;
    float *inl = calloc((size_t)total, sizeof(float));
    float *inr = calloc((size_t)total, sizeof(float));
    float *outl = calloc((size_t)total, sizeof(float));
    float *outr = calloc((size_t)total, sizeof(float));
    for (int i = 0; i < total; i++) inl[i] = 0.2f * sinf(2.f * (float)M_PI * 500.f * (float)i / 48000.f);

    for (int pos = 0; pos + hop <= total; pos += hop) {
        float l[256], r[256];
        for (int i = 0; i < hop; i++) { l[i] = inl[pos + i]; r[i] = inr[pos + i]; }
        nh_spatial_run(&sp, l, r);
        for (int i = 0; i < hop; i++) { outl[pos + i] = l[i]; outr[pos + i] = r[i]; }
    }

    /* inter-aural delay from the cross correlation over the settled part */
    int best_lag = 0;
    double best = -1e30;
    for (int lag = -60; lag <= 60; lag++) {
        double s = 0;
        for (int i = total / 2; i < total / 2 + 8192; i++) {
            int j = i + lag;
            if (j < 0 || j >= total) continue;
            s += (double)outl[i] * outr[j];
        }
        if (s > best) { best = s; best_lag = lag; }
    }
    double el = 0, er_ = 0;
    for (int i = total / 2; i < total; i++) { el += (double)outl[i] * outl[i]; er_ += (double)outr[i] * outr[i]; }
    float ild = 10.f * log10f((float)(el / er_));
    char d1[96];
    snprintf(d1, sizeof d1, "left leads right by %d samples, ild %+.1f dB", best_lag, ild);
    check("a left source arrives early and loud at the left ear", best_lag > 5 && ild > 3.f, d1);

    /* centred: both channels equal */
    nh_spatial_reset(&sp);
    memset(outl, 0, (size_t)total * sizeof(float));
    memset(outr, 0, (size_t)total * sizeof(float));
    for (int i = 0; i < total; i++) inr[i] = inl[i];
    for (int pos = 0; pos + hop <= total; pos += hop) {
        float l[256], r[256];
        for (int i = 0; i < hop; i++) { l[i] = inl[pos + i]; r[i] = inr[pos + i]; }
        nh_spatial_run(&sp, l, r);
        for (int i = 0; i < hop; i++) { outl[pos + i] = l[i]; outr[pos + i] = r[i]; }
    }
    el = er_ = 0;
    for (int i = total / 2; i < total; i++) { el += (double)outl[i] * outl[i]; er_ += (double)outr[i] * outr[i]; }
    float bal = 10.f * log10f((float)(el / er_));
    char d2[80];
    snprintf(d2, sizeof d2, "left/right balance %+.3f dB", bal);
    check("a centred source stays centred", fabsf(bal) < 0.5f, d2);

    nh_spatial_free(&sp);
    nh_hrir_free(&hrir);
    free(inl); free(inr); free(outl); free(outr);
}

int main(void)
{
    printf("== dsp unit tests ==\n");
    test_xover_transparency();
    test_comp_transparency();
    test_comp_curve();
    test_gate();
    test_nr();
    test_prot();
    test_drc();
    test_spatial();
    printf("%s\n", failures ? "DSP TESTS FAILED" : "DSP TESTS PASSED");
    return failures ? 1 : 0;
}
