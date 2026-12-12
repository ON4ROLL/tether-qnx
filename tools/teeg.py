"""Reader/writer for Tether's .teeg recording format (see common/tether.h)."""
import array
import struct
import sys

MAGIC = 0x47454554
FS = 256
NCH = 8
MAX_SZ = 8


def write_teeg(path, samples, seizures):
    """samples: flat list of int16 microvolts, interleaved by channel.
    seizures: list of (start_sample, end_sample)."""
    nsamples = len(samples) // NCH
    seizures = list(seizures)[:MAX_SZ]
    with open(path, "wb") as f:
        f.write(struct.pack("<5I", MAGIC, FS, NCH, nsamples, len(seizures)))
        for i in range(MAX_SZ):
            s, e = seizures[i] if i < len(seizures) else (0, 0)
            f.write(struct.pack("<2I", s, e))
        a = array.array("h", samples)
        if sys.byteorder != "little":
            a.byteswap()
        a.tofile(f)
    return nsamples


def read_teeg(path):
    with open(path, "rb") as f:
        magic, fs, nch, nsamples, nsz = struct.unpack("<5I", f.read(20))
        if magic != MAGIC:
            raise ValueError("not a TEEG file: " + path)
        sz = [struct.unpack("<2I", f.read(8)) for _ in range(MAX_SZ)][:nsz]
        a = array.array("h")
        a.frombytes(f.read(nsamples * nch * 2))
        if sys.byteorder != "little":
            a.byteswap()
    return fs, nch, list(a), sz
