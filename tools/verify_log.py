#!/usr/bin/env python3
"""Check the guardian's sealed decision log. Standard library only.

Every line ends with "h": the SHA-256 of the previous line's seal followed by
the line's own text. Changing, removing or reordering any line breaks the
seals after it.

usage: verify_log.py decisions.log
"""
import hashlib
import re
import sys

FIRST = "0" * 64
LINE = re.compile(r'^(\{"n":(\d+),.*),"h":"([0-9a-f]{64})"\}$')


def verify(text):
    """Returns (entries, None) if every seal holds, or (entries, reason)."""
    prev, last_n, count = FIRST, None, 0
    for i, line in enumerate(text.splitlines(), 1):
        m = LINE.match(line)
        if not m:
            return count, f"line {i} is not a sealed entry"
        body, n, seal = m.group(1), int(m.group(2)), m.group(3)
        if last_n is not None and n != last_n + 1:
            return count, f"entry {last_n + 1} is missing (line {i})"
        if hashlib.sha256((prev + body).encode()).hexdigest() != seal:
            return count, f"entry {n} or the one before it was changed (line {i})"
        prev, last_n, count = seal, n, count + 1
    return count, None


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    with open(sys.argv[1], encoding="utf-8") as f:
        entries, problem = verify(f.read())
    print(f"{entries} sealed entries, " + ("all seals hold" if problem is None else "BROKEN: " + problem))
    sys.exit(0 if problem is None else 1)
