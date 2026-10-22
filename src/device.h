/* nahimic-linux: device profile selection.
 *
 * The original driver picks a tuning profile per machine at install time
 * (SMBIOS / HDA subsystem id). Here the profiles are compiled in from the .nsx
 * database by tools/gen_profiles.py, and the plugin resolves one at startup:
 *
 *   NAHIMIC_DEVICE=<hwid>        force a compiled-in profile by subsystem id
 *   NAHIMIC_DEVICE=/path.nsx     load a profile straight from a tuning file
 *   otherwise                    detect the codec subsystem of this machine
 *   otherwise                    fall back to the first compiled-in profile
 *
 * nh_device_load_nsx() is the reserved hook for the last case: the interface is
 * fixed, the parser is not written yet.
 */
#ifndef NH_DEVICE_H
#define NH_DEVICE_H

#include <stddef.h>
#include "profiles.h"

typedef struct {
    const char *hwid;          /* subsystem id of the tuning file, e.g. 1D053005C5500100 */
    const char *form_factor;   /* InternalSpeakers, Headphones, ... */
    const nahimic_device_t *dev;
    const float *fir_left;
    const float *fir_right;
    int fir_taps;
    const float *atten_threshold_db;
    int atten_bands;
    const float *response_db_left;
    const float *response_db_right;
    int response_points;
} nh_profile_t;

/* compiled-in profiles */
int nh_profile_count(void);
const nh_profile_t *nh_profile_at(int index);
/* exact match, then match on the subsystem part (first 8 hex digits) */
const nh_profile_t *nh_profile_find(const char *hwid);

/* Read the HDA codec subsystem of this machine into hwid ("1D053005"). */
int nh_device_detect(char *hwid, size_t len);

/* Resolve the profile to use and report the hardware id that was chosen. */
const nh_profile_t *nh_device_select(char *out_hwid, size_t out_len);

/* Reserved: parse a .nsx tuning file at runtime. Returns 0 on success, a
 * negative errno otherwise; currently -ENOSYS. */
int nh_device_load_nsx(const char *path, nh_profile_t *out);

#endif
