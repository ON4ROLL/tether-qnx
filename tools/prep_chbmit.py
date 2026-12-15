#!/usr/bin/env python3
"""Download CHB-MIT recordings that contain seizures and convert them to .teeg.

CHB-MIT Scalp EEG Database, PhysioNet (https://physionet.org/content/chbmit/1.0.0/),
Open Data Commons Attribution License v1.0. Cite: Shoeb A. (2009) and
Goldberger et al. (2000), PhysioNet.

For each seizure file this keeps 8 channels and a window around the first
seizure (10 minutes before onset to 15 minutes after the end by default), so
each output is about 6 MB and fits easily on the QEMU image.

Pure standard library: no numpy, no pyedflib.

usage: prep_chbmit.py [--patient chb01] [--count 5] [--out data] [--raw data/raw]
                      [--channels F7-T7,T7-P7,F8-T8,T8-P8,FP1-F7,P7-O1,FP2-F8,P8-O2] [--pre 600] [--post 900]
"""
import argparse
import array
import os
import re
import sys
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from teeg import FS, NCH, write_teeg

BASE = "https://physionet.org/files/chbmit/1.0.0"


def fetch(url, path):
    if os.path.exists(path) and os.path.getsize(path) > 0:
        return
    print(f"downloading {url}")
    tmp = path + ".part"
    urllib.request.urlretrieve(url, tmp)
    os.replace(tmp, path)


def parse_summary(text):
    """Return {edf_name: [(start_s, end_s), ...]} for files with seizures."""
    out, name, start = {}, None, None
    for line in text.splitlines():
        m = re.match(r"File Name:\s*(\S+)", line)
        if m:
            name = m.group(1)
            continue
        m = re.match(r"Seizure\s*\d*\s*Start Time:\s*(\d+)", line)
        if m:
            start = int(m.group(1))
            continue
        m = re.match(r"Seizure\s*\d*\s*End Time:\s*(\d+)", line)
        if m and name is not None and start is not None:
            out.setdefault(name, []).append((start, int(m.group(1))))
            start = None
    return out


def read_edf(path, want_labels, t0, t1):
    """Return {label: [microvolts]} for seconds [t0, t1) of an EDF file."""
    with open(path, "rb") as f:
        h = f.read(256)
        header_bytes = int(h[184:192])
        nrec = int(h[236:244])
        rec_dur = float(h[244:252])
        ns = int(h[252:256])
        sh = f.read(ns * 256)

        def field(offset, width, i):
            return sh[offset + i * width: offset + (i + 1) * width].decode("ascii", "replace").strip()

        off = 0
        labels = [field(off, 16, i) for i in range(ns)]; off += 16 * ns
        off += 80 * ns                                    # transducer
        dims = [field(off, 8, i) for i in range(ns)]; off += 8 * ns
        pmin = [float(field(off, 8, i)) for i in range(ns)]; off += 8 * ns
        pmax = [float(field(off, 8, i)) for i in range(ns)]; off += 8 * ns
        dmin = [float(field(off, 8, i)) for i in range(ns)]; off += 8 * ns
        dmax = [float(field(off, 8, i)) for i in range(ns)]; off += 8 * ns
        off += 80 * ns                                    # prefilter
        nsamp = [int(field(off, 8, i)) for i in range(ns)]

        idx = {}
        for want in want_labels:
            if want not in labels:
                raise ValueError(f"channel {want} not in {path}: {labels}")
            idx[want] = labels.index(want)                # first match wins
        for want, i in idx.items():
            if round(nsamp[i] / rec_dur) != FS:
                raise ValueError(f"{want} is {nsamp[i] / rec_dur} Hz, expected {FS}")

        rec_bytes = 2 * sum(nsamp)
        starts = [2 * sum(nsamp[:i]) for i in range(ns)]
        r0 = max(0, int(t0 / rec_dur))
        r1 = min(nrec, int(-(-t1 // rec_dur)))
        out = {w: [] for w in want_labels}
        f.seek(header_bytes + r0 * rec_bytes)
        for _ in range(r0, r1):
            rec = f.read(rec_bytes)
            if len(rec) < rec_bytes:
                break
            for want, i in idx.items():
                a = array.array("h")
                a.frombytes(rec[starts[i]: starts[i] + 2 * nsamp[i]])
                if sys.byteorder != "little":
                    a.byteswap()
                gain = (pmax[i] - pmin[i]) / (dmax[i] - dmin[i])
                scale = 1000.0 if dims[i].lower() == "mv" else 1.0   # to microvolts
                out[want].extend(((d - dmin[i]) * gain + pmin[i]) * scale for d in a)
        return out, r0 * rec_dur


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--patient", default="chb01")
    ap.add_argument("--count", type=int, default=5)
    ap.add_argument("--out", default="data")
    ap.add_argument("--raw", default="data/raw")
    ap.add_argument("--channels", default="F7-T7,T7-P7,F8-T8,T8-P8,FP1-F7,P7-O1,FP2-F8,P8-O2")
    ap.add_argument("--pre", type=int, default=600)
    ap.add_argument("--post", type=int, default=900)
    args = ap.parse_args()

    channels = args.channels.split(",")
    if len(channels) != NCH:
        sys.exit(f"need exactly {NCH} channels")
    os.makedirs(args.raw, exist_ok=True)
    os.makedirs(args.out, exist_ok=True)

    summary_path = os.path.join(args.raw, f"{args.patient}-summary.txt")
    fetch(f"{BASE}/{args.patient}/{args.patient}-summary.txt", summary_path)
    with open(summary_path, encoding="utf-8", errors="replace") as f:
        seizures = parse_summary(f.read())
    if not seizures:
        sys.exit("no seizures found in the summary file")

    for name in sorted(seizures)[: args.count]:
        edf = os.path.join(args.raw, name)
        fetch(f"{BASE}/{args.patient}/{name}", edf)
        first_start, first_end = seizures[name][0]
        t0 = max(0, first_start - args.pre)
        t1 = first_end + args.post
        data, real_t0 = read_edf(edf, channels, t0, t1)
        n = min(len(v) for v in data.values())
        flat = []
        for k in range(n):
            for ch in channels:
                flat.append(max(-32768, min(32767, int(round(data[ch][k])))))
        marks = []
        for s, e in seizures[name]:
            a, b = int((s - real_t0) * FS), int((e - real_t0) * FS)
            if 0 <= a < n:
                marks.append((a, min(b, n)))
        out = os.path.join(args.out, name.replace(".edf", ".teeg"))
        write_teeg(out, flat, marks)
        print(f"wrote {out}: {n / FS:.0f} s from t={real_t0:.0f} s, "
              f"seizure at {[(a // FS, b // FS) for a, b in marks]} s into the clip")


if __name__ == "__main__":
    main()
