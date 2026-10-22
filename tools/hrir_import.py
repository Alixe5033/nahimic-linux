#!/usr/bin/env python3
"""Convert an A-Volute binaural IR set (.hex C array) into a compact blob.

Layout of the source file, reverse engineered from the five
Binaural_medium_LISTEN*_48000.hex sets and verified against the physical cues
(ITD and ILD follow sin(azimuth) with the expected signs):

  header, 436 bytes
    +0   u32  format version (1)
    +8   u32  total size in bytes
    +12  u32  56          (unidentified, constant across all five sets)
    +48  u32  sample rate (48000)
    +52  u32  channels (2)
    +56  u32  33          (unidentified, constant)
    +408 u32  record size in bytes (2104 = 526 floats)
    +432 u32  taps per IR (256, the records hold 261)
    +116 ..   UTF-16 metadata strings (name, copyright, version, date)

  data, 72 records of 526 floats each, 5 degrees apart, starting at 0 degrees
  (straight ahead) and running towards the left:
    record k:  left ear  261 taps
               right ear 261 taps
               four zero floats of padding (the 16 byte field in the header)

  The last record in the shipped files is 9 floats short; it is zero padded
  here. Every record ends in zero padding, so nothing is lost.

Output blob (little endian):
    "NHRI", u32 version, u32 ndirs, u32 taps, u32 rate, f32 first_azimuth_deg,
    f32 azimuth_step_deg, u32 flags, then ndirs * 2 * taps float32,
    left ear first for each direction.
"""
import argparse
import re
import struct
import sys

HEADER_BYTES = 436
TAPS = 261
RECORD_PAD_FLOATS = 4          # four zero floats after the two ears
RECORD_FLOATS = 2 * TAPS + RECORD_PAD_FLOATS
AZIMUTH_STEP = 5.0
FIRST_AZIMUTH = 0.0
MAGIC = b"NHRI"
VERSION = 1


def load_hex(path):
    text = open(path, "r", encoding="ascii", errors="ignore").read()
    tokens = re.findall(r"0x([0-9A-Fa-f]{2})", text)
    if not tokens:
        sys.exit("no 0xNN tokens found in %s" % path)
    return bytes(int(t, 16) for t in tokens)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("input", help="Binaural_medium_LISTENxxxx_48000.hex")
    ap.add_argument("output", help="destination .bin")
    ap.add_argument("--taps", type=int, default=TAPS)
    args = ap.parse_args()

    blob = load_hex(args.input)
    rate = struct.unpack_from("<I", blob, 48)[0]
    channels = struct.unpack_from("<I", blob, 52)[0]
    record_bytes = struct.unpack_from("<I", blob, 408)[0]
    declared_taps = struct.unpack_from("<I", blob, 432)[0]

    if record_bytes != RECORD_FLOATS * 4:
        sys.exit("unexpected record size %d bytes" % record_bytes)
    if channels != 2:
        sys.exit("unexpected channel count %d" % channels)
    if (args.taps * 2 + RECORD_PAD_FLOATS) * 4 != record_bytes:
        sys.exit("--taps %d does not match a %d byte record" % (args.taps, record_bytes))

    data = blob[HEADER_BYTES:]
    have = len(data) // 4
    ndirs = (have + RECORD_FLOATS - 1) // RECORD_FLOATS

    floats = list(struct.unpack("<%df" % have, data[:have * 4]))
    if len(floats) < ndirs * RECORD_FLOATS:
        floats += [0.0] * (ndirs * RECORD_FLOATS - len(floats))

    out = bytearray()
    out += MAGIC
    out += struct.pack("<IIII", VERSION, ndirs, args.taps, rate)
    out += struct.pack("<ffI", FIRST_AZIMUTH, AZIMUTH_STEP, 0)
    for d in range(ndirs):
        base = d * RECORD_FLOATS
        out += struct.pack("<%df" % args.taps, *floats[base:base + args.taps])
        out += struct.pack("<%df" % args.taps, *floats[base + args.taps:base + 2 * args.taps])

    open(args.output, "wb").write(out)

    # report the cues so the import can be sanity checked
    def rms(v):
        return (sum(x * x for x in v) / len(v)) ** 0.5

    print("source : %s (%d bytes, declared taps %d)" % (args.input, len(blob), declared_taps))
    print("blob   : %s (%d bytes)" % (args.output, len(out)))
    print("dirs   : %d at %.1f degree steps from %.1f degree, %d taps, %d Hz"
          % (ndirs, AZIMUTH_STEP, FIRST_AZIMUTH, args.taps, rate))
    for d in (0, 9, 18, 27, 36, 54):
        if d >= ndirs:
            continue
        base = d * RECORD_FLOATS
        left = floats[base:base + args.taps]
        right = floats[base + args.taps:base + 2 * args.taps]
        print("  %3d deg  left rms %.4f  right rms %.4f  ild %+6.2f dB"
              % (d * AZIMUTH_STEP, rms(left), rms(right),
                 20 * __import__("math").log10((rms(left) + 1e-12) / (rms(right) + 1e-12))))


if __name__ == "__main__":
    main()
