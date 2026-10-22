#!/bin/bash
# Verification suite for the Nahimic Linux filter.
#
#   1. the device FIR must reproduce the reference taps from the .nsx profile
#   2. the full chain must stay finite and below full scale under loud noise
#   3. the CPU cost must stay well inside the realtime budget
#
# The reference numbers in check_fir.py come from a direct DFT of the taps as
# stored in 1D053005_1D053005C5500100_Speakers.nsx, computed independently of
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

fail=0
echo "== build =="
make -s all || exit 1

echo
echo "== test 0: dsp primitives (crossover, compressor, gate) =="
if ! ./dsp-test; then fail=1; fi

echo
echo "== test 1: device FIR response (chain reduced to the 2048 tap convolver) =="
rm -f /dev/shm/nahimic-linux-ctl
XDG_CONFIG_HOME="$CFG" ./offline-test --so ./nahimic_ladspa.so --probe > "$CFG/probe.tsv" 2>&1
python3 tools/check_fir.py "$CFG/probe.tsv" || fail=1

echo
echo "== test 2: stability under a signal 1.6 dB above full scale =="
rm -f /dev/shm/nahimic-linux-ctl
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
rm -rf "$MICCFG"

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
