/* ctl-dump: print the shared control block once, for debugging without the TUI. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "ctl.h"

int main(void)
{
    int fd = open(nh_ctl_path(), O_RDONLY);
    if (fd < 0) { perror(nh_ctl_path()); return 1; }
    struct stat st;
    if (fstat(fd, &st) != 0 || (size_t)st.st_size < sizeof(nh_ctl_t)) {
        fprintf(stderr, "control block too small\n");
        return 1;
    }
    nh_ctl_t *c = mmap(NULL, sizeof(nh_ctl_t), PROT_READ, MAP_SHARED, fd, 0);
    if (c == MAP_FAILED) { perror("mmap"); return 1; }

    printf("magic          %#x %s\n", c->magic, c->magic == NH_CTL_MAGIC ? "(ok)" : "(bad)");
    printf("plugin alive   %d\n", c->alive);
    printf("tui attached   %d\n", c->tui_attached);
    printf("sample rate    %.0f Hz, hop %d, cpu %.1f%%\n", c->sample_rate, c->hop, c->cpu_load * 100.0);
    printf("device         %s\n", c->device);
    printf("mode           %d (%s)\n", c->mode,
           c->mode >= 0 && c->mode < c->num_modes ? c->mode_name[c->mode] : "?");
    printf("switches       bass=%d treble=%d voice=%d eq=%d drc=%d protect=%d limiter=%d mute=%d bypass=%d\n",
           c->sw[NH_SW_BASS], c->sw[NH_SW_TREBLE], c->sw[NH_SW_VOICE], c->sw[NH_SW_EQ],
           c->sw[NH_SW_DRC], c->sw[NH_SW_PROTECT], c->sw[NH_SW_LIMITER], c->sw[NH_SW_MUTE],
           c->sw[NH_SW_BYPASS]);
    printf("preset         %d (%s)\n", c->eq_preset,
           c->eq_preset >= 0 && c->eq_preset < c->num_presets ? c->preset_name[c->eq_preset] : "custom");
    printf("gains          bass %+.1f  treble %+.1f  voice %+.1f  in %+.1f  out %+.1f dB\n",
           c->bass_gain_db, c->treble_gain_db, c->voice_gain_db, c->in_gain_db, c->out_gain_db);
    printf("meters         peak L %.4f  R %.4f   rms L %.4f  R %.4f\n",
           c->meter_peak_l, c->meter_peak_r, c->meter_rms_l, c->meter_rms_r);
    printf("dynamics       gain reduction %+.1f dB   protection %+.1f dB\n",
           c->meter_gr_db, c->meter_prot_db);
    printf("volume         %.2f\n", c->volume);
    printf("presets        %d for %d modes\n", c->num_presets, c->num_modes);
    munmap(c, sizeof(nh_ctl_t));
    close(fd);
    return 0;
}
