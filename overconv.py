#!/usr/bin/env python3
"""The game over picture, for the end of JOE2L1.DAT.

The 320x240 picture is scaled to 128x96 and cut into bands of BAND_H rows.
Each band gets its own 16 colours (k-means over its pixels, Floyd-Steinberg
dithered), so the picture keeps far more than 16 colours overall. The game
loads one band at a time into CHGfx's 4 bpp framebuffer, sets that band's
palette and sends just those rows to the panel, which keeps them.

Each band: 16 x RGB565 (little-endian), then BAND_H rows of 64 bytes
(4 bpp, even x in the low nibble).

  overconv.py art/gameoverscreen.bmp [preview.png]
"""
import sys, os
import numpy as np
from PIL import Image
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import titleconv

W, H, BAND_H = 128, 96, 4
BAND_BYTES = 32 + BAND_H * W // 2

def to565(c): r, g, b = (int(v) for v in c); return (r >> 3) << 11 | (g >> 2) << 5 | (b >> 3)
def from565(v): return ((v >> 11) * 255 // 31, (v >> 5 & 63) * 255 // 63, (v & 31) * 255 // 31)

def kmeans(px, k, iters=20):
    u = np.unique(px, axis=0)
    if len(u) <= k: return u
    cen = u[np.linspace(0, len(u) - 1, k).astype(int)].astype(np.float32)
    for _ in range(iters):
        lab = ((px[:, None] - cen[None]) ** 2).sum(2).argmin(1)
        for i in range(k):
            m = px[lab == i]
            if len(m): cen[i] = m.mean(0)
    return cen

def build(path):
    src = titleconv.load(path).resize((W, H), Image.LANCZOS)
    a = np.asarray(src, np.float32)
    out, prev = bytearray(), np.zeros((H, W, 3), np.uint8)
    for y0 in range(0, H, BAND_H):
        band = a[y0:y0 + BAND_H].copy()
        pal = [from565(to565(c)) for c in kmeans(band.reshape(-1, 3), 16)]
        pal += [(0, 0, 0)] * (16 - len(pal))
        p = np.array(pal, np.float32)
        idx = np.zeros((BAND_H, W), np.uint8)
        for y in range(BAND_H):                       # Floyd-Steinberg within the band
            for x in range(W):
                old = band[y, x]
                i = int(((p - old) ** 2).sum(1).argmin()); idx[y, x] = i
                e = old - p[i]
                if x + 1 < W: band[y, x + 1] += e * 7 / 16
                if y + 1 < BAND_H:
                    if x: band[y + 1, x - 1] += e * 3 / 16
                    band[y + 1, x] += e * 5 / 16
                    if x + 1 < W: band[y + 1, x + 1] += e / 16
        for c in pal: out += to565(c).to_bytes(2, 'little')
        for y in range(BAND_H):
            out += bytes(idx[y, x] | idx[y, x + 1] << 4 for x in range(0, W, 2))
        prev[y0:y0 + BAND_H] = np.array(pal, np.uint8)[idx]
    assert len(out) == (H // BAND_H) * BAND_BYTES
    return bytes(out), Image.fromarray(prev)

if __name__ == '__main__':
    data, prev = build(sys.argv[1])
    print(len(data), 'bytes')
    if len(sys.argv) > 2: prev.resize((W * 3, H * 3), Image.NEAREST).save(sys.argv[2])
