#!/usr/bin/env python3
"""pic_near.py <a.ppm> <b.ppm> [share]: whether two pictures show the same
place, by the mean of each cell of 8x8 pixels; share of them (default 0.06) may
be off, for what moves and for what the HUD has for a while."""
import sys


def cells(path):
    data = open(path, 'rb').read()
    kind, size, top, pixels = data.split(b'\n', 3)
    w, h = map(int, size.split())
    out = []
    for y in range(0, h - 7, 8):
        rows = [pixels[(y + k) * w * 3:(y + k + 1) * w * 3] for k in range(0, 8, 2)]
        for x in range(0, w - 7, 8):
            part = b''.join(r[x * 3:x * 3 + 24] for r in rows)
            out.append([sum(part[c::3]) * 3 // len(part) for c in range(3)])
    return out


a, b = cells(sys.argv[1]), cells(sys.argv[2])
off = sum(max(abs(p - q) for p, q in zip(i, j)) > 24 for i, j in zip(a, b))
print('%d of %d cells differ' % (off, len(a)))
sys.exit(len(a) != len(b) or off > len(a) * float(sys.argv[3] if len(sys.argv) > 3 else 0.06))
