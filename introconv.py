#!/usr/bin/env python3
"""The opening scene's data, for the end of JOE2L1.DAT (after the game over
picture). From art/opening_scene_mockup.html's grey backdrop
(art/intro_bg_grey.png) and the script below. The characters are the game's
own sprites, drawn over it by the game's renderer.

The backdrop (and the dialogue box, drawn into it) uses one 16-colour
palette, all greys (the world has lost its colour) plus a blue for the A button:
  0 black, 1-13 greys (dark to light), 14 blue, 15 white

Layout (offsets from the start of INTRO_BLK):
  0     palette, 16 x RGB565
  32    backdrop, 128 x BG_H, 4 bpp rows of 64 bytes (even x in the low nibble)
  ...   script, BEAT_BYTES per beat: who, act, length, text (pre-wrapped, '\\n')

"""
import os, sys
import numpy as np
from PIL import Image
HERE = os.path.dirname(os.path.abspath(__file__))
ART = os.path.join(HERE, '..', 'art')
sys.path.insert(0, HERE)
import sheet

W, BG_H, BG_Y = 128, 120, 4
TRANSP, BLUE, WHITE = 14, 14, 15
COLS, BEAT_BYTES = 29, 96

# who: 0 none, 1 Grampa, 2 Joe
WALK_IN, WAKE, LOOK, FACE_YOU, WAIT_A, CHEER, CHEER_ALT, FACE_GRAMPA, FINALE = range(1, 10)
G, J = 1, 2
SCRIPT = [
    (0, WALK_IN, ''),
    (G, 0, 'Joe! Wake up!'),
    (J, 0, 'Five more minutes...'),
    (G, 0, "It's time, Joe. The caves have their colour back..."),
    (G, 0, 'Now the rest of the world needs it too.'),
    (J, WAKE, 'The caves? But that was just a dream, Grampa.'),
    (J, 0, 'The talismans, the wise man... all that colour.'),
    (J, 0, 'It was just a pigment of my imagination.'),
    (G, 0, 'Was it? Then why are the caves still in colour?'),
    (J, 0, "...Oh. But I didn't do it on my own."),
    (J, 0, 'Sometimes, when I jumped... it felt like someone ELSE was pressing the button.'),
    (G, 0, "Joe, there are things in this world we don't talk about."),
    (J, 0, 'Like colours?'),
    (G, 0, 'Like... the Player.'),
    (G, LOOK, 'Shh! They might be listening!'),
    (J, FACE_YOU, '...Hello?'),
    (J, 0, "Is that you? It's me, Joe! From before!"),
    (J, 0, 'You helped me last time. Will you help me again?'),
    (J, WAIT_A, "Press A if you're there!"),
    (J, CHEER, 'I KNEW IT!'),
    (J, CHEER_ALT, "...I'll take that as a yes."),
    (G, FACE_GRAMPA, "Hmph. Well, if you've got help, you'd better use it."),
    (G, 0, 'Hue-Dini the magician is still out there. Still black and white.'),
    (G, 0, 'Still grumbling. "Graphics, graphics, graphics."'),
    (J, 0, "Don't worry Grampa. We've got a good jump button this time."),
    (0, FINALE, ''),
]

def grey(c):
    r, g, b = c[:3]
    return (r * r * .299 + g * g * .587 + b * b * .114) ** .5

def wrap(s):
    out, line = [], ''
    for w in s.upper().split(' '):
        if len(line) + (1 if line else 0) + len(w) > COLS:
            out.append(line); line = w
        else:
            line += (' ' if line else '') + w
    if line: out.append(line)
    assert len(out) <= 3, s
    return '\n'.join(out)

def levels(px, k=13, iters=30):
    """1-D k-means: the backdrop's greys"""
    px = np.asarray(px, np.float32)
    c = np.percentile(px, np.linspace(2, 98, k))
    for _ in range(iters):
        lab = np.abs(px[:, None] - c[None]).argmin(1)
        for i in range(k):
            m = px[lab == i]
            if len(m): c[i] = m.mean()
    return sorted(float(v) for v in c)

def to565(v):
    v = int(round(v)); return (v >> 3) << 11 | (v >> 2) << 5 | (v >> 3)

def build():
    bg = Image.open(os.path.join(ART, 'intro_bg_grey.png')).convert('RGB')
    bg = bg.resize((bg.width // 2, bg.height // 2), Image.BOX).crop((0, 0, W, BG_H))
    g = np.array([[grey(bg.getpixel((x, y))) for x in range(W)] for y in range(BG_H)], np.float32)
    lv = levels(g.ravel())
    pal = [0.0] + lv + [None, 255.0]               # 0 black, 1-13 greys, 14 blue, 15 white
    vals = np.array([0.0] + lv + [255.0]); idx_of = list(range(14)) + [15]
    def nearest(v): return idx_of[int(np.abs(vals - v).argmin())]
    # backdrop, Floyd-Steinberg
    idx = np.zeros((BG_H, W), np.uint8); e = g.copy()
    for y in range(BG_H):
        for x in range(W):
            i = nearest(e[y, x]); idx[y, x] = i
            err = e[y, x] - (pal[i] if i != 14 else 0)
            if x + 1 < W: e[y, x + 1] += err * 7 / 16
            if y + 1 < BG_H:
                if x: e[y + 1, x - 1] += err * 3 / 16
                e[y + 1, x] += err * 5 / 16
                if x + 1 < W: e[y + 1, x + 1] += err / 16
    out = bytearray()
    pal565 = [to565(v) if v is not None else 0x2A7F for v in pal]
    for v in pal565: out += v.to_bytes(2, 'little')
    for y in range(BG_H):
        out += bytes(idx[y, x] | idx[y, x + 1] << 4 for x in range(0, W, 2))

    script_off = 32 + W * BG_H // 2

    chars = set()
    for who, act, s in SCRIPT:
        t = wrap(s).encode('ascii'); chars |= set(t.decode())
        out += bytes([who, act, len(t)]) + t.ljust(BEAT_BYTES - 3, b'\0')
    defs = {'INTRO_BG_Y': BG_Y, 'INTRO_BG_H': BG_H, 'INTRO_SCRIPT': script_off,
            'INTRO_BEATS': len(SCRIPT), 'INTRO_BEAT_BYTES': BEAT_BYTES}
    for i, n in enumerate(['WALK_IN', 'WAKE', 'LOOK', 'FACE_YOU', 'WAIT_A', 'CHEER', 'CHEER_ALT', 'FACE_GRAMPA', 'FINALE']):
        defs['IA_' + n] = i + 1
    return bytes(out), defs, chars - {'\n'}, (pal565, idx)

if __name__ == '__main__':
    data, defs, chars, (pal565, idx) = build()
    print(len(data), 'bytes; chars', ''.join(sorted(chars)))
