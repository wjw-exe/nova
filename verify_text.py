#!/usr/bin/env python3
"""Confirm that given strings really are on the screen.

Instead of trying to recognise unknown text (which needs exact glyph
alignment), this renders each expected string with the very font table
the kernel uses and looks for that bitmap on screen.  A hit is proof
that the kernel drew those exact characters.

Usage:
    python3 tools/verify_text.py shot.ppm "主题" "入门指南" ...
"""
import os
import re
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..")
ASCII_W = 8


def load_table():
    src = open(os.path.join(ROOT, "kernel", "font_cjk_data.c")).read()
    m = re.search(r"const uint16_t cjk_codes\[\d+\] = \{(.*?)\};", src, re.S)
    codes = [int(v, 16) for v in re.findall(r"0x([0-9A-Fa-f]{4})", m.group(1))]
    m = re.search(r"const uint8_t cjk_bits\[\d+\]\[32\] = \{\n(.*?)\n\};", src, re.S)
    lines = [l for l in m.group(1).split("\n") if re.search(r"0x[0-9A-Fa-f]{2}", l)]
    T = np.zeros((len(lines), 16, 16), dtype=np.uint8)
    for i, l in enumerate(lines):
        v = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", l)][:32]
        T[i] = np.unpackbits(np.array(v, dtype=np.uint8)).reshape(16, 16)
    return {c: T[i] for i, c in enumerate(codes)}


def load_ascii():
    """The 8x16 table the kernel uses for ASCII, from font_data.c."""
    src = open(os.path.join(ROOT, "kernel", "font_data.c")).read()
    m = re.search(r"font_regular\[\d+\]\[16\] = \{(.*?)\n\};", src, re.S)
    if not m:
        return None
    # One glyph per line, 16 bytes per line; there are no braces per row.
    vals = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", m.group(1))]
    out = []
    for i in range(0, len(vals) - 15, 16):
        v = vals[i:i + 16]
        bits = np.zeros((16, 8), dtype=np.uint8)
        for y in range(16):
            for x in range(8):
                bits[y, x] = (v[y] >> (7 - x)) & 1
        out.append(bits)
    return out


def load_ppm(path):
    d = open(path, "rb").read()
    i, vals = 0, []
    while len(vals) < 4:
        while d[i] in b" \t\r\n":
            i += 1
        if d[i:i + 1] == b"#":
            while d[i:i + 1] != b"\n":
                i += 1
            continue
        st = i
        while d[i] not in b" \t\r\n":
            i += 1
        vals.append(d[st:i])
    i += 1
    return int(vals[1]), int(vals[2]), d[i:]


def main():
    path = sys.argv[1]
    want = sys.argv[2:]
    W, H, px = load_ppm(path)
    arr = np.frombuffer(px, dtype=np.uint8, count=W * H * 3).reshape(H, W, 3)
    lum = arr.astype(np.int16).mean(axis=2)
    bw = (lum > 100)

    cjk = load_table()
    asc = load_ascii()

    for s in want:
        tiles = []
        ok = True
        for ch in s:
            cp = ord(ch)
            if cp < 128:
                if not asc or cp >= len(asc):
                    ok = False
                    break
                tiles.append((asc[cp], ASCII_W))
            elif cp in cjk:
                tiles.append((cjk[cp], 16))
            else:
                ok = False
                break
        if not ok or not tiles:
            print("  %-14s SKIP (glyph unavailable)" % s)
            continue

        total_w = sum(w for (_, w) in tiles)
        Ht = 16
        pat = np.zeros((Ht, total_w), dtype=bool)
        x = 0
        for (g, w) in tiles:
            pat[:, x:x + w] = g.astype(bool)
            x += w

        ph, pw = pat.shape
        best = None
        for y in range(0, H - ph):
            strip = bw[y:y + ph, 0:W - pw]
            if not strip.any():
                continue
            win = np.lib.stride_tricks.sliding_window_view(strip, (ph, pw))
            diff = (win ^ pat).sum(axis=(2, 3))
            idx = int(diff.argmin())
            if best is None or diff.flat[idx] < best[0]:
                best = (int(diff.flat[idx]), y, idx)
        if best and best[0] <= pat.size * 0.02:
            print("  %-14s FOUND  at (%d,%d)  mismatched px: %d/%d"
                  % (s, best[2], best[1], best[0], pat.size))
        else:
            print("  %-14s NOT FOUND  (best mismatch %s)"
                  % (s, best[0] if best else "n/a"))


if __name__ == "__main__":
    main()
