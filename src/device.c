/* nahimic-linux: device profile registry and runtime detection. */
#define _GNU_SOURCE
#include "device.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* One entry per machine. Add a machine by having tools/gen_profiles.py emit a
 * second set of tables and appending the matching row here; the plugin needs no
 * other change. */
static const nh_profile_t profiles[] = {
    {
        .hwid = NAHIMIC_HWID,
        .form_factor = NAHIMIC_FORMFACTOR,
        .dev = &nahimic_device,
        .fir_left = nahimic_device_fir_l,
        .fir_right = nahimic_device_fir_r,
        .fir_taps = NAHIMIC_FIR_TAPS,
        .atten_threshold_db = nahimic_atten_threshold_db,
        .atten_bands = NAHIMIC_ATTEN_BANDS,
        .response_db_left = nahimic_device_response_db_l,
        .response_db_right = nahimic_device_response_db_r,
        .response_points = NAHIMIC_RESPONSE_POINTS,
    },
};

int nh_profile_count(void) { return (int)(sizeof profiles / sizeof profiles[0]); }

const nh_profile_t *nh_profile_at(int index)
{
    if (index < 0 || index >= nh_profile_count()) return NULL;
    return &profiles[index];
}

static int same_subsys(const char *a, const char *b)
{
    /* the tuning files are named <SUBSYS><SMBIOS-ish>; the kernel only reports
     * the 8 hex digit subsystem id, so compare that prefix case-insensitively */
    for (int i = 0; i < 8; i++) {
        if (!a[i] || !b[i]) return 0;
        if (toupper((unsigned char)a[i]) != toupper((unsigned char)b[i])) return 0;
    }
    return 1;
}

const nh_profile_t *nh_profile_find(const char *hwid)
{
    if (!hwid || !*hwid) return NULL;
    for (int i = 0; i < nh_profile_count(); i++)
        if (!strcasecmp(profiles[i].hwid, hwid)) return &profiles[i];
    for (int i = 0; i < nh_profile_count(); i++)
        if (same_subsys(profiles[i].hwid, hwid)) return &profiles[i];
    return NULL;
}

/* /proc/asound/cardN/codec#M carries "Subsystem Id: 0x1d053005". */
int nh_device_detect(char *hwid, size_t len)
{
    if (!hwid || len < 9) return -EINVAL;
    hwid[0] = 0;

    for (int card = 0; card < 8; card++) {
        for (int codec = 0; codec < 4; codec++) {
            char path[64];
            snprintf(path, sizeof path, "/proc/asound/card%d/codec#%d", card, codec);
            FILE *f = fopen(path, "r");
            if (!f) continue;
            char line[256];
            while (fgets(line, sizeof line, f)) {
                unsigned int sub;
                if (sscanf(line, " Subsystem Id: 0x%x", &sub) == 1 ||
                    sscanf(line, "Subsystem Id: 0x%x", &sub) == 1) {
                    snprintf(hwid, len, "%08X", sub);
                    fclose(f);
                    return 0;
                }
            }
            fclose(f);
        }
    }
    return -ENOENT;
}

const nh_profile_t *nh_device_select(char *out_hwid, size_t out_len)
{
    const char *override = getenv("NAHIMIC_DEVICE");
    if (override && *override) {
        if (override[0] == '/' || strstr(override, ".nsx")) {
            /* reserved path: runtime .nsx loading */
            static nh_profile_t runtime;
            if (nh_device_load_nsx(override, &runtime) == 0) {
                if (out_hwid && out_len) snprintf(out_hwid, out_len, "%s", runtime.hwid);
                return &runtime;
            }
        } else {
            const nh_profile_t *p = nh_profile_find(override);
            if (p) {
                if (out_hwid && out_len) snprintf(out_hwid, out_len, "%s", p->hwid);
                return p;
            }
        }
    }

    char detected[32];
    if (nh_device_detect(detected, sizeof detected) == 0) {
        const nh_profile_t *p = nh_profile_find(detected);
        if (p) {
            if (out_hwid && out_len) snprintf(out_hwid, out_len, "%s", p->hwid);
            return p;
        }
        if (out_hwid && out_len)
            snprintf(out_hwid, out_len, "%s (no profile, using default)", detected);
    }

    const nh_profile_t *fallback = nh_profile_at(0);
    if (fallback && out_hwid && out_len) snprintf(out_hwid, out_len, "%s", fallback->hwid);
    return fallback;
}

int nh_device_load_nsx(const char *path, nh_profile_t *out)
{
    (void)path;
    (void)out;
    /* Reserved: the .nsx files are plain XML with base64 float blobs, so this
     * only needs a small parser plus a way to keep the decoded tables alive.
     * Kept unimplemented on purpose so callers can rely on the signature. */
    return -ENOSYS;
}
