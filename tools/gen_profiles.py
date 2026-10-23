#!/usr/bin/env python3
"""Generate src/profiles.h from the Nahimic .nsx tuning database.

Inputs (extracted from the driver package):
  --device   Devices/<SUBSYS>_<SMBIOS>_<FormFactor>.nsx
  --profiles AudioProfiles directory
  --presets  Settings/v1/EQPresets directory (from the Nahimic3 appx)

Output: a plain C header with float tables the LADSPA plugin loads at startup.
Regenerate with:  make profiles  (see Makefile)
"""
import argparse, base64, glob, os, re, struct, sys

BANDS = ["32Hz", "64Hz", "125Hz", "250Hz", "500Hz", "1kHz", "2kHz", "4kHz", "8kHz", "16kHz"]
MODES = ["Music", "Movie", "Gaming", "Communication"]


def b64(text):
    text = text.strip()
    text += "=" * (-len(text) % 4)
    return base64.b64decode(text)


def parse_nsx(path):
    """Return (scalars dict, blobs dict of key -> bytes)."""
    src = open(path, encoding="utf-8", errors="replace").read()
    scalars, blobs = {}, {}
    for key, value in re.findall(r'<(\w+)\s+Value="([^"]*)"', src):
        scalars[key] = value
    for key, value in re.findall(r'<(\w+)>\s*<Value>([A-Za-z0-9+/=\s]+)</Value>', src):
        try:
            blobs[key] = b64(value)
        except Exception:
            pass
    return scalars, blobs


def floats(blob):
    return list(struct.unpack("<%df" % (len(blob) // 4), blob[: len(blob) // 4 * 4]))


def num(scalars, key, default=0.0):
    try:
        return float(scalars[key])
    except (KeyError, ValueError):
        return default


def flit(v):
    """C float literal that always carries a decimal point."""
    text = "%.9g" % float(v)
    if "." not in text and "e" not in text and "E" not in text and "inf" not in text and "nan" not in text:
        text += ".0"
    return text + "f"


def emit_floats(out, name, values, per_line=8):
    out.write("static const float %s[%d] = {\n" % (name, len(values)))
    for i in range(0, len(values), per_line):
        chunk = ", ".join(flit(v) for v in values[i:i + per_line])
        out.write("    %s,\n" % chunk)
    out.write("};\n\n")


PROBE_HZ = [20, 50, 100, 200, 400, 800, 1000, 2000, 4000, 8000, 16000, 20000]


def fir_response(taps, fs=48000.0):
    """Magnitude of the taps at the probe frequencies, in dB."""
    import cmath
    import math
    out = []
    for f in PROBE_HZ:
        w = 2.0 * math.pi * f / fs
        z = sum(v * cmath.exp(-1j * w * i) for i, v in enumerate(taps))
        out.append((f, 20.0 * math.log10(max(abs(z), 1e-9))))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--device", required=True)
    ap.add_argument("--profiles", required=True)
    ap.add_argument("--presets", required=True)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()

    dev_scalars, dev_blobs = parse_nsx(args.device)
    fir_l = floats(dev_blobs["kSet_DeviceOptimizationFilterFL"])
    fir_r = floats(dev_blobs.get("kSet_DeviceOptimizationFilterFR", dev_blobs["kSet_DeviceOptimizationFilterFL"]))
    if len(fir_l) != len(fir_r):
        sys.exit("FIR length mismatch")

    # Device profile: everything the plugin can consume directly.
    dev = {
        "use_fir": int(num(dev_scalars, "kSet_UseDeviceOptimizationFilter", 1)),
        "drc_state": int(num(dev_scalars, "kSet_DRCState", 0)),
        "drc_threshold_db": num(dev_scalars, "kSet_DRCThresholdDB", -70),
        "drc_rate": num(dev_scalars, "kSet_DRCRate", 0.95),
        "drc_output_gain_db": num(dev_scalars, "kSet_DRCOutputGainDB", 0),
        "drc_attack_s": num(dev_scalars, "kSet_DRCAttackSec", 0.01),
        "drc_release_s": num(dev_scalars, "kSet_DRCReleaseSec", 0.2),
        "atten_state": int(num(dev_scalars, "kSet_AttenuatorState", 0)),
        "atten_stereo": int(num(dev_scalars, "kSet_AttenuatorStereoReductionState", 0)),
        "atten_bias_pct": num(dev_scalars, "kSet_AttenuatorFactorBiasPercent", 0),
        "limiter_state": int(num(dev_scalars, "kSet_MasterLimiterState", 1)),
        "limiter1_freq": num(dev_scalars, "kSet_Limiter1FreqHz", 250),
        "master_in_gain": num(dev_scalars, "kSet_MasterInputGainDB", 0),
        "master_out_gain": num(dev_scalars, "kSet_MasterOutputGainDB", 0),
        "bass_boost_freq": num(dev_scalars, "kSet_BassBoostFrequencyHz", 200),
        "bass_boost_bw": num(dev_scalars, "kSet_BassBoostBandWidthOctave", 0.707),
        "bass_enh_state": int(num(dev_scalars, "kSet_BassEnhancementState", 0)),
        "bass_enh_gain_db": num(dev_scalars, "kSet_BassEnhancementGainDbMax", 8),
        "bass_enh_freq_max": num(dev_scalars, "kSet_BassEnhancementFreqHzAtMaxVolume", 350),
        "bass_enh_freq_thr": num(dev_scalars, "kSet_BassEnhancementFreqHzWhenThresholdReached", 110),
        "bass_enh_vol_thr": num(dev_scalars, "kSet_BassEnhancementGainMaxVolumeThreshold", 0.15),
    }
    INT_DEVICE_FIELDS = {"use_fir", "drc_state", "atten_state", "atten_stereo", "limiter_state", "bass_enh_state"}
    device_text = open(args.device, encoding="utf-8", errors="replace").read()
    m = re.search(r"<SMBIOS>\s*<Value>([^<]*)</Value>", device_text)
    hwid = m.group(1).strip() if m else "unknown"
    m = re.search(r"<FormFactor>\s*<Value>([^<]*)</Value>", device_text)
    form_factor = m.group(1).strip() if m else "Unknown"


    thr = floats(dev_blobs.get("kSet_AttenuatorThresholdDBFL", b"\0" * 72))
    fr_l = floats(dev_blobs.get("kSet_AttenuatorDeviceFrequencyResponseFL", b"\0" * 28))
    fr_r = floats(dev_blobs.get("kSet_AttenuatorDeviceFrequencyResponseFR", fr_l and b""))

    # Mode profiles.
    mode_vals = {}
    for mode in MODES:
        scalars, _ = parse_nsx(os.path.join(args.profiles, mode + ".nsx"))
        mode_vals[mode] = dict(
            bass_state=int(num(scalars, "kSet_BassBoostState", 0)),
            bass_gain=num(scalars, "kSet_BassBoostGainDB", 0),
            treble_state=int(num(scalars, "kSet_TrebleBoostState", 0)),
            treble_gain=num(scalars, "kSet_TrebleBoostGainDB", 0),
            widen=int(num(scalars, "kSet_StereoWideningState", 0)),
            hpsurround=int(num(scalars, "kSet_HpVirtualSurroundState", 0)),
            spksurround=int(num(scalars, "kSet_SpkVirtualSurroundState", 0)),
            upmix=int(num(scalars, "kSet_UpmixState", 0)),
            reverb=int(num(scalars, "kSet_ReverbState", 0)),
            reverb_gain=num(scalars, "kSet_ReverbGainDB", -10),
            voice_state=int(num(scalars, "kSet_VoiceBoostState", 0)),
            voice_gain=num(scalars, "kSet_VoiceBoostGainDB", 0),
            eq_state=int(num(scalars, "kSet_EQState", 0)),
            comp_state=int(num(scalars, "kSet_CompressorState", 0)),
            comp_thr=num(scalars, "kSet_Compressor1ThresholdDB", -36),
            comp_ratio=num(scalars, "kSet_Compressor1Rate", 0.5),
            comp_attack=num(scalars, "kSet_Compressor1AttackSec", 0.01),
            comp_release=num(scalars, "kSet_Compressor1ReleaseSec", 0.15),
        )

    # EQ presets shipped with the app.
    presets = []
    for path in sorted(glob.glob(os.path.join(args.presets, "*", "OriginalSettings", "*.json"))):
        mode = os.path.basename(os.path.dirname(os.path.dirname(path)))
        name = os.path.splitext(os.path.basename(path))[0].replace("%20", " ")
        gains = []
        text = open(path, encoding="utf-8-sig").read()
        for band in BANDS:
            m = re.search(r'"EQ%sGainDB"\s*:\s*(-?[0-9.]+)' % band, text)
            gains.append(float(m.group(1)) if m else 0.0)
        if mode in MODES:
            presets.append((mode, name, gains))

    with open(args.out, "w", encoding="utf-8") as out:
        out.write("/* Generated by tools/gen_profiles.py -- do not edit.\n")
        out.write(" * Device: %s\n * Source: %s\n */\n\n" % (hwid, os.path.basename(args.device)))
        out.write("#ifndef NAHIMIC_PROFILES_H\n#define NAHIMIC_PROFILES_H\n\n")
        out.write("#define NAHIMIC_FIR_TAPS %d\n" % len(fir_l))
        out.write("#define NAHIMIC_NUM_MODES %d\n" % len(MODES))
        out.write("#define NAHIMIC_NUM_EQ_BANDS %d\n" % len(BANDS))
        out.write("#define NAHIMIC_NUM_PRESETS %d\n" % len(presets))
        out.write("#define NAHIMIC_ATTEN_BANDS %d\n" % len(thr))
        out.write("#define NAHIMIC_RESPONSE_POINTS %d\n" % len(fr_l))
        out.write("#define NAHIMIC_HWID \"%s\"\n" % hwid)
        out.write("#define NAHIMIC_FORMFACTOR \"%s\"\n\n" % form_factor)

        out.write("typedef struct {\n")
        for key in dev:
            ctype = "int" if key in INT_DEVICE_FIELDS else "float"
            out.write("    %-5s %s;\n" % (ctype, key))
        out.write("} nahimic_device_t;\n\n")
        out.write("typedef struct {\n")
        for key in mode_vals["Music"]:
            out.write("    float %s;\n" % key)
        out.write("} nahimic_mode_t;\n\n")
        out.write("typedef struct {\n    const char *mode;\n    const char *name;\n    float gain_db[NAHIMIC_NUM_EQ_BANDS];\n} nahimic_preset_t;\n\n")

        out.write("static const char *const nahimic_mode_names[NAHIMIC_NUM_MODES] = { \"%s\" };\n\n" % '", "'.join(MODES))
        out.write("static const float nahimic_eq_band_hz[NAHIMIC_NUM_EQ_BANDS] = { 32.f, 64.f, 125.f, 250.f, 500.f, 1000.f, 2000.f, 4000.f, 8000.f, 16000.f };\n\n")

        emit_floats(out, "nahimic_device_fir_l", fir_l)
        emit_floats(out, "nahimic_device_fir_r", fir_r)
        emit_floats(out, "nahimic_atten_threshold_db", thr)
        emit_floats(out, "nahimic_device_response_db_l", fr_l)
        emit_floats(out, "nahimic_device_response_db_r", fr_r)

        out.write("static const nahimic_device_t nahimic_device = {\n")
        for key, value in dev.items():
            out.write("    .%s = %s,\n" % (key, value if key in INT_DEVICE_FIELDS else flit(value)))
        out.write("};\n\n")

        out.write("static const nahimic_mode_t nahimic_modes[NAHIMIC_NUM_MODES] = {\n")
        for mode in MODES:
            out.write("    [%d] = { /* %s */\n" % (MODES.index(mode), mode))
            for key, value in mode_vals[mode].items():
                out.write("        .%s = %s,\n" % (key, flit(value)))
            out.write("    },\n")
        out.write("};\n\n")

        out.write("static const nahimic_preset_t nahimic_presets[NAHIMIC_NUM_PRESETS] = {\n")
        for mode, name, gains in presets:
            out.write("    { \"%s\", \"%s\", { %s } },\n" % (mode, name, ", ".join(flit(g) for g in gains)))
        out.write("};\n\n#endif\n")

    # the regression reads this instead of hard coding one machine's curve
    exp_path = os.path.join(os.path.dirname(args.out) or ".", "..", "tests", "fir_expected.txt")
    exp_path = os.path.normpath(exp_path)
    os.makedirs(os.path.dirname(exp_path), exist_ok=True)
    with open(exp_path, "w", encoding="utf-8") as fh:
        fh.write("# device FIR magnitude at the probe frequencies, written by gen_profiles.py\n")
        fh.write("# device %s, use_fir %d\n" % (hwid, dev["use_fir"]))
        for f, db in fir_response(fir_l):
            fh.write("%d %.4f\n" % (f, db))

    print("wrote %s: fir=%d taps, presets=%d, device=%s" % (args.out, len(fir_l), len(presets), hwid))
    print("wrote %s" % exp_path)


if __name__ == "__main__":
    main()
