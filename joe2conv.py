#!/usr/bin/env python3
"""Joe 2 -> CHGame converter (level 1, drawn at 50%).

Reads the Pokitto/Pico SD files and sprites.h and writes:
  <sdout>/JOE2L1.DAT   map (column-major) + 4x4 tiles (the 8x8 tiles halved)
  <sketch>/assets.h    master palette, sprites, collision masks, item list

Everything in the world is halved with a 2x2 box filter (a pixel is kept
when at least 2 of its 4 source pixels are); the colours that makes are
reduced to one 256-entry palette with a weighted k-means. The HUD keeps the
full-size gem, letters and heart.

usage: joe2conv.py <joe2 sd folder> <sprites.h> <sketch dir> <sd out dir> [--sheet=edited.png]

Without --sheet it also writes art/sprites_half.png (and a labelled
art/sprites_half_preview.png) beside the sketch folder: the half-size world
sprites, to redraw and feed back with --sheet=. Layout: tools/sheet.py.
"""
import struct, sys, os, math, collections
import numpy as np
sys.path.insert(0, os.path.dirname(__file__))
from spriteparse import parse
import sheet

args = [a for a in sys.argv[1:] if not a.startswith('--sheet=')]
SHEET = next((a[8:] for a in sys.argv[1:] if a.startswith('--sheet=')), None)
SRC, SPRITES_H, SKETCH, SDOUT = args[:4]
LEVEL = 1

def rgb(c):  return ((c >> 11) << 3 | (c >> 13), ((c >> 5) & 63) << 2 | ((c >> 9) & 3), (c & 31) << 3 | ((c >> 2) & 7))
def to565(r, g, b): return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)

def unpack(fr, bpp):
    """original sprite frame [w,h,data...] -> (w,h,[pixels]); MSB-first packing"""
    w, h, data = fr[0], fr[1], fr[2:]
    per = 8 // bpp; rb = (w * bpp + 7) // 8; out = []
    for y in range(h):
        for x in range(w):
            k = y * rb + x // per
            b = data[k] if k < len(data) else 0
            out.append((b >> ((per - 1 - x % per) * bpp)) & ((1 << bpp) - 1))
    return w, h, out

def pack(w, h, px, bpp):
    per = 8 // bpp; rb = (w * bpp + 7) // 8; out = bytearray(rb * h)
    for y in range(h):
        for x in range(w):
            out[y * rb + x // per] |= (px[y * w + x] & ((1 << bpp) - 1)) << ((per - 1 - x % per) * bpp)
    return bytes(out)

def half(w, h, px):
    """2x2 box filter of an RGB image (None = transparent)"""
    out = []
    for y in range(0, h - 1, 2):
        for x in range(0, w - 1, 2):
            q = [px[(y + j) * w + x + i] for j in (0, 1) for i in (0, 1)]
            q = [c for c in q if c is not None]
            out.append(None if len(q) < 2 else tuple(sum(c[k] for c in q) // len(q) for k in range(3)))
    return w // 2, h // 2, out

def half_vals(w, h, px):
    """2x2 average of small integers (0 = transparent), for the door's bands"""
    out = []
    for y in range(0, h - 1, 2):
        for x in range(0, w - 1, 2):
            q = [px[(y + j) * w + x + i] for j in (0, 1) for i in (0, 1)]
            q = [v for v in q if v]
            out.append(0 if len(q) < 2 else round(sum(q) / len(q)))
    return w // 2, h // 2, out

def half_bits(w, h, px):
    out = []
    for y in range(0, h - 1, 2):
        for x in range(0, w - 1, 2):
            out.append(1 if any(px[(y + j) * w + x + i] for j in (0, 1) for i in (0, 1)) else 0)
    return w // 2, h // 2, out

# ---------------------------------------------------------------- colour bookkeeping
# Images are kept as RGB until every colour is known, then indexed.
uses = {0: collections.Counter(), 1: collections.Counter()}     # class (1 = greys with the world) -> colour -> weight
def note(px, desat):
    for c in px:
        if c is not None: uses[desat][c] += 1
    return px

SKY = rgb(to565(120, 196, 248))
WHITE, BLACK = (255, 255, 255), (0, 0, 0)

# ---------------------------------------------------------------- level data
d = open(os.path.join(SRC, '%02ddata.bin' % LEVEL), 'rb').read()
lvpal = struct.unpack('<256H', d[:512])
toff = struct.unpack('<H', d[512:514])[0]
tiles = d[514:514 + toff]
coll = d[514 + toff:]
m = open(os.path.join(SRC, '%02d.bin' % LEVEL), 'rb').read()
W, H = struct.unpack('<HH', m[:4])
ent = list(struct.unpack('<%dH' % (W * H), m[4:4 + W * H * 2]))
assert H <= 64

order = {}
for x in range(W):
    for y in range(H):
        t = ent[y * W + x] & 1023
        if t not in order: order[t] = len(order)
NT = len(order)
assert NT <= 1023
tile_rgb = [None] * NT
for old, new in order.items():
    px = [None if v == 0 else rgb(lvpal[v]) for v in tiles[old * 64:old * 64 + 64]]
    tile_rgb[new] = note(half(8, 8, px)[2], 1)

col_out = bytearray()
for x in range(W):
    for y in range(H):
        e = ent[y * W + x]
        col_out += struct.pack('<H', (e & 0xFC00) | order[e & 1023])

colVal = [0] * 32; colMask = [[0] * 8 for _ in range(32)]
for k in range(min(32, len(coll) // 64)):
    blk = coll[k * 64:k * 64 + 64]
    vals = set(blk) - {0}
    assert len(vals) <= 1, (k, vals)
    if vals:
        colVal[k] = vals.pop()
        for y in range(8):
            colMask[k][y] = sum(1 << x for x in range(8) if blk[y * 8 + x])

tileType = [(ent[x] >> 10) & 31 for x in range(20)]
items = []; doors = []; start = (0, 0); letters = 0
KIND_GEM_R, KIND_GEM_G, KIND_GEM_B, KIND_KEITH, KIND_TOM, KIND_BIRD, KIND_BEE, KIND_BONUS, KIND_LETTER = range(9)
for y in range(2, H):
    for x in range(W):
        tl = (ent[y * W + x] >> 10) & 31
        if tl == 0: continue
        if tl == tileType[3]: start = (x * 8, y * 8)
        elif tl == tileType[4]: items.append(((x - 1) * 8, y * 8, KIND_GEM_R, 0))
        elif tl == tileType[5]: items.append(((x - 1) * 8, y * 8, KIND_GEM_G, 0))
        elif tl == tileType[6]: items.append(((x - 1) * 8, y * 8, KIND_GEM_B, 0))
        elif tl == tileType[7]: items.append(((x - 1) * 8, y * 8 + 2, KIND_KEITH, 0))
        elif tl == tileType[8]: items.append(((x - 1) * 8, y * 8 + 2, KIND_TOM, 0))
        elif tl == tileType[9]: items.append(((x - 1) * 8, y * 8 + 2, KIND_BIRD, 0))
        elif tl == tileType[14]: items.append(((x - 1) * 8, y * 8 + 2, KIND_BEE, 0))
        elif tl == tileType[11]: doors.append((x * 8, y * 8))
        elif tl == tileType[12]: items.append(((x - 1) * 8, y * 8, KIND_BONUS, 0))
        elif tl == tileType[13]:
            items.append(((x - 1) * 8, y * 8, KIND_LETTER, letters)); letters += 1
items.sort(key=lambda it: (it[1], it[0]))

# ---------------------------------------------------------------- sprites
S = parse(SPRITES_H)
rgb_sets = []      # (name, w, h, frames [rgb lists], desat): 8 bpp, master indices
raw_sets = []      # (name, w, h, bpp, n, bytes): already packed
remaps = []        # (name, [16 rgb or None], desat)

def frames_rgb(frames, bpp, pal):
    out = []
    for fr in frames:
        w, h, px = unpack(fr, bpp)
        out.append((w, h, [None if v == 0 else rgb(pal[v]) for v in px]))
    return out

# world sprites, halved (or taken from an edited sheet: --sheet)
rainbow = []
for i in range(15):
    a = i / 15 * 2 * math.pi
    rainbow.append(tuple(int(127.5 + 127.5 * math.cos(a + k)) for k in (0, 2.094, 4.189)))

def halved(frames): return [half(w, h, px)[2] for w, h, px in frames]
world = {}
world['PLAYER'] = halved(frames_rgb(S['player_sprite'][1], 8, S['player_sprite_pal'][1]))
gp = S['gem_pal'][1]
gold = [(0, 0, 0), (24, 16, 0), (216, 152, 0), (248, 212, 40), (255, 255, 255), (200, 200, 160)]
for name, cols in zip(('GEM_R', 'GEM_G', 'GEM_B', 'GEM_GOLD'), [[rgb(gp[k + i]) for i in range(6)] for k in (0, 6, 12)] + [gold]):
    fr = []
    for f in S['gem'][1]:
        w, h, px = unpack(f, 4)
        fr.append((w, h, [None if v == 0 else cols[v] for v in px]))
    world[name] = halved(fr)
en = []
for i in range(1, 5): en += frames_rgb(S['enemy%d' % i][1], 8, lvpal)
world['ENEMIES'] = [[None] * 8 + f for f in halved(en)]   # the sheet's cells are 8x9
world['LETTERS'] = halved(frames_rgb(S['big_letter'][1], 4, S['big_letter_pal'][1]))
w, h, px = unpack(S['sprite_door'][1], 8)
world['DOOR'] = [half_vals(w, h, [0 if v == 0 else 1 + (v * 15) // 256 for v in px])[2]]
world['STARS'] = [half_bits(*unpack(f, 1))[2] for f in S['stars'][1]]

sheet_out = os.path.join(os.path.dirname(os.path.abspath(SKETCH)), 'art', 'sprites_half.png')
os.makedirs(os.path.dirname(sheet_out), exist_ok=True)
if SHEET:
    world = sheet.load(SHEET, rainbow)
    print('sprites from', SHEET)
else:
    sheet.export(sheet_out, world, rainbow, sheet_out.replace('.png', '_preview.png'))
    print('wrote', sheet_out)

for name in ('PLAYER', 'ENEMIES', 'LETTERS'):
    ds = 0 if name == 'LETTERS' else 1
    for f in world[name]: note(f, ds)
    sz = 8
    if name == 'PLAYER':               # the sheet's 12x12 cell (an 8x8 halved original is padded)
        world[name] = [sheet.pad_player(f) for f in world[name]]
        sz = 12
    rgb_sets.append((name, sz, 9 if name == 'ENEMIES' else sz, world[name], ds))
gems = world['GEM_R'] + world['GEM_G'] + world['GEM_B'] + world['GEM_GOLD']
for f in gems: note(f, 0)
rgb_sets.append(('GEMS', 8, 8, gems, 0))
raw_sets.append(('DOOR', 16, 21, 4, 1, pack(16, 21, world['DOOR'][0], 4)))

# the opening scene: overlays on the game's own Joe (12x12 cells, 1 bpp).
# Grampa: white eyebrows and moustache on walk frames 0-3; sleeping Joe: lids.
def _eyes(f):
    lum = lambda c: (c[0] ** 2 * .299 + c[1] ** 2 * .587 + c[2] ** 2 * .114) ** .5
    dark = lambda c: c is not None and lum(c) < 60
    return [(x, y) for y in range(1, 11) for x in range(1, 11)
            if dark(f[y * 12 + x]) and f[y * 12 + x - 1] is not None and not dark(f[y * 12 + x - 1])
            and f[y * 12 + x + 1] is not None and not dark(f[y * 12 + x + 1])]
def _body(f, px):
    return lambda x, y: f[y * 12 + x] is not None and (x, y) not in px and \
        (f[y * 12 + x][0] ** 2 * .299 + f[y * 12 + x][1] ** 2 * .587 + f[y * 12 + x][2] ** 2 * .114) ** .5 >= 60
grampa_fx = []
for fi in range(4):
    f = world['PLAYER'][fi]; ey = _eyes(f); bits = [0] * 144
    if ey:
        x0, x1, y = min(x for x, _ in ey), max(x for x, _ in ey), ey[0][1]
        ok = _body(f, ey)
        for x in range(x0 - 1, x1 + 2):
            if ok(x, y - 1): bits[(y - 1) * 12 + x] = 1
        for x in range(x0, x1 + 1):
            if ok(x, y + 1): bits[(y + 1) * 12 + x] = 1
    grampa_fx.append(pack(12, 12, bits, 1))
raw_sets.append(('GRAMPA_FX', 12, 12, 1, 4, b''.join(grampa_fx)))
_f0 = world['PLAYER'][0]; _ey = _eyes(_f0)
raw_sets.append(('JOE_LIDS', 12, 12, 1, 1, pack(12, 12, [1 if (i % 12, i // 12) in _ey else 0 for i in range(144)], 1)))
JOE_LID_RGB = _f0[_ey[0][1] * 12 + _ey[0][0] - 1]
raw_sets.append(('STARS', 12, 5, 1, len(world['STARS']), b''.join(pack(12, 5, f, 1) for f in world['STARS'])))

# HUD sprites, full size, 4 bpp + remap
def hud4(name, frames, bpp, pal):
    used = []
    pxs = []
    for fr in frames:
        w, h, px = unpack(fr, bpp)
        pxs.append(px)
        for v in px:
            if v and v not in used: used.append(v)
    assert len(used) <= 15
    loc = {v: i + 1 for i, v in enumerate(used)}
    raw_sets.append((name, w, h, 4, len(frames), b''.join(pack(w, h, [loc.get(v, 0) for v in px], 4) for px in pxs)))
    rm = [None] + [rgb(pal[v]) for v in used]
    note(rm, 0)
    remaps.append((name, rm + [None] * (16 - len(rm)), 0))
w, h, _ = unpack(S['gem'][1][0], 4)
raw_sets.append(('GEM', w, h, 4, len(S['gem'][1]), b''.join(pack(*unpack(fr, 4)[:2], unpack(fr, 4)[2], 4) for fr in S['gem'][1])))
rm = [None] + [rgb(gp[i]) for i in range(1, 6)]
note(rm, 0)
remaps.append(('GEM_R', rm + [None] * 10, 0))
hud4('LETTER', S['big_letter'][1], 4, S['big_letter_pal'][1])
hud4('HEART', S['heart'][1], 4, S['heart_pal'][1])

FONT = {
 '0': '111101101101111', '1': '010110010010111', '2': '111001111100111', '3': '111001111001111',
 '4': '101101111001001', '5': '111100111001111', '6': '111100111101111', '7': '111001010010010',
 '8': '111101111101111', '9': '111101111001111', '/': '001001010100100', 'x': '000101010101000',
 'A': '010101111101101', 'B': '110101110101110', 'C': '011100100100011', 'D': '110101101101110',
 'E': '111100110100111', 'F': '111100110100100', 'G': '011100101101011', 'H': '101101111101101',
 'I': '111010010010111', 'J': '001001001101010', 'K': '101101110101101', 'L': '100100100100111',
 'M': '101111111101101', 'N': '110101101101101', 'O': '010101101101010', 'P': '110101110100100',
 'R': '110101110101101', 'S': '011100010001110', 'T': '111010010010010', 'U': '101101101101111',
 'V': '101101101101010', 'W': '101101111111101', 'Y': '101101010010010', '!': '010010010000010',
 '-': '000000111000000', '.': '000000000000010', '%': '101001010100101', ':': '000010000010000',
 # for the opening scene
 '?': '110001010000010', "'": '010010000000000', '"': '101101000000000', ',': '000000000010100',
 'Q': '010101101110011', 'Z': '111001010100111',
}
font_chars = ''.join(FONT)
raw_sets.append(('FONT', 3, 5, 1, len(FONT), b''.join(pack(3, 5, [int(c) for c in FONT[k]], 1) for k in font_chars)))

# ---------------------------------------------------------------- palette
# fixed entries first: sky (index 0), white, black, the door's rainbow
master = [(SKY, 1), (WHITE, 0), (BLACK, 0)] + [(c, 0) for c in rainbow]
fixed = {(c, ds): i for i, (c, ds) in enumerate(master)}
budget = 256 - len(master)
cls = {k: [c for c in uses[k] if (c, k) not in fixed] for k in (0, 1)}
total = len(cls[0]) + len(cls[1])
lookup = dict(fixed)

def kmeans(cols, weights, k):
    X = np.array(cols, float); wts = np.array(weights, float)
    if len(cols) <= k: return cols, list(range(len(cols)))
    idx = np.argsort(-wts)
    C = [X[idx[0]]]                       # farthest-point start, weighted
    dmin = ((X - C[0]) ** 2).sum(1)
    for _ in range(k - 1):
        j = int(np.argmax(dmin * np.sqrt(wts)))
        C.append(X[j]); dmin = np.minimum(dmin, ((X - X[j]) ** 2).sum(1))
    C = np.array(C)
    for _ in range(25):
        lab = ((X[:, None, :] - C[None]) ** 2).sum(2).argmin(1)
        for j in range(k):
            sel = lab == j
            if sel.any(): C[j] = (X[sel] * wts[sel, None]).sum(0) / wts[sel].sum()
    lab = ((X[:, None, :] - C[None]) ** 2).sum(2).argmin(1)
    return [tuple(int(round(v)) for v in c) for c in C], list(lab)

if total <= budget:
    for k in (0, 1):
        for c in cls[k]:
            lookup[(c, k)] = len(master); master.append((c, k))
else:
    k1 = max(16, round(budget * len(cls[1]) / total)); k0 = budget - k1
    for k, kk in ((0, k0), (1, k1)):
        cents, lab = kmeans(cls[k], [uses[k][c] for c in cls[k]], kk)
        base = len(master)
        master += [(c, k) for c in cents]
        for c, l in zip(cls[k], lab): lookup[(c, k)] = base + l
assert len(master) <= 256

def ix(c, ds):
    return 0 if c is None else lookup[(c, ds)]

# ---------------------------------------------------------------- outputs
tile_out = b''.join(bytes(ix(c, 1) for c in t) for t in tile_rgb)
mapBlocks = (len(col_out) + 511) // 512
tileBlk = 1 + mapBlocks
hdr = struct.pack('<4sHHHHH', b'JOE2', W, H, NT, tileBlk, 4).ljust(512, b'\0')
os.makedirs(SDOUT, exist_ok=True)
# the game over picture (tools/overconv.py) after the tiles, on a block boundary
import overconv
OVER_BMP = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'art', 'gameoverscreen.bmp')
over, _ = overconv.build(OVER_BMP)
body = hdr + bytes(col_out).ljust(mapBlocks * 512, b'\0') + tile_out
overBlk = (len(body) + 511) // 512
# then the opening scene (tools/introconv.py), on a block boundary too
import introconv
intro, introDefs, introChars, _ = introconv.build()
body = body.ljust(overBlk * 512, b'\0') + over
introBlk = (len(body) + 511) // 512
open(os.path.join(SDOUT, 'JOE2L1.DAT'), 'wb').write(body.ljust(introBlk * 512, b'\0') + intro)

grey = []
for c, ds in master:
    r, g, b = c
    grey.append(min(255, int(math.sqrt(r * r * .299 + g * g * .587 + b * b * .114))))

def arr(name, typ, vals, per=16):
    s = 'static const %s %s[%d] = {\n' % (typ, name, len(vals))
    for i in range(0, len(vals), per):
        s += '  ' + ','.join(str(v) for v in vals[i:i + per]) + ',\n'
    return s + '};\n'

o = ['// Generated by tools/joe2conv.py - do not edit.', '#pragma once', '#include <stdint.h>', '']
o.append('#define MAP_W %d\n#define MAP_H %d\n#define NUM_TILES %d\n#define TILE_BLK %d' % (W, H, NT, tileBlk))
o.append('#define START_X %d\n#define START_Y %d\n#define NUM_ITEMS %d\n#define NUM_DOORS %d' % (start[0], start[1], len(items), len(doors)))
o.append('#define NUM_COLOURS %d\n#define C_WHITE 1\n#define C_BLACK 2\n' % len(master))
o.append(arr('MASTER565', 'uint16_t', [to565(*c) for c, _ in master], 12))
o.append(arr('MASTER_GREY', 'uint8_t', grey))
o.append(arr('MASTER_DESAT', 'uint8_t', [sum(master[i + k][1] << k for k in range(8) if i + k < len(master)) for i in range(0, len(master), 8)]))
o.append(arr('RAINBOW', 'uint8_t', [ix(c, 0) for c in rainbow]))
# sky: a Donkey Kong Country style gradient down the level (one colour per
# 8 half-size rows), and a 64-colour plasma cycle for when every gem is in
SKY_BANDS = (H * 4 + 7) // 8
keys = [(0.0, (16, 32, 104)), (0.35, (48, 104, 200)), (0.7, (136, 192, 248)), (1.0, (248, 220, 176))]
sky = []
for b in range(SKY_BANDS):
    t = b / max(1, SKY_BANDS - 1)
    for (t0, c0), (t1, c1) in zip(keys, keys[1:]):
        if t0 <= t <= t1:
            u = (t - t0) / (t1 - t0); sky.append(tuple(int(c0[k] + (c1[k] - c0[k]) * u) for k in range(3))); break
o.append('#define SKY_BANDS %d' % SKY_BANDS)
o.append('#define OVER_BLK %d\n#define OVER_H %d\n#define OVER_BAND_H %d\n#define OVER_BAND_BYTES %d' % (overBlk, overconv.H, overconv.BAND_H, overconv.BAND_BYTES))
o.append('#define INTRO_BLK %d\n#define JOE_LID %d' % (introBlk, ix(JOE_LID_RGB, 1)))
o += ['#define %s %d' % kv for kv in introDefs.items()]
assert not (introChars - set(font_chars) - {' '}), introChars - set(font_chars)
o.append(arr('SKY_RGB', 'uint8_t', [v for c in sky for v in c], 12))
o.append(arr('SKY_GREY', 'uint8_t', [min(255, int(math.sqrt(r * r * .299 + g * g * .587 + b * b * .114))) for r, g, b in sky]))
plasma = []
for i in range(64):
    a = i / 64 * 2 * math.pi
    r = 0.5 + 0.5 * math.sin(a); g = 0.5 + 0.5 * math.sin(a + 2.1); bb = 0.5 + 0.5 * math.sin(a + 4.2)
    plasma.append(to565(int(40 + 200 * r), int(40 + 200 * g), int(40 + 200 * bb)))
o.append(arr('PLASMA565', 'uint16_t', plasma, 12))
o.append(arr('COL_VAL', 'uint8_t', colVal))
o.append(arr('COL_MASK', 'uint8_t', [b for row in colMask for b in row]))
o.append('struct ItemDef { int16_t x, y; uint8_t kind, arg; };')
o.append('enum { KIND_GEM_R, KIND_GEM_G, KIND_GEM_B, KIND_KEITH, KIND_TOM, KIND_BIRD, KIND_BEE, KIND_BONUS, KIND_LETTER };')
o.append('static const ItemDef ITEM_DEFS[%d] = {' % max(1, len(items)))
o.append(','.join('{%d,%d,%d,%d}' % it for it in items) + '};')
o.append('static const int16_t DOOR_XY[%d][2] = {%s};' % (max(1, len(doors)), ','.join('{%d,%d}' % dd for dd in doors) or '{0,0}'))
o.append('static const char FONT_CHARS[] = "%s";\n' % font_chars.replace('\\', '\\\\').replace('"', '\\"'))
o.append('struct SprSet { uint8_t w, h, bpp, frames; uint16_t frameBytes; const uint8_t *data; };')
total_b = 0
def emit(name, w, h, bpp, n, data):
    global total_b
    fb = ((w * bpp + 7) // 8) * h
    assert fb * n == len(data), name
    total_b += len(data)
    o.append(arr('SPR_%s_DATA' % name, 'uint8_t', list(data), 32))
    o.append('static const SprSet SPR_%s = {%d,%d,%d,%d,%d,SPR_%s_DATA};' % (name, w, h, bpp, n, fb, name))
for name, w, h, frames, ds in rgb_sets:
    emit(name, w, h, 8, len(frames), b''.join(bytes(ix(c, ds) for c in f) for f in frames))
for name, w, h, bpp, n, data in raw_sets:
    emit(name, w, h, bpp, n, data)
for name, rm, ds in remaps:
    o.append(arr('RM_%s' % name, 'uint8_t', [ix(c, ds) for c in rm]))
o.append(arr('RM_STARS', 'uint8_t', [0, 1] + [0] * 14))
open(os.path.join(SKETCH, 'assets.h'), 'w').write('\n'.join(o) + '\n')

print('map %dx%d, %d tiles (4x4), %d colours (from %d), %d items, %d doors, start %s' %
      (W, H, NT, len(master), total + len(fixed), len(items), len(doors), start))
print('sprite bytes %d' % total_b)
