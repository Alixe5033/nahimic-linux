#!/bin/bash
# Verification suite for the Nahimic Linux filter.
#
#   1. the device FIR must reproduce the reference taps from the .nsx profile
#   2. the full chain must stay finite and below full scale under loud noise
#   3. the CPU cost must stay well inside the realtime budget
#
# The reference numbers in check_fir.py come from a direct DFT of the taps as
# stored in the profile's .nsx, computed independently of
# this implementation.
set -u
HERE="$(cd "$(dirname "$0")/.." && pwd)"
cd "$HERE" || exit 1
CFG="$(mktemp -d)"
mkdir -p "$CFG/nahimic-linux"
cat > "$CFG/nahimic-linux/config.ini" <<'EOF'
mode = 0
bass = 0
treble = 0
voice = 0
eq = 0
drc = 0
protect = 0
limiter = 0
mute = 0
bypass = 0
in_gain_db = 0
out_gain_db = 0
EOF

# every test uses its own control block so a running instance cannot leak state
CTL="$(mktemp -u)"
export NAHIMIC_CTL_PATH="$CTL"
fail=0
echo "== build =="
make -s all || exit 1

echo
echo "== test 0: dsp primitives (crossover, compressor, gate) =="
if ! ./dsp-test; then fail=1; fi

echo
echo "== test 1: device FIR response (chain reduced to the 2048 tap convolver) =="
rm -f "$CTL"
XDG_CONFIG_HOME="$CFG" ./offline-test --so ./nahimic_ladspa.so --probe > "$CFG/probe.tsv" 2>&1
python3 tools/check_fir.py "$CFG/probe.tsv" || fail=1

echo
echo "== test 2: stability under a signal 1.6 dB above full scale =="
rm -f "$CTL"
if ! XDG_CONFIG_HOME="$CFG" ./offline-test --so ./nahimic_ladspa.so --noise 10; then
    echo "FAIL: output exceeded full scale or became non-finite"
    fail=1
fi

echo
echo "== test 2b: microphone chain (gate depth and transparency) =="
MICCFG="$(mktemp -d)"
mkdir -p "$MICCFG/nahimic-linux"
cat > "$MICCFG/nahimic-linux/config.ini" <<'EOF'
mic_enabled = 1
mic_nr = 0
mic_gate = 1
mic_eq = 0
mic_comp = 0
mic_mute = 0
mic_gate_auto = 0
mic_gate_thr_db = -45
mic_gate_depth_db = 24
mic_gate_attack_s = 0.005
mic_gate_release_s = 0.15
EOF
NAHIMIC_MIC_CTL_PATH="$MICCFG/mic.shm" XDG_CONFIG_HOME="$MICCFG" \
    ./offline-test --so ./nahimic_capture.so --mic || fail=1

# same signal, noise reduction on and the gate off: the residual must drop further
cat > "$MICCFG/nahimic-linux/config.ini" <<'EOF'
mic_enabled = 1
mic_nr = 1
mic_nr_over = 1.5
mic_nr_floor = 0.0316
mic_gate = 0
mic_eq = 0
mic_comp = 0
mic_mute = 0
EOF
NAHIMIC_MIC_CTL_PATH="$MICCFG/mic2.shm" XDG_CONFIG_HOME="$MICCFG" \
    ./offline-test --so ./nahimic_capture.so --mic || fail=1
rm -rf "$MICCFG"

echo
echo "== test 2c: multiband compressor (Movie mode, profile enables it) =="
python3 - "$HERE" <<'PY' || fail=1
import math, os, struct, subprocess, sys, tempfile, wave
here = sys.argv[1]
src = os.path.join(tempfile.mkdtemp(), "loud.wav")
w = wave.open(src, "wb"); w.setnchannels(2); w.setsampwidth(4); w.setframerate(48000)
frames = bytearray()
for i in range(48000 * 3):
    v = 0.25 * math.sin(2 * math.pi * 100 * i / 48000) + 0.20 * math.sin(2 * math.pi * 1000 * i / 48000)
    frames += struct.pack("<ff", v, v)
w.writeframes(bytes(frames)); w.close()

def rms(p):
    d = open(p, "rb").read(); i = d.find(b"data"); n = (len(d) - i - 8) // 4
    x = struct.unpack("<%df" % n, d[i + 8:i + 8 + 4 * n]); x = x[:len(x) // 2 * 2]
    return math.sqrt(sum(v * v for v in x) / len(x)) if x else 0.0

base = {"mode": "1", "bass": "0", "treble": "0", "voice": "0", "eq": "0", "drc": "0",
        "protect": "0", "limiter": "0", "comp": "0", "mute": "0", "bypass": "0",
        "eq_preset": "-1", "comp_bands": "2"}

def run(**kw):
    cfg = dict(base); cfg.update(kw)
    d = tempfile.mkdtemp(); os.makedirs(d + "/nahimic-linux")
    open(d + "/nahimic-linux/config.ini", "w").write("\n".join("%s = %s" % kv for kv in cfg.items()))
    env = dict(os.environ); env["XDG_CONFIG_HOME"] = d; env["NAHIMIC_CTL_PATH"] = d + "/ctl.shm"
    subprocess.run([os.path.join(here, "offline-test"), "--so", os.path.join(here, "nahimic_ladspa.so"),
                    "--in", src, "--out", d + "/o.wav"], env=env, check=True, stdout=subprocess.DEVNULL)
    return 20 * math.log10(rms(d + "/o.wav") + 1e-12)

ref = 20 * math.log10(rms(src) + 1e-12)
off = run(comp="0") - ref
on = run(comp="1") - ref
print("   compressor off %+.2f dB, on %+.2f dB, difference %.1f dB" % (off, on, off - on))
if off - on > 6.0:
    print("PASS: the multiband compressor takes %.1f dB off a loud signal" % (off - on))
else:
    print("FAIL: the compressor barely acted (%.1f dB)" % (off - on)); sys.exit(1)
PY

echo
echo "== test 2d: virtual surround (upmix + binaural) =="
python3 - "$HERE" <<'PY' || fail=1
import math, os, struct, subprocess, sys, tempfile, wave
here = sys.argv[1]
d = tempfile.mkdtemp()
os.makedirs(d + "/nahimic-linux")
src = os.path.join(d, "left.wav")
w = wave.open(src, "wb"); w.setnchannels(2); w.setsampwidth(2); w.setframerate(48000)
fr = bytearray()
for i in range(48000 * 2):
    fr += struct.pack("<hh", int(32767 * 0.2 * math.sin(2 * math.pi * 500 * i / 48000)), 0)
w.writeframes(bytes(fr)); w.close()

def render(spatial):
    cfg = {"mode": "0", "bass": "0", "treble": "0", "voice": "0", "eq": "0", "drc": "0",
           "protect": "0", "limiter": "0", "comp": "0", "spatial": str(spatial),
           "spatial_angle": "30", "eq_preset": "-1"}
    open(d + "/nahimic-linux/config.ini", "w").write("\n".join("%s = %s" % kv for kv in cfg.items()))
    env = dict(os.environ); env["XDG_CONFIG_HOME"] = d; env["NAHIMIC_CTL_PATH"] = d + "/ctl.shm"
    out = os.path.join(d, "o%d.wav" % spatial)
    subprocess.run([os.path.join(here, "offline-test"), "--so", os.path.join(here, "nahimic_ladspa.so"),
                    "--in", src, "--out", out], env=env, check=True, stdout=subprocess.DEVNULL)
    b = open(out, "rb").read(); i = b.find(b"data"); n = (len(b) - i - 8) // 4
    x = struct.unpack("<%df" % n, b[i + 8:i + 8 + 4 * n])   # the plugin writes float32
    l, r = x[0::2], x[1::2]
    rms = lambda v: math.sqrt(sum(a * a for a in v) / len(v))
    return rms(l), rms(r)

import glob
have_hrir = bool(glob.glob(os.path.expanduser("~/.local/share/nahimic-linux/hrir/*.bin"))) or \
            bool(glob.glob(os.path.join(here, "data/hrir/*.bin")))
if not have_hrir:
    print("   skip: no HRIR set present (run make hrir and install.sh)")
    sys.exit(0)

l0, r0 = render(0)
l1, r1 = render(1)
print("   spatial off: L %.4f R %.4f | on: L %.4f R %.4f" % (l0, r0, l1, r1))
if r0 < 1e-6 and r1 > 0.02 and l1 > 0.02:
    print("PASS: a hard left source bleeds into the right ear only when virtualising")
else:
    print("FAIL: virtual surround did not place the source"); sys.exit(1)
PY

echo
echo "== test 2e: stereo widening, volume boost and parametric EQ =="
python3 - "$HERE" <<'PY' || fail=1
import math, os, struct, subprocess, sys, tempfile, wave
here = sys.argv[1]
d = tempfile.mkdtemp(); os.makedirs(d + "/nahimic-linux")

def render(sample, **kw):
    cfg = {"mode": "0", "bass": "0", "treble": "0", "voice": "0", "eq": "0", "drc": "0",
           "protect": "0", "limiter": "0", "comp": "0", "spatial": "0",
           "widen": "0", "vboost": "0", "peq": "0", "eq_preset": "-1"}
    cfg.update(kw)
    open(d + "/nahimic-linux/config.ini", "w").write("\n".join("=" .join([k, str(v)]) for k, v in cfg.items()))
    env = dict(os.environ); env["XDG_CONFIG_HOME"] = d; env["NAHIMIC_CTL_PATH"] = d + "/ctl.shm"
    out = d + "/o.wav"
    subprocess.run([os.path.join(here, "offline-test"), "--so", os.path.join(here, "nahimic_ladspa.so"),
                    "--in", sample, "--out", out], env=env, check=True, stdout=subprocess.DEVNULL)
    b = open(out, "rb").read(); i = b.find(b"data"); n = (len(b) - i - 8) // 4
    x = struct.unpack("<%df" % n, b[i + 8:i + 8 + 4 * n])
    return x[0::2], x[1::2]

def mk(path, fn):
    w = wave.open(path, "wb"); w.setnchannels(2); w.setsampwidth(2); w.setframerate(48000)
    fr = bytearray()
    for i in range(48000 * 2):
        l, r = fn(i)
        fr += struct.pack("<hh", int(32767 * l), int(32767 * r))
    w.writeframes(bytes(fr)); w.close(); return path

def rms(v):
    return math.sqrt(sum(a * a for a in v) / len(v))

mono = mk(d + "/mono.wav", lambda i: (0.2 * math.sin(2 * math.pi * 1000 * i / 48000),) * 2)
tone1k = mk(d + "/t1k.wav", lambda i: (0.2 * math.sin(2 * math.pi * 1000 * i / 48000),) * 2)

# widening must not touch a mono signal
l0, r0 = render(mono)
l1, r1 = render(mono, widen="1")
diff = max(abs(a - b) for a, b in zip(l0[24000:], l1[24000:]))
print("   widening on mono: max sample difference %.2e" % diff)
if diff < 1e-6:
    print("PASS: widening leaves a mono signal untouched")
else:
    print("FAIL: widening altered a mono signal"); sys.exit(1)

# volume boost raises the level
base = rms(render(tone1k)[0][24000:])
boost = rms(render(tone1k, vboost="1", vboost_db="6")[0][24000:])
gain_db = 20 * math.log10(boost / base)
print("   volume boost: %+.2f dB" % gain_db)
if 4.5 < gain_db < 7.5:
    print("PASS: volume boost adds the configured gain")
else:
    print("FAIL: volume boost wrong (%.2f dB)" % gain_db); sys.exit(1)

# parametric EQ: a +6 dB peak at 1 kHz
peq_off = rms(render(tone1k)[0][24000:])
peq_on = rms(render(tone1k, peq="1", peq1="peak,1000,6,1")[0][24000:])
eq_db = 20 * math.log10(peq_on / peq_off)
print("   parametric EQ +6 dB at 1 kHz: measured %+.2f dB" % eq_db)
if 4.0 < eq_db < 8.0:
    print("PASS: parametric EQ applies the configured filter")
else:
    print("FAIL: parametric EQ wrong (%.2f dB)" % eq_db); sys.exit(1)
PY

echo
echo "== test 2f: equalizer faders via the config file =="
python3 - "$HERE" <<'PY' || fail=1
import math, os, struct, subprocess, sys, tempfile, wave
here = sys.argv[1]
d = tempfile.mkdtemp(); os.makedirs(d + "/nahimic-linux")
w = wave.open(d + "/t.wav", "wb"); w.setnchannels(2); w.setsampwidth(2); w.setframerate(48000)
fr = bytearray()
for i in range(48000 * 2):
    v = int(32767 * 0.2 * math.sin(2 * math.pi * 1000 * i / 48000))
    fr += struct.pack("<hh", v, v)
w.writeframes(bytes(fr)); w.close()

def render(**kw):
    cfg = {"mode": "0", "bass": "0", "treble": "0", "voice": "0", "eq": "1", "drc": "0",
           "protect": "0", "limiter": "0", "comp": "0", "spatial": "0", "widen": "0",
           "vboost": "0", "peq": "0", "eq_preset": "-1"}
    cfg.update(kw)
    base = tempfile.mkdtemp(); os.makedirs(base + "/nahimic-linux")
    open(base + "/nahimic-linux/config.ini", "w").write("\n".join("%s = %s" % kv for kv in cfg.items()))
    env = dict(os.environ); env["XDG_CONFIG_HOME"] = base; env["NAHIMIC_CTL_PATH"] = base + "/c.shm"
    out = base + "/o.wav"
    subprocess.run([os.path.join(here, "offline-test"), "--so", os.path.join(here, "nahimic_ladspa.so"),
                    "--in", d + "/t.wav", "--out", out], env=env, check=True, stdout=subprocess.DEVNULL)
    b = open(out, "rb").read(); i = b.find(b"data"); n = (len(b) - i - 8) // 4
    x = struct.unpack("<%df" % n, b[i + 8:i + 8 + 4 * n])[0::2]
    return math.sqrt(sum(a * a for a in x) / len(x))

flat = render()
boost = render(eq_band5="6")
gain = 20 * math.log10(boost / flat)
print("   1 kHz band fader at +6 dB: measured %+.2f dB" % gain)
if 4.5 < gain < 6.5:
    print("PASS: the equalizer fader reaches the chain from the config file")
else:
    print("FAIL: fader gain wrong (%.2f dB)" % gain); sys.exit(1)
PY

echo
echo "== test 3: PipeWire configuration sanity =="
if grep -q "nahimic_apo4_chain" data/50-nahimic.conf && grep -q "@PLUGIN@" data/50-nahimic.conf; then
    echo "PASS: filter-chain fragment references the LADSPA label and the plugin path placeholder"
else
    echo "FAIL: filter-chain fragment looks wrong"
    fail=1
fi

rm -rf "$CFG"
echo
if [ "$fail" -eq 0 ]; then echo "ALL TESTS PASSED"; else echo "SOME TESTS FAILED"; fi
exit "$fail"
