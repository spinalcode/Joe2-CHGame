"""The half-size world sprites as one editable PNG sheet, and back.

Layout (1:1 pixels, #FF00FF = transparent, 1 px gap between cells, a 1 px
border): one row per set, frames left to right.

  PLAYER   18 x 12x12 (drawn centred on his feet) 0-3 walk, 4 jump, 5 fall, 6 hat, 7 hat (jumping),
                      8 hat (top of jump), 9-13 dying, 14 hat (dying), 15-17 unused
  GEM_R     8 x 8x8   red gem spin (half a turn)
  GEM_G     8 x 8x8   green
  GEM_B     8 x 8x8   blue
  GEM_GOLD  8 x 8x8   bonus gem
  ENEMIES  16 x 8x9   Keith 0-3, Tom 4-7, bird 8-11, bee 12-15 (facing left)
  LETTERS  24 x 8x8   J 0-7, O 8-15, E 16-23
  DOOR      1 x 16x21 drawn in the 15 rainbow colours: each is a band the game
                      cycles (the colour order matters, not the colours)
  STARS    37 x 12x5  death stars: any non-transparent pixel is on
"""
from PIL import Image, ImageDraw

KEY = (255, 0, 255)
ROWS = [('PLAYER', 12, 12, 18), ('GEM_R', 8, 8, 8), ('GEM_G', 8, 8, 8), ('GEM_B', 8, 8, 8),
        ('GEM_GOLD', 8, 8, 8), ('ENEMIES', 8, 9, 16), ('LETTERS', 8, 8, 24), ('DOOR', 16, 21, 1),
        ('STARS', 12, 5, 37)]

def pad_player(px, size=12):
    """an 8x8 or 10x10 player frame into the size x size cell: centred, feet on the bottom row"""
    n = int(round(len(px) ** 0.5))
    if n == size: return px
    ox, oy = (size - n) // 2, size - n
    return [px[(j - oy) * n + i - ox] if ox <= i < ox + n and j >= oy else None for j in range(size) for i in range(size)]

def layout():
    y = 1; out = []
    for name, w, h, n in ROWS:
        out.append((name, w, h, n, y)); y += h + 1
    width = max(1 + n * (w + 1) for _, w, h, n in ROWS)
    return out, width, y

def cell(x0, y0, w, h):
    return [(x0 + i, y0 + j) for j in range(h) for i in range(w)]

def export(path, sets, rainbow, scale_path=None):
    """sets: name -> list of frames, each a list of (r,g,b) or None
    (DOOR: band numbers 0-15, STARS: 0/1)."""
    rows, W, H = layout()
    im = Image.new('RGB', (W, H), KEY)
    for name, w, h, n, y in rows:
        for f in range(n):
            x0 = 1 + f * (w + 1)
            px = sets[name][f]
            if name == 'PLAYER':
                px = pad_player(px)
            for (x, yy), v in zip(cell(x0, y, w, h), px):
                if name == 'DOOR':
                    if v: im.putpixel((x, yy), rainbow[v - 1])
                elif name == 'STARS':
                    if v: im.putpixel((x, yy), (255, 255, 255))
                elif v is not None:
                    im.putpixel((x, yy), v)
    im.save(path)
    if scale_path:   # a labelled, enlarged copy to look at (not for editing)
        s = 6; lab = 64
        big = Image.new('RGB', (lab + W * s, H * s), (40, 40, 40))
        big.paste(im.resize((W * s, H * s), Image.NEAREST), (lab, 0))
        d = ImageDraw.Draw(big)
        for name, w, h, n, y in rows:
            d.text((2, y * s + 2), name, fill=(255, 255, 255))
        big.save(scale_path)

def load(path, rainbow):
    im = Image.open(path).convert('RGB')
    rows, W, H = layout()
    if im.size != (W, H):
        raise SystemExit('%s: %dx%d, the sheet must be %dx%d (see tools/sheet.py)' % (path, im.width, im.height, W, H))
    out = {}
    for name, w, h, n, y in rows:
        frames = []
        for f in range(n):
            px = [im.getpixel(p) for p in cell(1 + f * (w + 1), y, w, h)]
            if name == 'DOOR':
                def band(c):
                    if c == KEY: return 0
                    return 1 + min(range(15), key=lambda i: sum((a - b) ** 2 for a, b in zip(c, rainbow[i])))
                frames.append([band(c) for c in px])
            elif name == 'STARS':
                frames.append([0 if c == KEY else 1 for c in px])
            else:
                frames.append([None if c == KEY else c for c in px])
        out[name] = frames
    return out
