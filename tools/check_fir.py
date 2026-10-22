#!/usr/bin/env python3
"""Compare the measured chain response against a direct DFT of the .nsx taps.

Usage: check_fir.py probe.tsv

The expected values are the magnitude of the 2048 tap device optimisation
filter at the probe frequencies, computed straight from
kSet_DeviceOptimizationFilterFL of 1D053005_1D053005C5500100_Speakers.nsx.
They are hard coded so this test does not depend on the analysis scripts.
"""
import sys

EXPECTED = {
    20: -18.02, 50: -2.13, 100: 2.43, 200: 3.68, 400: 3.84, 800: -2.98,
    1000: -0.36, 2000: -1.09, 4000: -1.43, 8000: 3.67, 16000: 6.04, 20000: 3.57,
}
TOLERANCE_DB = 0.35


def main():
    if len(sys.argv) != 2:
        print("usage: check_fir.py probe.tsv")
        return 2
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
        ref = EXPECTED.get(freq)
        if ref is None:
            continue
        delta = gain - ref
        mark = "" if abs(delta) <= TOLERANCE_DB else "   <-- out of tolerance"
        if mark:
            bad += 1
        print("%7d Hz %9.2f dB %9.2f dB %+8.2f dB%s" % (freq, gain, ref, delta, mark))

    if bad:
        print("FAIL: %d of %d points outside %.2f dB" % (bad, len(EXPECTED), TOLERANCE_DB))
        return 1
    print("PASS: measured response matches the reference taps within %.2f dB" % TOLERANCE_DB)
    return 0


if __name__ == "__main__":
    sys.exit(main())
