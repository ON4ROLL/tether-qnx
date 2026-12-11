#!/usr/bin/env python3
"""Generate a synthetic recording so Tether runs before any data is downloaded.

Background noise with a 10 Hz rhythm, plus two rhythmic high-amplitude bursts
standing in for seizures. This is for smoke tests only; results in the README
come from real CHB-MIT recordings (tools/prep_chbmit.py).

usage: make_synth.py out.teeg [seconds]
"""
import math
import os
import random
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from teeg import FS, NCH, write_teeg


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "data/synth.teeg"
    seconds = int(sys.argv[2]) if len(sys.argv) > 2 else 180
    seizures_s = [(60, 85), (130, 150)]
    rnd = random.Random(1)
    samples = []
    for n in range(seconds * FS):
        t = n / FS
        in_sz = any(a <= t < b for a, b in seizures_s)
        for ch in range(NCH):
            v = 20 * rnd.gauss(0, 1) + 15 * math.sin(2 * math.pi * 10 * t + ch)
            if in_sz:
                v += (180 * math.sin(2 * math.pi * 6 * t + 0.4 * ch)
                      + 90 * math.sin(2 * math.pi * 14 * t) + 60 * rnd.gauss(0, 1))
            samples.append(max(-32768, min(32767, int(v))))
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    n = write_teeg(out, samples, [(a * FS, b * FS) for a, b in seizures_s])
    print(f"wrote {out}: {n} samples ({n / FS:.0f} s), seizures at {seizures_s} s")


if __name__ == "__main__":
    main()
