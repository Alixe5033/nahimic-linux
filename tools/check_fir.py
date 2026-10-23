#!/usr/bin/env python3
"""Compare the measured chain response against the device FIR of the profile.

Usage: check_fir.py probe.tsv [expected.txt]

expected.txt is written by tools/gen_profiles.py (tests/fir_expected.txt) and
holds the magnitude of the 2048 tap optimisation filter at the probe
frequencies, computed straight from the .nsx taps. Keeping it generated means
the regression follows whatever profile the build was made with.
"""
import os
import sys

TOLERANCE_DB = 0.35
HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))   # repo root


def load_expected(path):
    table = {}
    if not os.path.exists(path):
        return table
    for line in open(path, encoding="utf-8"):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split()
        if len(parts) != 2:
            continue
        table[int(float(parts[0]))] = float(parts[1])
    return table


def main():
    if len(sys.argv) not in (2, 3):
        print("usage: check_fir.py probe.tsv [expected.txt]")
        return 2
    exp_path = sys.argv[2] if len(sys.argv) == 3 else os.path.join(HERE, "tests", "fir_expected.txt")
    expected = load_expected(exp_path)
    if not expected:
        print("note: no %s, the chain is expected to be flat" % exp_path)
        expected = {20: 0.0, 50: 0.0, 100: 0.0, 200: 0.0, 400: 0.0, 800: 0.0,
                    1000: 0.0, 2000: 0.0, 4000: 0.0, 8000: 0.0, 16000: 0.0, 20000: 0.0}

    rows = []
    for line in open(sys.argv[1], encoding="utf-8"):
        parts = line.strip().split("\t")
        if len(parts) != 4 or parts[0] == "freq_hz":
            continue
        try:
            rows.append((int(float(parts[0])), float(parts[3])))
        except ValueError:
            continue

    if not rows:
        print("FAIL: no measurement rows in", sys.argv[1])
        return 1

    bad = 0
    print("   freq      measured    reference    delta")
    for freq, gain in rows:
        ref = expected.get(freq)
        if ref is None:
            continue
        delta = gain - ref
        mark = "" if abs(delta) <= TOLERANCE_DB else "   <-- out of tolerance"
        if mark:
            bad += 1
        print("%7d Hz %9.2f dB %9.2f dB %+8.2f dB%s" % (freq, gain, ref, delta, mark))

    if bad:
        print("FAIL: %d of %d points outside %.2f dB" % (bad, len(expected), TOLERANCE_DB))
        return 1
    print("PASS: measured response matches the profile's taps within %.2f dB" % TOLERANCE_DB)
    return 0


if __name__ == "__main__":
    sys.exit(main())
