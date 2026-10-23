/* nahimic-tui: terminal control panel for the Nahimic Linux filter.
 *
 * Talks to the LADSPA plugin through /dev/shm/nahimic-linux-ctl (see ctl.h).
 * No graphics, no dependencies: ANSI escapes plus termios raw mode.
 *
 *   q quit   s save   1-4 mode   space toggle   <-/-> adjust   p preset
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/select.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include <stdarg.h>

#include "ctl.h"
#include "ini.h"
#include "profiles.h"

static struct termios g_saved_term;
static volatile sig_atomic_t g_quit;

static void on_signal(int sig) { (void)sig; g_quit = 1; }

static void term_raw(void)
{
    struct termios t;
    tcgetattr(STDIN_FILENO, &g_saved_term);
    t = g_saved_term;
    t.c_lflag &= (tcflag_t)~(ICANON | ECHO);
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &t);
    printf("\033[?25l\033[2J");
    fflush(stdout);
}

static void term_restore(void)
{
    printf("\033[?25h\033[0m\033[2J\033[H");
    fflush(stdout);
    tcsetattr(STDIN_FILENO, TCSANOW, &g_saved_term);
}

/* ------------------------------------------------------------------ state */

enum {
    ROW_BASS = 0,
    ROW_TREBLE,
    ROW_VOICE,
    ROW_PRESET,
    ROW_DRC,
    ROW_PROTECT,
    ROW_LIMITER,
    ROW_COMP,
    ROW_SPATIAL,
    ROW_WIDEN,
    ROW_VBOOST,
    ROW_PEQ,
    ROW_INGAIN,
    ROW_OUTGAIN,
    ROW_MUTE,
    ROW_COUNT
};

static const char *row_label[ROW_COUNT] = {
    "Bass boost", "Treble boost", "Voice boost", "Equalizer",
    "Volume stabilizer", "Speaker protection", "Limiter", "Multiband comp",
    "Virtual surround", "Stereo widening", "Volume boost", "Parametric EQ",
    "Input gain", "Output gain", "Mute"
};

#define TUI_PAGE_RENDER 0
#define TUI_PAGE_MIC 1
#define TUI_PAGE_EQ 2
#define TUI_PAGE_PEQ 3
#define TUI_PAGE_COUNT 4

/* indexed by the filter type value used in the control block */
static const char *peq_type_name[10] = { "?", "lpf", "hpf", "bpfs", "bpf",
                                         "notch", "apf", "peak", "lowshelf", "highshelf" };
static const int peq_type_min = 1, peq_type_max = 9;

enum {
    MROW_ENABLE = 0,
    MROW_NR,
    MROW_GATE,
    MROW_GATE_AUTO,
    MROW_THR,
    MROW_DEPTH,
    MROW_EQ,
    MROW_COMP,
    MROW_MUTE,
    MROW_COUNT
};

static const char *mic_row_label[MROW_COUNT] = {
    "Microphone chain", "Noise reduction", "Noise gate", "Gate threshold", "Threshold (dB)",
    "Gate depth (dB)", "Capture EQ", "Compressor", "Mute"
};

typedef struct {
    nh_ctl_t *ctl;
    int fd;
    nh_mic_ctl_t *mic;
    int mic_fd;
    int page;
    int mrow;
    int prow;
    int pfield;
    int eqband;
    float eq_shown[NH_MAX_BANDS];   /* what the faders currently display */
    int row;
    nh_ini_t ini;
    const char *cfg_path;
    float sink_volume;
    time_t last_volume_poll;
    int mic_is_default;
    char prev_source[256];
    time_t last_input_poll;
    char status[128];
    time_t status_until;
} app_t;

static void eq_current(app_t *a, float *dst);
static void eq_adjust(app_t *a, int dir);
static void peq_adjust(app_t *a, int dir);
static void mic_adjust(app_t *a, int dir);
static void mic_toggle(app_t *a);
static void adjust(app_t *a, int dir);
static void toggle(app_t *a);
static void cycle_preset(app_t *a, int dir);

static void set_status(app_t *a, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(a->status, sizeof a->status, fmt, ap);
    va_end(ap);
    a->status_until = time(NULL) + 3;
}

/* ------------------------------------------------------------ shm access */

static int ctl_attach(app_t *a)
{
    int fd = open(nh_ctl_path(), O_RDWR | O_CREAT, 0666);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0) { close(fd); return -1; }
    if ((size_t)st.st_size < sizeof(nh_ctl_t)) {
        if (ftruncate(fd, (off_t)sizeof(nh_ctl_t)) != 0) { close(fd); return -1; }
    }
    void *p = mmap(NULL, sizeof(nh_ctl_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) { close(fd); return -1; }
    a->ctl = p;
    a->fd = fd;

    if (a->ctl->magic != NH_CTL_MAGIC) {
        nh_ctl_defaults(a->ctl);
    } else {
        /* keep whatever state exists, we are taking ownership now */
    }
    if (a->ctl->num_modes == 0) {
        a->ctl->num_modes = NAHIMIC_NUM_MODES;
        for (int m = 0; m < NAHIMIC_NUM_MODES; m++)
            snprintf(a->ctl->mode_name[m], NH_NAME_LEN, "%s", nahimic_mode_names[m]);
    }
    if (a->ctl->num_presets == 0) {
        a->ctl->num_presets = NAHIMIC_NUM_PRESETS;
        for (int i = 0; i < NAHIMIC_NUM_PRESETS; i++) {
            snprintf(a->ctl->preset_name[i], NH_NAME_LEN, "%s", nahimic_presets[i].name);
            a->ctl->preset_mode[i] = -1;
            for (int m = 0; m < NAHIMIC_NUM_MODES; m++)
                if (!strcmp(nahimic_presets[i].mode, nahimic_mode_names[m]))
                    a->ctl->preset_mode[i] = m;
            for (int b = 0; b < NAHIMIC_NUM_EQ_BANDS; b++)
                a->ctl->preset_gain[i][b] = nahimic_presets[i].gain_db[b];
        }
    }
    a->ctl->tui_attached = 1;
    return 0;
}

static int mic_attach(app_t *a)
{
    int fd = open(nh_mic_ctl_path(), O_RDWR | O_CREAT, 0666);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0) { close(fd); return -1; }
    if ((size_t)st.st_size < sizeof(nh_mic_ctl_t)) {
        if (ftruncate(fd, (off_t)sizeof(nh_mic_ctl_t)) != 0) { close(fd); return -1; }
    }
    void *p = mmap(NULL, sizeof(nh_mic_ctl_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) { close(fd); return -1; }
    a->mic = p;
    a->mic_fd = fd;
    if (a->mic->magic != NH_MIC_MAGIC) nh_mic_ctl_defaults(a->mic);
    a->mic->tui_attached = 1;
    return 0;
}

static void load_ini_into_ctl(app_t *a)
{
    nh_ctl_t *c = a->ctl;
    nh_ini_init(&a->ini);
    a->cfg_path = nh_config_path();
    nh_ini_load(&a->ini, a->cfg_path);

    static const char *keys[NH_SW_COUNT] = { "bypass", "mute", "bass", "treble",
                                             "voice", "eq", "drc", "protect", "limiter",
                                             "comp", "spatial", "widen", "vboost", "peq" };
    c->mode = nh_ini_get_int(&a->ini, "mode", c->mode);
    c->spatial_angle = nh_ini_get_float(&a->ini, "spatial_angle", c->spatial_angle);
    c->widen_width = nh_ini_get_float(&a->ini, "widen_width", c->widen_width);
    for (int i = 0; i < NH_MAX_BANDS; i++) {
        char key[16];
        snprintf(key, sizeof key, "peq%d", i + 1);
        const char *spec = nh_ini_get(&a->ini, key, NULL);
        if (!spec || !*spec) continue;
        char type[24] = "";
        float f = 1000.f, g = 0.f, q = 1.f;
        if (sscanf(spec, "%23[^,],%f,%f,%f", type, &f, &g, &q) < 3) continue;
        int t = 7;
        for (int k = 1; k <= 9; k++) if (!strcmp(type, peq_type_name[k])) t = k;
        c->peq_on[i] = 1;
        c->peq_type[i] = t;
        c->peq_freq[i] = f;
        c->peq_gain[i] = g;
        c->peq_q[i] = q;
    }
    c->vboost_db = nh_ini_get_float(&a->ini, "vboost_db", c->vboost_db);
    c->comp_bands = nh_ini_get_int(&a->ini, "comp_bands", c->comp_bands);
    for (int i = 0; i < NH_SW_COUNT; i++) {
        static const int def_sw[NH_SW_COUNT] = { 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0 };
        c->sw[i] = nh_ini_get_int(&a->ini, keys[i], def_sw[i]);
    }
    c->eq_preset = nh_ini_get_int(&a->ini, "eq_preset", c->eq_preset);
    c->bass_gain_db = nh_ini_get_float(&a->ini, "bass_gain_db", 0.f);
    c->treble_gain_db = nh_ini_get_float(&a->ini, "treble_gain_db", 0.f);
    c->voice_gain_db = nh_ini_get_float(&a->ini, "voice_gain_db", 0.f);
    c->in_gain_db = nh_ini_get_float(&a->ini, "in_gain_db", c->in_gain_db);
    c->out_gain_db = nh_ini_get_float(&a->ini, "out_gain_db", c->out_gain_db);
    for (int i = 0; i < NH_MAX_BANDS; i++) {
        char key[32];
        snprintf(key, sizeof key, "eq_band%d", i);
        c->eq_custom[i] = nh_ini_get_float(&a->ini, key, c->eq_custom[i]);
    }
}

static void save_ini(app_t *a)
{
    nh_ctl_t *c = a->ctl;
    static const char *keys[NH_SW_COUNT] = { "bypass", "mute", "bass", "treble",
                                             "voice", "eq", "drc", "protect", "limiter",
                                             "comp", "spatial", "widen", "vboost", "peq" };
    nh_ini_set_int(&a->ini, "mode", c->mode);
    nh_ini_set_float(&a->ini, "spatial_angle", c->spatial_angle);
    nh_ini_set_float(&a->ini, "widen_width", c->widen_width);
    for (int i = 0; i < NH_MAX_BANDS; i++) {
        char key[16];
        snprintf(key, sizeof key, "peq%d", i + 1);
        if (!c->peq_on[i]) { nh_ini_set(&a->ini, key, ""); continue; }
        char buf[96];
        int t = c->peq_type[i];
        if (t < 1 || t > 9) t = 7;
        snprintf(buf, sizeof buf, "%s,%.0f,%.1f,%.2f", peq_type_name[t],
                 c->peq_freq[i], c->peq_gain[i], c->peq_q[i]);
        nh_ini_set(&a->ini, key, buf);
    }
    nh_ini_set_float(&a->ini, "vboost_db", c->vboost_db);
    nh_ini_set_int(&a->ini, "comp_bands", c->comp_bands);
    for (int i = 0; i < NH_SW_COUNT; i++) nh_ini_set_int(&a->ini, keys[i], c->sw[i]);
    nh_ini_set_int(&a->ini, "eq_preset", c->eq_preset);
    nh_ini_set_float(&a->ini, "bass_gain_db", c->bass_gain_db);
    nh_ini_set_float(&a->ini, "treble_gain_db", c->treble_gain_db);
    nh_ini_set_float(&a->ini, "voice_gain_db", c->voice_gain_db);
    nh_ini_set_float(&a->ini, "in_gain_db", c->in_gain_db);
    nh_ini_set_float(&a->ini, "out_gain_db", c->out_gain_db);
    for (int i = 0; i < NH_MAX_BANDS; i++) {
        char key[32];
        snprintf(key, sizeof key, "eq_band%d", i);
        nh_ini_set_float(&a->ini, key, c->eq_custom[i]);
    }
    if (nh_ini_save(&a->ini, a->cfg_path, "nahimic-linux settings") == 0)
        set_status(a, "saved to %s", a->cfg_path);
    else
        set_status(a, "save failed: %s", strerror(errno));
}

/* --------------------------------------------------------------- drawing */

static void bar(char *dst, size_t cap, float lin)
{
    float db = lin > 1e-6f ? 20.f * log10f(lin) : -60.f;
    if (db < -60.f) db = -60.f;
    if (db > 0.f) db = 0.f;
    int n = (int)((db + 60.f) / 60.f * 20.f);
    if (n < 0) n = 0;
    if (n > 20) n = 20;
    int i = 0;
    for (; i < n && i < (int)cap - 1; i++) dst[i] = '#';
    for (; i < 20 && i < (int)cap - 1; i++) dst[i] = '.';
    dst[i] = 0;
}

static const char *mode_name(nh_ctl_t *c, int mode)
{
    if (mode >= 0 && mode < c->num_modes && c->mode_name[mode][0])
        return c->mode_name[mode];
    return "?";
}

static void draw(app_t *a)
{
    nh_ctl_t *c = a->ctl;
    char buf[4096];
    int o = 0;

    o += snprintf(buf + o, sizeof buf - o, "\033[H\033[J");
    o += snprintf(buf + o, sizeof buf - o,
                  "\033[1m Nahimic Linux\033[0m   %s   CPU %4.1f%%   %s   [%s]\n",
                  c->device, c->cpu_load * 100.f,
                  c->alive ? "plugin: active" : "plugin: not connected",
                  a->page == TUI_PAGE_MIC ? "mic" : "render");
    o += snprintf(buf + o, sizeof buf - o, "\033[2m%s\033[0m\n\n",
                  "reimplements the APO4 device chain: FIR + EQ + DRC + protection + limiter");

    if (a->page == TUI_PAGE_RENDER) {
    o += snprintf(buf + o, sizeof buf - o, " Mode   ");
    for (int m = 0; m < c->num_modes && m < NH_MAX_MODES; m++) {
        if (m == c->mode)
            o += snprintf(buf + o, sizeof buf - o, "\033[7m %d %s \033[0m ", m + 1, mode_name(c, m));
        else
            o += snprintf(buf + o, sizeof buf - o, " %d %s  ", m + 1, mode_name(c, m));
    }
    o += snprintf(buf + o, sizeof buf - o, "\n\n");

    /* switches and gains */
    for (int r = 0; r < ROW_COUNT; r++) {
        const char *sel = (r == a->row) ? "\033[7m" : "";
        const char *selend = (r == a->row) ? "\033[0m" : "";
        char value[64] = "";

        switch (r) {
        case ROW_BASS:
            snprintf(value, sizeof value, "%+5.1f dB%s", c->bass_gain_db, c->sw[NH_SW_BASS] ? "" : "  (off)");
            break;
        case ROW_TREBLE:
            snprintf(value, sizeof value, "%+5.1f dB%s", c->treble_gain_db, c->sw[NH_SW_TREBLE] ? "" : "  (off)");
            break;
        case ROW_VOICE:
            snprintf(value, sizeof value, "%+5.1f dB%s", c->voice_gain_db, c->sw[NH_SW_VOICE] ? "" : "  (off)");
            break;
        case ROW_PRESET:
            if (c->eq_preset >= 0 && c->eq_preset < c->num_presets)
                snprintf(value, sizeof value, "%s  [%s]", c->preset_name[c->eq_preset],
                         c->sw[NH_SW_EQ] ? "on" : "off");
            else
                snprintf(value, sizeof value, "Custom  [%s]", c->sw[NH_SW_EQ] ? "on" : "off");
            break;
        case ROW_DRC:
            snprintf(value, sizeof value, "%s", c->sw[NH_SW_DRC] ? "on" : "off");
            break;
        case ROW_PROTECT:
            snprintf(value, sizeof value, "%s", c->sw[NH_SW_PROTECT] ? "on" : "off");
            break;
        case ROW_LIMITER:
            snprintf(value, sizeof value, "%s", c->sw[NH_SW_LIMITER] ? "on" : "off");
            break;
        case ROW_COMP:
            snprintf(value, sizeof value, "%s (%d bands)", c->sw[NH_SW_COMP] ? "on" : "off",
                     c->comp_bands);
            break;
        case ROW_SPATIAL:
            snprintf(value, sizeof value, "%s  speakers at +-%.0f deg",
                     c->sw[NH_SW_SPATIAL] ? "on" : "off", c->spatial_angle);
            break;
        case ROW_WIDEN:
            snprintf(value, sizeof value, "%s  width %.2f", c->sw[NH_SW_WIDEN] ? "on" : "off",
                     c->widen_width);
            break;
        case ROW_VBOOST:
            snprintf(value, sizeof value, "%s  %+.1f dB", c->sw[NH_SW_VBOOST] ? "on" : "off",
                     c->vboost_db);
            break;
        case ROW_PEQ:
            snprintf(value, sizeof value, "%s  (edit peq1..peq10 in the config file)",
                     c->sw[NH_SW_PEQ] ? "on" : "off");
            break;
        case ROW_INGAIN:
            snprintf(value, sizeof value, "%+5.1f dB", c->in_gain_db);
            break;
        case ROW_OUTGAIN:
            snprintf(value, sizeof value, "%+5.1f dB", c->out_gain_db);
            break;
        case ROW_MUTE:
            snprintf(value, sizeof value, "%s", c->sw[NH_SW_MUTE] ? "MUTED" : "not muted");
            break;
        }
        o += snprintf(buf + o, sizeof buf - o, " %s %-20s %s%s\n", sel, row_label[r], value, selend);
    }

    char bl[32], br[32];
    bar(bl, sizeof bl, c->meter_peak_l);
    bar(br, sizeof br, c->meter_peak_r);
    o += snprintf(buf + o, sizeof buf - o, "\n L [%s] %6.1f dB   R [%s] %6.1f dB\n",
                  bl, c->meter_peak_l > 1e-6f ? 20.f * log10f(c->meter_peak_l) : -60.f, br,
                  c->meter_peak_r > 1e-6f ? 20.f * log10f(c->meter_peak_r) : -60.f);
    o += snprintf(buf + o, sizeof buf - o, " gain reduction %6.1f dB    protection %6.1f dB    sink volume %3.0f%%\n",
                  c->meter_gr_db, c->meter_prot_db, a->sink_volume * 100.f);
    }

    if (a->page == TUI_PAGE_EQ) {
        float g[NH_MAX_BANDS];
        eq_current(a, g);
        o += snprintf(buf + o, sizeof buf - o,
                      "\n\033[1m Equalizer\033[0m   %s   %s\n\n",
                      c->sw[NH_SW_EQ] ? "on" : "off",
                      c->eq_preset >= 0 && c->eq_preset < c->num_presets
                          ? c->preset_name[c->eq_preset] : "custom");
        /* nine rows per fader: +12 at the top, -12 at the bottom, 3 dB a row */
        for (int row = 0; row < 9; row++) {
            float level = 12.f - 3.f * (float)row;
            o += snprintf(buf + o, sizeof buf - o, " %+4.0f ", level);
            for (int b = 0; b < NH_MAX_BANDS; b++) {
                const char *bar = (b == a->eqband) ? "\033[7m" : "";
                const char *bare = (b == a->eqband) ? "\033[0m" : "";
                const char *cell = "     ";
                if (fabsf(g[b] - level) <= 1.6f) cell = "  #  ";         /* the knob */
                else if (g[b] > 0.f && level > 0.f && level < g[b]) cell = "  |  ";
                else if (g[b] < 0.f && level < 0.f && level > g[b]) cell = "  |  ";
                o += snprintf(buf + o, sizeof buf - o, "%s%s%s ", bar, cell, bare);
            }
            o += snprintf(buf + o, sizeof buf - o, "\n");
        }
        o += snprintf(buf + o, sizeof buf - o, "  0dB ");
        for (int b = 0; b < NH_MAX_BANDS; b++) {
            char hz[8];
            float f = nahimic_eq_band_hz[b];
            if (f >= 1000.f) snprintf(hz, sizeof hz, "%5.0fk", f / 1000.f);
            else snprintf(hz, sizeof hz, "%5.0f", f);
            o += snprintf(buf + o, sizeof buf - o, " %s%s%s",
                          (b == a->eqband) ? "\033[7m" : "", hz,
                          (b == a->eqband) ? "\033[0m" : "");
        }
        o += snprintf(buf + o, sizeof buf - o, "\n      ");
        for (int b = 0; b < NH_MAX_BANDS; b++) {
            char cell[8];
            snprintf(cell, sizeof cell, "%+5.1f", g[b]);
            o += snprintf(buf + o, sizeof buf - o, " %s%s%s",
                          (b == a->eqband) ? "\033[7m" : "", cell,
                          (b == a->eqband) ? "\033[0m" : "");
        }
        o += snprintf(buf + o, sizeof buf - o,
                      "\n\n\033[2m left/right: band   up/down: gain   p: preset   "
                      "space: eq on/off   tab: next page   s: save   q: quit\033[0m\n");
    }

    if (a->page == TUI_PAGE_PEQ) {
        static const char *field_name[5] = { "type", "frequency", "gain", "Q", "enabled" };
        o += snprintf(buf + o, sizeof buf - o,
                      "\n\033[1m Parametric EQ\033[0m   %s   editing: %s\n",
                      c->sw[NH_SW_PEQ] ? "on" : "off", field_name[a->pfield & 7]);
        const char *hl = "\033[4m", *he = "\033[24m";
        for (int r = 0; r < NH_MAX_BANDS; r++) {
            int ty = c->peq_type[r];
            if (ty < 1 || ty > 9) ty = 7;
            char row[192];
            snprintf(row, sizeof row, "%s%s%2d %s %s%s%s %6.0f Hz %s%+5.1f dB%s %sQ %.2f%s",
                     (r == a->prow) ? "\033[7m" : "",
                     (r == a->prow) ? ">" : " ",
                     r + 1,
                     c->peq_on[r] ? "[x]" : "[ ]",
                     a->pfield == 0 ? hl : "", peq_type_name[ty], a->pfield == 0 ? he : "",
                     c->peq_freq[r],
                     a->pfield == 2 ? hl : "", c->peq_gain[r], a->pfield == 2 ? he : "",
                     a->pfield == 3 ? hl : "", c->peq_q[r], a->pfield == 3 ? he : "");
            o += snprintf(buf + o, sizeof buf - o, " %s%s\n", row,
                          (r == a->prow) ? "\033[0m" : "");
        }
        o += snprintf(buf + o, sizeof buf - o,
                      "\n\033[2m tab: next page   up/down: filter   t: field   left/right: adjust   "
                      "space: enable   s: save   q: quit\033[0m\n");
    }

    if (a->page == TUI_PAGE_MIC && a->mic) {
        nh_mic_ctl_t *mc = a->mic;
        o += snprintf(buf + o, sizeof buf - o, "\n\033[1m Microphone\033[0m\n");
        for (int r = 0; r < MROW_COUNT; r++) {
            const char *sel = (r == a->mrow) ? "\033[7m" : "";
            const char *selend = (r == a->mrow) ? "\033[0m" : "";
            char value[64] = "";
            switch (r) {
            case MROW_ENABLE: snprintf(value, sizeof value, "%s", mc->enabled ? "ON" : "off"); break;
            case MROW_NR:
                snprintf(value, sizeof value, "%s  x%.1f, floor %.0f dB, now %.1f dB",
                         mc->sw[NH_MIC_NR] ? "on" : "off", mc->nr_over,
                         20.f * log10f(mc->nr_floor > 0.f ? mc->nr_floor : 0.0316f),
                         mc->meter_nr_db);
                break;
            case MROW_GATE: snprintf(value, sizeof value, "%s", mc->sw[NH_MIC_GATE] ? "on" : "off"); break;
            case MROW_GATE_AUTO:
                if (mc->gate_auto && mc->floor_db < -1.f)
                    snprintf(value, sizeof value, "automatic (floor %.0f dB)", mc->floor_db);
                else
                    snprintf(value, sizeof value, "%s%s", mc->gate_auto ? "automatic" : "manual",
                             mc->alive ? "" : " (plugin not loaded)");
                break;
            case MROW_THR: snprintf(value, sizeof value, "%+.1f dB", mc->gate_thr_db); break;
            case MROW_DEPTH: snprintf(value, sizeof value, "%.1f dB", mc->gate_depth_db); break;
            case MROW_EQ: snprintf(value, sizeof value, "%s", mc->sw[NH_MIC_EQ] ? "on" : "off"); break;
            case MROW_COMP: snprintf(value, sizeof value, "%s", mc->sw[NH_MIC_COMP] ? "on" : "off"); break;
            case MROW_MUTE: snprintf(value, sizeof value, "%s", mc->sw[NH_MIC_MUTE] ? "MUTED" : "live"); break;
            }
            o += snprintf(buf + o, sizeof buf - o, " %s %-22s %s%s\n", sel, mic_row_label[r], value, selend);
        }
        char mb[32];
        bar(mb, sizeof mb, fmaxf(mc->meter_peak_l, mc->meter_peak_r));
        o += snprintf(buf + o, sizeof buf - o,
                      "\n system input: %s%s\n",
                      a->mic_is_default ? "Nahimic Linux Microphone" : "the built-in microphone",
                      a->mic_is_default ? "" : "   (press i to switch)");
        o += snprintf(buf + o, sizeof buf - o,
                      " in [%s] %.1f dB   gate %+.1f dB   cpu %.1f%%%s\n",
                      mb, mc->meter_peak_l > 1e-6f ? 20.f * log10f(mc->meter_peak_l) : -60.f,
                      mc->meter_gate_db, mc->cpu_load * 100.f,
                      mc->floor_estimating ? "   estimating floor..." : "");
    }

    if (time(NULL) < a->status_until)
        o += snprintf(buf + o, sizeof buf - o, "\n \033[7m %s \033[0m\n", a->status);
    else
        o += snprintf(buf + o, sizeof buf - o, "\n\n");

    if (a->page != TUI_PAGE_PEQ && a->page != TUI_PAGE_EQ)
        o += snprintf(buf + o, sizeof buf - o,
                      a->page == TUI_PAGE_MIC
                      ? "\033[2m tab: next page   i: route the system input here   up/down select   "
                        "space toggle   left/right adjust   s save   q quit\033[0m\n"
                      : "\033[2m 1-4 mode   up/down select   space toggle   left/right adjust   "
                        "p preset   m mute   tab: microphone   s save   q quit\033[0m\n");
    o += snprintf(buf + o, sizeof buf - o, "\033[J");
    fputs(buf, stdout);
    fflush(stdout);
}

/* ------------------------------------------------------------------ input */

static void cycle_preset(app_t *a, int dir)
{
    nh_ctl_t *c = a->ctl;
    int list[NH_MAX_PRESETS + 1];
    int n = 0;
    list[n++] = NH_PRESET_CUSTOM;                 /* custom is always available */
    for (int i = 0; i < c->num_presets && n <= NH_MAX_PRESETS; i++)
        if (c->preset_mode[i] == c->mode) list[n++] = i;

    int pos = 0;
    for (int i = 0; i < n; i++)
        if (list[i] == c->eq_preset) { pos = i; break; }

    pos = (pos + dir + n) % n;
    c->eq_preset = list[pos];

    if (c->eq_preset >= 0 && c->eq_preset < c->num_presets)
        set_status(a, "%s: %s", mode_name(c, c->mode), c->preset_name[c->eq_preset]);
    else
        set_status(a, "%s: custom EQ", mode_name(c, c->mode));
}

static void preset_for_mode(app_t *a)
{
    nh_ctl_t *c = a->ctl;
    if (c->eq_preset >= 0 && c->eq_preset < c->num_presets &&
        c->preset_mode[c->eq_preset] == c->mode)
        return;
    c->eq_preset = NH_PRESET_CUSTOM;
}

/* the ten band gains currently in force: the preset when one is selected,
 * otherwise the custom values */
static void eq_current(app_t *a, float *dst)
{
    nh_ctl_t *c = a->ctl;
    if (c->eq_preset >= 0 && c->eq_preset < c->num_presets) {
        for (int i = 0; i < NH_MAX_BANDS; i++) dst[i] = c->preset_gain[c->eq_preset][i];
    } else {
        for (int i = 0; i < NH_MAX_BANDS; i++) dst[i] = c->eq_custom[i];
    }
}

/* moving a fader drops out of the preset and onto the custom set */
static void eq_enter_custom(app_t *a)
{
    nh_ctl_t *c = a->ctl;
    if (c->eq_preset >= 0) {
        float shown[NH_MAX_BANDS];
        eq_current(a, shown);
        for (int i = 0; i < NH_MAX_BANDS; i++) c->eq_custom[i] = shown[i];
        c->eq_preset = NH_PRESET_CUSTOM;
    }
}

static void eq_adjust(app_t *a, int dir)
{
    nh_ctl_t *c = a->ctl;
    eq_enter_custom(a);
    int b = a->eqband;
    c->eq_custom[b] = fmaxf(-12.f, fminf(12.f, c->eq_custom[b] + dir * 0.5f));
    if (!c->sw[NH_SW_EQ]) c->sw[NH_SW_EQ] = 1;
    set_status(a, "%s band %+.1f dB", nahimic_eq_band_hz[b] >= 1000.f ? "kHz" : "Hz",
               c->eq_custom[b]);
}

static void peq_adjust(app_t *a, int dir)
{
    nh_ctl_t *c = a->ctl;
    int r = a->prow;
    switch (a->pfield) {
    case 0: {   /* type */
        int t = c->peq_type[r] + dir;
        if (t < peq_type_min) t = peq_type_max;
        if (t > peq_type_max) t = peq_type_min;
        c->peq_type[r] = t;
        c->peq_on[r] = 1;
        set_status(a, "filter %d type %s", r + 1, peq_type_name[t]);
    } break;
    case 1: {   /* frequency, a tenth of an octave per step */
        float f = c->peq_freq[r] * powf(2.f, dir * 0.1f);
        if (f < 20.f) f = 20.f;
        if (f > 20000.f) f = 20000.f;
        c->peq_freq[r] = f;
        c->peq_on[r] = 1;
        set_status(a, "filter %d at %.0f Hz", r + 1, f);
    } break;
    case 2:
        c->peq_gain[r] = fmaxf(-24.f, fminf(24.f, c->peq_gain[r] + dir * 0.5f));
        c->peq_on[r] = 1;
        set_status(a, "filter %d gain %+.1f dB", r + 1, c->peq_gain[r]);
        break;
    case 3:
        c->peq_q[r] = fmaxf(0.1f, fminf(10.f, c->peq_q[r] + dir * 0.1f));
        c->peq_on[r] = 1;
        set_status(a, "filter %d Q %.2f", r + 1, c->peq_q[r]);
        break;
    default:
        c->peq_on[r] ^= 1;
        set_status(a, "filter %d %s", r + 1, c->peq_on[r] ? "enabled" : "bypassed");
        break;
    }
}

static void mic_toggle(app_t *a)
{
    nh_mic_ctl_t *m = a->mic;
    if (!m) return;
    switch (a->mrow) {
    case MROW_ENABLE: m->enabled ^= 1; set_status(a, "microphone chain %s", m->enabled ? "on" : "off"); break;
    case MROW_NR: m->sw[NH_MIC_NR] ^= 1; set_status(a, "noise reduction %s", m->sw[NH_MIC_NR] ? "on" : "off"); break;
    case MROW_GATE: m->sw[NH_MIC_GATE] ^= 1; set_status(a, "gate %s", m->sw[NH_MIC_GATE] ? "on" : "off"); break;
    case MROW_GATE_AUTO: m->gate_auto ^= 1; set_status(a, "gate threshold %s", m->gate_auto ? "automatic" : "manual"); break;
    case MROW_EQ: m->sw[NH_MIC_EQ] ^= 1; set_status(a, "capture EQ %s", m->sw[NH_MIC_EQ] ? "on" : "off"); break;
    case MROW_COMP: m->sw[NH_MIC_COMP] ^= 1; set_status(a, "compressor %s", m->sw[NH_MIC_COMP] ? "on" : "off"); break;
    case MROW_MUTE: m->sw[NH_MIC_MUTE] ^= 1; set_status(a, "%s", m->sw[NH_MIC_MUTE] ? "microphone muted" : "microphone live"); break;
    default: break;
    }
}

static void mic_adjust(app_t *a, int dir)
{
    nh_mic_ctl_t *m = a->mic;
    if (!m) return;
    switch (a->mrow) {
    case MROW_NR:
        m->nr_over = fmaxf(1.0f, fminf(3.0f, m->nr_over + dir * 0.1f));
        set_status(a, "noise reduction strength x%.1f", m->nr_over);
        break;
    case MROW_THR:
        m->gate_thr_db = fmaxf(-80.f, fminf(-10.f, m->gate_thr_db + dir * 1.5f));
        m->gate_auto = 0;
        set_status(a, "gate threshold %.1f dB (manual)", m->gate_thr_db);
        break;
    case MROW_DEPTH:
        m->gate_depth_db = fmaxf(0.f, fminf(60.f, m->gate_depth_db + dir * 2.f));
        set_status(a, "gate depth %.1f dB", m->gate_depth_db);
        break;
    default:
        mic_toggle(a);
        break;
    }
}

static void adjust(app_t *a, int dir)
{
    nh_ctl_t *c = a->ctl;
    float step = 0.5f;
    switch (a->row) {
    case ROW_BASS:
        c->bass_gain_db = fmaxf(-12.f, fminf(12.f, c->bass_gain_db + dir * step));
        if (c->bass_gain_db != 0.f) c->sw[NH_SW_BASS] = 1;
        set_status(a, "bass offset %+.1f dB", c->bass_gain_db);
        break;
    case ROW_TREBLE:
        c->treble_gain_db = fmaxf(-12.f, fminf(12.f, c->treble_gain_db + dir * step));
        if (c->treble_gain_db != 0.f) c->sw[NH_SW_TREBLE] = 1;
        set_status(a, "treble offset %+.1f dB", c->treble_gain_db);
        break;
    case ROW_VOICE:
        c->voice_gain_db = fmaxf(-12.f, fminf(12.f, c->voice_gain_db + dir * step));
        if (c->voice_gain_db != 0.f) c->sw[NH_SW_VOICE] = 1;
        set_status(a, "voice offset %+.1f dB", c->voice_gain_db);
        break;
    case ROW_PRESET:
        cycle_preset(a, dir);
        break;
    case ROW_INGAIN:
        c->in_gain_db = fmaxf(-24.f, fminf(12.f, c->in_gain_db + dir * step));
        set_status(a, "input gain %+.1f dB", c->in_gain_db);
        break;
    case ROW_OUTGAIN:
        c->out_gain_db = fmaxf(-24.f, fminf(12.f, c->out_gain_db + dir * step));
        set_status(a, "output gain %+.1f dB", c->out_gain_db);
        break;
    case ROW_WIDEN:
        c->widen_width = fmaxf(0.f, fminf(1.f, c->widen_width + dir * 0.05f));
        set_status(a, "widening width %.2f", c->widen_width);
        break;
    case ROW_VBOOST:
        c->vboost_db = fmaxf(0.f, fminf(12.f, c->vboost_db + dir * 0.5f));
        set_status(a, "volume boost %+.1f dB", c->vboost_db);
        break;
    case ROW_SPATIAL:
        c->spatial_angle = fmaxf(10.f, fminf(60.f, c->spatial_angle + dir * 5.f));
        set_status(a, "virtual speakers at +-%.0f degrees", c->spatial_angle);
        break;
    case ROW_COMP:
        c->comp_bands = c->comp_bands + dir;
        if (c->comp_bands < 2) c->comp_bands = 2;
        if (c->comp_bands > 5) c->comp_bands = 5;
        set_status(a, "compressor bands %d", c->comp_bands);
        break;
    default:
        break;
    }
}

static void toggle(app_t *a)
{
    nh_ctl_t *c = a->ctl;
    switch (a->row) {
    case ROW_BASS: c->sw[NH_SW_BASS] ^= 1; set_status(a, "bass %s", c->sw[NH_SW_BASS] ? "on" : "off"); break;
    case ROW_TREBLE: c->sw[NH_SW_TREBLE] ^= 1; set_status(a, "treble %s", c->sw[NH_SW_TREBLE] ? "on" : "off"); break;
    case ROW_VOICE: c->sw[NH_SW_VOICE] ^= 1; set_status(a, "voice %s", c->sw[NH_SW_VOICE] ? "on" : "off"); break;
    case ROW_PRESET: c->sw[NH_SW_EQ] ^= 1; set_status(a, "equalizer %s", c->sw[NH_SW_EQ] ? "on" : "off"); break;
    case ROW_DRC: c->sw[NH_SW_DRC] ^= 1; set_status(a, "volume stabilizer %s", c->sw[NH_SW_DRC] ? "on" : "off"); break;
    case ROW_PROTECT: c->sw[NH_SW_PROTECT] ^= 1; set_status(a, "protection %s", c->sw[NH_SW_PROTECT] ? "on" : "off"); break;
    case ROW_LIMITER: c->sw[NH_SW_LIMITER] ^= 1; set_status(a, "limiter %s", c->sw[NH_SW_LIMITER] ? "on" : "off"); break;
    case ROW_COMP: c->sw[NH_SW_COMP] ^= 1; set_status(a, "multiband compressor %s", c->sw[NH_SW_COMP] ? "on" : "off"); break;
    case ROW_WIDEN: c->sw[NH_SW_WIDEN] ^= 1; set_status(a, "stereo widening %s", c->sw[NH_SW_WIDEN] ? "on" : "off"); break;
    case ROW_VBOOST: c->sw[NH_SW_VBOOST] ^= 1; set_status(a, "volume boost %s", c->sw[NH_SW_VBOOST] ? "on" : "off"); break;
    case ROW_PEQ: c->sw[NH_SW_PEQ] ^= 1; set_status(a, "parametric EQ %s", c->sw[NH_SW_PEQ] ? "on" : "off"); break;
    case ROW_SPATIAL:
        c->sw[NH_SW_SPATIAL] ^= 1;
        set_status(a, "virtual surround %s", c->sw[NH_SW_SPATIAL] ? "on, use headphones" : "off");
        break;
    case ROW_MUTE: c->sw[NH_SW_MUTE] ^= 1; set_status(a, "%s", c->sw[NH_SW_MUTE] ? "muted" : "unmuted"); break;
    default: break;
    }
}


/* ------------------------------------------------- system microphone switch */

/* pactl names sources, so the previous input can be remembered across sessions;
 * wpctl only accepts numeric ids that change on every restart. */
#define MIC_NODE_NAME "effect_output.nahimic_mic"

static int pactl_default_source(char *out, size_t len)
{
    if (out && len) out[0] = 0;
    FILE *p = popen("pactl get-default-source 2>/dev/null", "r");
    if (!p) return -1;
    char line[256];
    int ok = -1;
    if (fgets(line, sizeof line, p)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] && out) { snprintf(out, len, "%s", line); ok = 0; }
    }
    pclose(p);
    return ok;
}

static void pactl_set_default_source(const char *name)
{
    if (!name || !*name) return;
    char cmd[320];
    snprintf(cmd, sizeof cmd, "pactl set-default-source '%s' 2>/dev/null", name);
    system(cmd);
}

/* first real capture device: skips monitors and the filter itself */
static int first_real_source(char *out, size_t len)
{
    if (out && len) out[0] = 0;
    FILE *p = popen("pactl list short sources 2>/dev/null", "r");
    if (!p) return -1;
    char line[512];
    int ok = -1;
    while (fgets(line, sizeof line, p)) {
        char *field = strchr(line, '\t');
        if (!field) continue;
        field++;
        char *name = field;
        char *end = strchr(name, '\t');
        if (!end) continue;
        *end = 0;
        if (strstr(name, ".monitor")) continue;
        if (strstr(name, MIC_NODE_NAME)) continue;
        if (out) { snprintf(out, len, "%s", name); ok = 0; }
        break;
    }
    pclose(p);
    return ok;
}

static void toggle_system_input(app_t *a)
{
    char current[256];
    if (pactl_default_source(current, sizeof current) != 0) {
        set_status(a, "cannot read the default input, is pipewire-pulse running?");
        return;
    }

    if (!strcmp(current, MIC_NODE_NAME)) {
        char back[256];
        snprintf(back, sizeof back, "%s", nh_ini_get(&a->ini, "mic_prev_source", ""));
        if (!back[0] && first_real_source(back, sizeof back) != 0) {
            set_status(a, "no other input found, use pactl set-default-source");
            return;
        }
        pactl_set_default_source(back);
        if (!strcmp(back, MIC_NODE_NAME) || !back[0]) {
            set_status(a, "could not switch the system input back");
            return;
        }
        set_status(a, "system input back to %s", back);
    } else {
        snprintf(a->prev_source, sizeof a->prev_source, "%s", current);
        nh_ini_set(&a->ini, "mic_prev_source", current);
        nh_ini_save(&a->ini, a->cfg_path, "nahimic-linux settings");
        pactl_set_default_source(MIC_NODE_NAME);
        set_status(a, "system input is now the Nahimic microphone");
    }
    a->mic_is_default = !strcmp(current, MIC_NODE_NAME) ? 0 : 1;
    a->last_input_poll = time(NULL);
}

static void poll_system_input(app_t *a)
{
    time_t now = time(NULL);
    if (now == a->last_input_poll) return;
    a->last_input_poll = now;
    if (getenv("NAHIMIC_NO_INPUT_POLL")) return;
    char name[256];
    if (pactl_default_source(name, sizeof name) == 0)
        a->mic_is_default = !strcmp(name, MIC_NODE_NAME);
}

/* sink volume feeds the volume dependent bass enhancement */
static void poll_volume(app_t *a)
{
    time_t now = time(NULL);
    if (now == a->last_volume_poll) return;
    a->last_volume_poll = now;
    if (getenv("NAHIMIC_NO_VOLUME")) return;
    FILE *p = popen("wpctl get-volume @DEFAULT_AUDIO_SINK@ 2>/dev/null", "r");
    if (!p) return;
    char line[128];
    if (fgets(line, sizeof line, p)) {
        float v = 0.f;
        if (sscanf(line, "Volume: %f", &v) == 1 && v >= 0.f && v <= 1.5f)
            a->sink_volume = v;
    }
    pclose(p);
    a->ctl->volume = a->sink_volume;
}

static int read_key(void)
{
    unsigned char c;
    if (read(STDIN_FILENO, &c, 1) != 1) return -1;
    if (c == 0x1b) {
        unsigned char seq[2];
        fd_set fds;
        struct timeval tv = { 0, 50 };
        FD_ZERO(&fds);
        FD_SET(STDIN_FILENO, &fds);
        if (select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) <= 0) return 0x1b;
        if (read(STDIN_FILENO, &seq[0], 1) != 1) return 0x1b;
        if (seq[0] != '[') return 0x1b;
        if (read(STDIN_FILENO, &seq[1], 1) != 1) return 0x1b;
        if (seq[1] == 'A') return 'k';
        if (seq[1] == 'B') return 'j';
        if (seq[1] == 'C') return 'l';
        if (seq[1] == 'D') return 'h';
        return 0x1b;
    }
    return c;
}

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    app_t a;
    memset(&a, 0, sizeof a);
    a.sink_volume = 1.f;

    if (ctl_attach(&a) != 0) {
        fprintf(stderr, "cannot attach to %s: %s\n", NH_CTL_PATH, strerror(errno));
        return 1;
    }
    mic_attach(&a);
    load_ini_into_ctl(&a);
    a.ctl->volume = a.sink_volume;

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    term_raw();

    int dirty = 1;
    while (!g_quit) {
        poll_volume(&a);
        poll_system_input(&a);
        if (dirty) { draw(&a); dirty = 0; }

        fd_set fds;
        struct timeval tv = { 0, 100000 };
        FD_ZERO(&fds);
        FD_SET(STDIN_FILENO, &fds);
        if (select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) <= 0) { dirty = 1; continue; }

        int k = read_key();
        if (k < 0) break;
        switch (k) {
        case 'q': g_quit = 1; break;
        case '\t':
            a.page = (a.page + 1) % TUI_PAGE_COUNT;
            break;
        case 'j':
            if (a.page == TUI_PAGE_MIC) a.mrow = (a.mrow + 1) % MROW_COUNT;
            else if (a.page == TUI_PAGE_EQ) eq_adjust(&a, +1);
            else if (a.page == TUI_PAGE_PEQ) a.prow = (a.prow + 1) % NH_MAX_BANDS;
            else a.row = (a.row + 1) % ROW_COUNT;
            break;
        case 'k':
            if (a.page == TUI_PAGE_MIC) a.mrow = (a.mrow + MROW_COUNT - 1) % MROW_COUNT;
            else if (a.page == TUI_PAGE_EQ) eq_adjust(&a, -1);
            else if (a.page == TUI_PAGE_PEQ) a.prow = (a.prow + NH_MAX_BANDS - 1) % NH_MAX_BANDS;
            else a.row = (a.row + ROW_COUNT - 1) % ROW_COUNT;
            break;
        case 'h':
            if (a.page == TUI_PAGE_MIC) mic_adjust(&a, -1);
            else if (a.page == TUI_PAGE_EQ) a.eqband = (a.eqband + NH_MAX_BANDS - 1) % NH_MAX_BANDS;
            else if (a.page == TUI_PAGE_PEQ) peq_adjust(&a, -1);
            else adjust(&a, -1);
            break;
        case 'l':
            if (a.page == TUI_PAGE_MIC) mic_adjust(&a, +1);
            else if (a.page == TUI_PAGE_EQ) a.eqband = (a.eqband + 1) % NH_MAX_BANDS;
            else if (a.page == TUI_PAGE_PEQ) peq_adjust(&a, +1);
            else adjust(&a, +1);
            break;
        case 't':
            if (a.page == TUI_PAGE_PEQ) {
                a.pfield = (a.pfield + 1) % 5;
                static const char *fn[5] = { "type", "frequency", "gain", "Q", "enabled" };
                set_status(&a, "editing %s", fn[a.pfield]);
            }
            break;
        case ' ': case '\r': case '\n':
            if (a.page == TUI_PAGE_MIC) mic_toggle(&a);
            else if (a.page == TUI_PAGE_PEQ) peq_adjust(&a, 0);
            else if (a.page == TUI_PAGE_EQ) {
                a.ctl->sw[NH_SW_EQ] ^= 1;
                set_status(&a, "equalizer %s", a.ctl->sw[NH_SW_EQ] ? "on" : "off");
            } else toggle(&a);
            break;
        case 'm': a.ctl->sw[NH_SW_MUTE] ^= 1;
                  set_status(&a, "%s", a.ctl->sw[NH_SW_MUTE] ? "muted" : "unmuted"); break;
        case 'p':
            if (a.page == TUI_PAGE_EQ) { cycle_preset(&a, +1); }
            else cycle_preset(&a, +1);
            break;
        case 'P': cycle_preset(&a, -1); break;
        case 's': save_ini(&a); break;
        case '1': case '2': case '3': case '4':
            a.ctl->mode = k - '1';
            preset_for_mode(&a);
            set_status(&a, "mode: %s", mode_name(a.ctl, a.ctl->mode));
            break;
        case 'i':
            toggle_system_input(&a);
            break;
        case 'r':
            nh_ctl_defaults(a.ctl);
            a.ctl->tui_attached = 1;
            load_ini_into_ctl(&a);
            set_status(&a, "reset to defaults");
            break;
        default: break;
        }
        dirty = 1;
    }

    a.ctl->tui_attached = 0;
    if (a.mic) {
        a.mic->tui_attached = 0;
        munmap(a.mic, sizeof(nh_mic_ctl_t));
        close(a.mic_fd);
    }
    term_restore();
    munmap(a.ctl, sizeof(nh_ctl_t));
    close(a.fd);
    nh_ini_free(&a.ini);
    return 0;
}
