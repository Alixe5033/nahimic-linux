/* offline-test: drive nahimic_ladspa.so without PipeWire.
 *
 *   offline-test --so FILE --fs 48000 --probe           magnitude response of
 *                                                       the whole chain per freq
 *   offline-test --so FILE --in in.wav --out out.wav    render a file
 *   offline-test --so FILE --noise 10 --peak            stability / level test
 *
 * The plugin is dlopen()ed and driven through the LADSPA ABI, exactly like
 * PipeWire's filter-chain does, so this exercises the shipped artifact.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include "ladspa.h"
#include "device.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

typedef const LADSPA_Descriptor *(*desc_fn)(unsigned long);

static unsigned long g_label;   /* descriptor index, --label */

static LADSPA_Handle load(const char *so, float fs, const LADSPA_Descriptor **desc_out)
{
    void *h = dlopen(so, RTLD_NOW);
    if (!h) { fprintf(stderr, "dlopen: %s\n", dlerror()); return NULL; }
    desc_fn fn = (desc_fn)dlsym(h, "ladspa_descriptor");
    if (!fn) { fprintf(stderr, "no ladspa_descriptor\n"); return NULL; }
    const LADSPA_Descriptor *d = fn(g_label);
    if (!d) { fprintf(stderr, "descriptor 0 is NULL\n"); return NULL; }
    LADSPA_Handle inst = d->instantiate(d, (unsigned long)fs);
    if (!inst) { fprintf(stderr, "instantiate failed\n"); return NULL; }
    *desc_out = d;
    return inst;
}

static LADSPA_Handle make(const LADSPA_Descriptor *d, float fs)
{
    LADSPA_Handle inst = d->instantiate(d, (unsigned long)fs);
    if (inst) d->activate(inst);
    return inst;
}

/* ---- wav io (float32 or int16, stereo or mono) ---- */

typedef struct {
    float *data;      /* interleaved */
    int channels;
    long frames;
    int rate;
} audio_t;

static int wav_read(const char *path, audio_t *a)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    char id[4];
    if (fread(id, 1, 4, f) != 4 || memcmp(id, "RIFF", 4)) return -1;
    uint32_t sz; if (fread(&sz, 4, 1, f) != 1) return -1;
    if (fread(id, 1, 4, f) != 4 || memcmp(id, "WAVE", 4)) return -1;

    int bits = 16, ch = 2, rate = 48000, fmt = 1;
    long data_off = -1, data_len = 0;
    for (;;) {
        char ck[4];
        uint32_t clen;
        if (fread(ck, 1, 4, f) != 4) break;
        if (fread(&clen, 4, 1, f) != 1) break;
        if (!memcmp(ck, "fmt ", 4)) {
            uint16_t v16; uint32_t v32;
            if (fread(&v16, 2, 1, f) != 1) break;
            fmt = v16;
            if (fread(&v16, 2, 1, f) != 1) break;
            ch = v16;
            if (fread(&v32, 4, 1, f) != 1) break;
            rate = (int)v32;
            fseek(f, 6, SEEK_CUR);
            if (fread(&v16, 2, 1, f) != 1) break;
            bits = v16;
            if (clen > 16) fseek(f, (long)(clen - 16), SEEK_CUR);
        } else if (!memcmp(ck, "data", 4)) {
            data_off = ftell(f);
            data_len = (long)clen;
            fseek(f, (long)(clen + (clen & 1)), SEEK_CUR);
        } else {
            fseek(f, (long)(clen + (clen & 1)), SEEK_CUR);
        }
    }
    if (data_off < 0) return -1;

    int bytes = bits / 8;
    long frames = data_len / (bytes * ch);
    float *buf = malloc((size_t)frames * ch * sizeof(float));
    fseek(f, data_off, SEEK_SET);
    unsigned char *raw = malloc((size_t)data_len);
    if (fread(raw, 1, (size_t)data_len, f) != (size_t)data_len) { /* short read ok */ }
    for (long i = 0; i < frames * ch; i++) {
        if (bits == 32 && fmt == 3) {
            float v; memcpy(&v, raw + i * 4, 4); buf[i] = v;
        } else if (bits == 16) {
            int16_t v; memcpy(&v, raw + i * 2, 2); buf[i] = v / 32768.f;
        } else if (bits == 32) {
            int32_t v; memcpy(&v, raw + i * 4, 4); buf[i] = (float)(v / 2147483648.0);
        } else {
            buf[i] = 0.f;
        }
    }
    free(raw);
    fclose(f);
    a->data = buf; a->channels = ch; a->frames = frames; a->rate = rate;
    return 0;
}

static int wav_write(const char *path, const audio_t *a)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    long data_len = a->frames * a->channels * 4;
    uint32_t u32; uint16_t u16;
    fwrite("RIFF", 1, 4, f);
    u32 = (uint32_t)(36 + data_len); fwrite(&u32, 4, 1, f);
    fwrite("WAVEfmt ", 1, 8, f);
    u32 = 16; fwrite(&u32, 4, 1, f);
    u16 = 3; fwrite(&u16, 2, 1, f);                       /* IEEE float */
    u16 = (uint16_t)a->channels; fwrite(&u16, 2, 1, f);
    u32 = (uint32_t)a->rate; fwrite(&u32, 4, 1, f);
    u32 = (uint32_t)(a->rate * a->channels * 4); fwrite(&u32, 4, 1, f);
    u16 = (uint16_t)(a->channels * 4); fwrite(&u16, 2, 1, f);
    u16 = 32; fwrite(&u16, 2, 1, f);
    fwrite("data", 1, 4, f);
    u32 = (uint32_t)data_len; fwrite(&u32, 4, 1, f);
    fwrite(a->data, 4, (size_t)(a->frames * a->channels), f);
    fclose(f);
    return 0;
}

/* ---- processing ---- */

typedef struct {
    const LADSPA_Descriptor *d;
    LADSPA_Handle h;
    float *in[2], *out[2], *bypass;
    long in_pos, out_pos;
    long nframes;
} rig_t;

static void rig_init(rig_t *r, const LADSPA_Descriptor *d, float fs, long nframes)
{
    memset(r, 0, sizeof(*r));
    r->d = d;
    r->h = make(d, fs);
    r->nframes = nframes;
    for (int c = 0; c < 2; c++) {
        r->in[c] = calloc((size_t)nframes, sizeof(float));
        r->out[c] = calloc((size_t)nframes, sizeof(float));
    }
    r->bypass = calloc(1, sizeof(float));
    d->connect_port(r->h, 0, r->in[0]);
    d->connect_port(r->h, 1, r->in[1]);
    d->connect_port(r->h, 2, r->out[0]);
    d->connect_port(r->h, 3, r->out[1]);
    d->connect_port(r->h, 4, r->bypass);
}

static void rig_free(rig_t *r)
{
    r->d->cleanup(r->h);
    for (int c = 0; c < 2; c++) { free(r->in[c]); free(r->out[c]); }
    free(r->bypass);
}

/* feed `nframes` samples and collect the same number of outputs */
static void rig_run(rig_t *r, const float *l, const float *rr, float *ol, float *orr, long nframes)
{
    long done = 0;
    while (done < nframes) {
        long chunk = nframes - done;
        if (chunk > 4096) chunk = 4096;
        memcpy(r->in[0], l + done, (size_t)chunk * sizeof(float));
        memcpy(r->in[1], rr + done, (size_t)chunk * sizeof(float));
        r->d->run(r->h, (unsigned long)chunk);
        memcpy(ol + done, r->out[0], (size_t)chunk * sizeof(float));
        memcpy(orr + done, r->out[1], (size_t)chunk * sizeof(float));
        done += chunk;
    }
}

/* ---- tests ---- */

static int probe(const char *so, float fs)
{
    const LADSPA_Descriptor *d = NULL;
    LADSPA_Handle tmp = load(so, fs, &d);
    if (!tmp) return 1;
    d->cleanup(tmp);

    const double freqs[] = { 20, 50, 100, 200, 400, 800, 1000, 2000, 4000, 8000, 16000, 20000 };
    const int nf = (int)(sizeof freqs / sizeof freqs[0]);
    const long n = 48000;
    float *inl = calloc((size_t)n, sizeof(float));
    float *inr = calloc((size_t)n, sizeof(float));
    float *outl = calloc((size_t)n, sizeof(float));
    float *outr = calloc((size_t)n, sizeof(float));

    printf("freq_hz\tin_dbfs\tout_dbfs\tgain_db\n");
    for (int i = 0; i < nf; i++) {
        rig_t r;
        rig_init(&r, d, fs, 4096);
        for (long k = 0; k < n; k++) {
            inl[k] = inr[k] = 0.25f * (float)sin(2.0 * M_PI * freqs[i] * (double)k / fs);
        }
        rig_run(&r, inl, inr, outl, outr, n);
        /* measure over the last 0.25 s to avoid the start-up ramp */
        double acc = 0.0;
        long start = n - 12000;
        for (long k = start; k < n; k++) acc += (double)outl[k] * outl[k];
        double rms = sqrt(acc / 12000.0);
        double in_rms = 0.25 / sqrt(2.0);
        printf("%.0f\t%.2f\t%.2f\t%.2f\n", freqs[i], 20 * log10(in_rms),
               20 * log10(rms + 1e-12), 20 * log10((rms + 1e-12) / in_rms));
        rig_free(&r);
    }
    free(inl); free(inr); free(outl); free(outr);
    return 0;
}

static int noise_test(const char *so, float fs, double seconds)
{
    const LADSPA_Descriptor *d = NULL;
    LADSPA_Handle tmp = load(so, fs, &d);
    if (!tmp) return 1;
    d->cleanup(tmp);

    long n = (long)(seconds * fs);
    rig_t r;
    rig_init(&r, d, fs, 4096);
    float *in = malloc((size_t)n * sizeof(float));
    float *in2 = malloc((size_t)n * sizeof(float));
    float *ol = malloc((size_t)n * sizeof(float));
    float *orr = malloc((size_t)n * sizeof(float));
    unsigned seed = 12345;
    for (long i = 0; i < n; i++) {
        seed = seed * 1103515245u + 12345u;
        float w = ((float)((seed >> 16) & 0x7fff) / 16384.f) - 1.f;
        in[i] = in2[i] = w * 1.2f; /* deliberately above full scale */
    }
    clock_t t0 = clock();
    rig_run(&r, in, in2, ol, orr, n);
    clock_t t1 = clock();

    float peak = 0.f; int bad = 0; double rms = 0.0;
    for (long i = 0; i < n; i++) {
        for (int c = 0; c < 2; c++) {
            float v = c ? orr[i] : ol[i];
            if (!isfinite(v)) bad++;
            if (fabsf(v) > peak) peak = fabsf(v);
            rms += (double)v * v;
        }
    }
    rms = sqrt(rms / (double)(n * 2));
    double wall = (double)(t1 - t0) / CLOCKS_PER_SEC;
    printf("noise: %.1fs of signal, peak=%.4f (%.2f dBFS), rms=%.2f dBFS, "
           "nonfinite=%d, cpu=%.1f%% of realtime\n",
           seconds, peak, 20 * log10(peak + 1e-12), 20 * log10(rms + 1e-12), bad,
           100.0 * wall / seconds);
    int rc = (bad == 0 && peak <= 1.0001f) ? 0 : 1;
    rig_free(&r);
    free(in); free(in2); free(ol); free(orr);
    return rc;
}

/* Microphone chain: with the config file enabling it, feed quiet room noise and
 * then speech-level tone and report what the gate and compressor did. */
static int mic_test(const char *so, float fs)
{
    const LADSPA_Descriptor *d = NULL;
    LADSPA_Handle tmp = load(so, fs, &d);
    if (!tmp) return 1;
    d->cleanup(tmp);

    const long n_quiet = (long)(2.0 * fs), n_loud = (long)(0.5 * fs);
    rig_t r;
    rig_init(&r, d, fs, 4096);
    float *in = malloc((size_t)(n_quiet + n_loud) * sizeof(float));
    float *ol = malloc((size_t)(n_quiet + n_loud) * sizeof(float));
    float *orr = malloc((size_t)(n_quiet + n_loud) * sizeof(float));
    for (long i = 0; i < n_quiet; i++)
        in[i] = 0.0003f * sinf(2.f * (float)M_PI * 200.f * (float)i / fs);   /* -70 dBFS room */
    for (long i = 0; i < n_loud; i++)
        in[n_quiet + i] = 0.2f * sinf(2.f * (float)M_PI * 500.f * (float)i / fs); /* speech level */
    rig_run(&r, in, in, ol, orr, n_quiet + n_loud);

    float quiet_peak = 0.f, loud_peak = 0.f;
    for (long i = n_quiet / 2; i < n_quiet; i++) if (fabsf(ol[i]) > quiet_peak) quiet_peak = fabsf(ol[i]);
    for (long i = n_quiet + n_loud / 2; i < n_quiet + n_loud; i++)
        if (fabsf(ol[i]) > loud_peak) loud_peak = fabsf(ol[i]);

    float quiet_db = 20.f * log10f(quiet_peak + 1e-12f);
    printf("mic: quiet residual %.1f dBFS, speech peak %.3f (input 0.200)\n", quiet_db, loud_peak);
    int ok = quiet_db < -80.f && fabsf(loud_peak - 0.2f) < 0.05f;
    printf("%s\n", ok ? "PASS: gate closes on room noise and opens on speech"
                      : "FAIL: gate depth or transparency is wrong");
    rig_free(&r);
    free(in); free(ol); free(orr);
    return ok ? 0 : 1;
}

static int render(const char *so, float fs, const char *inpath, const char *outpath)
{
    const LADSPA_Descriptor *d = NULL;
    LADSPA_Handle tmp = load(so, fs, &d);
    if (!tmp) return 1;
    d->cleanup(tmp);

    audio_t a;
    if (wav_read(inpath, &a) != 0) { fprintf(stderr, "cannot read %s\n", inpath); return 1; }
    int ch = a.channels;
    float *l = malloc((size_t)a.frames * sizeof(float));
    float *rr = malloc((size_t)a.frames * sizeof(float));
    for (long i = 0; i < a.frames; i++) {
        l[i] = a.data[i * ch];
        rr[i] = ch > 1 ? a.data[i * ch + 1] : a.data[i * ch];
    }
    rig_t r;
    rig_init(&r, d, (float)a.rate, 4096);
    float *ol = malloc((size_t)a.frames * sizeof(float));
    float *orr = malloc((size_t)a.frames * sizeof(float));
    rig_run(&r, l, rr, ol, orr, a.frames);

    audio_t b = { 0 };
    b.channels = 2;
    b.frames = a.frames;
    b.rate = a.rate;
    b.data = malloc((size_t)a.frames * 2 * sizeof(float));
    for (long i = 0; i < a.frames; i++) { b.data[i * 2] = ol[i]; b.data[i * 2 + 1] = orr[i]; }
    wav_write(outpath, &b);
    printf("rendered %ld frames -> %s\n", a.frames, outpath);
    rig_free(&r);
    free(l); free(rr); free(ol); free(orr); free(b.data); free(a.data);
    return 0;
}

static int selftest(const char *so, float fs)
{
    const LADSPA_Descriptor *d = NULL;
    LADSPA_Handle h = load(so, fs, &d);
    if (!h) return 1;
    rig_t r;
    rig_init(&r, d, fs, 512);
    float in[512], out[512];
    for (int i = 0; i < 512; i++) in[i] = 0.1f * (float)sin(0.05 * i);
    rig_run(&r, in, in, out, out, 512);
    int ok = 1;
    for (int i = 0; i < 512; i++)
        if (!isfinite(out[i])) ok = 0;
    printf("selftest: label=%s ports=%lu finite=%s\n", d->Label, d->PortCount, ok ? "yes" : "no");
    rig_free(&r);
    return ok ? 0 : 1;
}

int main(int argc, char **argv)
{
    const char *so = "./nahimic_ladspa.so";
    float fs = 48000.f;
    const char *inpath = NULL, *outpath = NULL;
    int do_probe = 0, do_noise = 0, do_selftest = 0, do_mic = 0;
    double seconds = 10.0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--so") && i + 1 < argc) so = argv[++i];
        else if (!strcmp(argv[i], "--fs") && i + 1 < argc) fs = (float)atof(argv[++i]);
        else if (!strcmp(argv[i], "--in") && i + 1 < argc) inpath = argv[++i];
        else if (!strcmp(argv[i], "--out") && i + 1 < argc) outpath = argv[++i];
        else if (!strcmp(argv[i], "--probe")) do_probe = 1;
        else if (!strcmp(argv[i], "--selftest")) do_selftest = 1;
        else if (!strcmp(argv[i], "--mic")) do_mic = 1;
        else if (!strcmp(argv[i], "--label") && i + 1 < argc) g_label = strtoul(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--device")) {
            char hwid[64] = "";
            const nh_profile_t *p = nh_device_select(hwid, sizeof hwid);
            printf("resolved: %s\n", hwid);
            if (p) printf("profile : %s  form factor %s  fir %d taps\n",
                          p->hwid, p->form_factor, p->fir_taps);
            else printf("profile : none\n");
            return p ? 0 : 1;
        }
        else if (!strcmp(argv[i], "--noise") && i + 1 < argc) { do_noise = 1; seconds = atof(argv[++i]); }
        else if (!strcmp(argv[i], "--help")) {
            printf("usage: %s [--so FILE] [--fs N] [--probe] [--noise SEC] [--in f.wav --out g.wav]\n", argv[0]);
            return 0;
        }
    }

    if (do_mic) return mic_test(so, fs);
    if (do_selftest) return selftest(so, fs);
    if (do_probe) return probe(so, fs);
    if (do_noise) return noise_test(so, fs, seconds);
    if (inpath && outpath) return render(so, fs, inpath, outpath);
    fprintf(stderr, "nothing to do, see --help\n");
    return 2;
}
