#!/usr/bin/env python3
"""Generate the spinning gem frames: a double pyramid (octahedron) in perspective.

Six corners: a top and bottom point and four around the middle. The 8
triangular faces alternate two colours so no two touching faces match. Each
frame spins the gem about the vertical axis, projects the corners, and fills
the faces, each pixel the colour of the nearest face under its centre.
The colours repeat every half turn, so a loop is half a rotation:
--frames 16 (per rotation) stores 8 frames.

  gemgen.py [--size 8] [--height 8] [--frames 16] [--fov 420] [--distance 4.2]
            [--no-outline] [--reverse] [--colors RRGGBB,RRGGBB;...x4]
            [--out art/gems_gen.png] [--sheet art/sprites_half_joe8.png] [--zoom 12]

--out     a strip: 4 rows (red, green, blue, gold), 1 px #FF00FF gaps; also
          writes <out>_preview.png
--sheet   also pastes the frames into that sprite sheet's GEM rows (the game
          plays 8; for another count change tools/sheet.py and
          itemMaxFrame/itemFrame in joe2.cpp)
The outline is drawn like plotting by hand: the corners go on the pixel grid
and black lines join them. The points always land on the top and bottom rows
(two pixels wide on an even-sized cell), so the gem never looks to shrink.
"""
import argparse, math, os, sys
from PIL import Image

KEY = (255, 0, 255)
COLORS = [((255, 0, 74), (255, 121, 123)),     # red
          ((57, 166, 107), (82, 227, 16)),     # green
          ((0, 48, 255), (41, 174, 255)),      # blue
          ((216, 152, 0), (248, 212, 40))]     # gold

def gem(a):
    apex = (a.height / 2) * (a.distance / a.fov)       # the gem is height px tall at depth 0
    half = apex / math.sqrt(2)                         # its widest is as wide as it is tall
    verts = [(0, apex, 0), (0, -apex, 0),
             (half, 0, half), (half, 0, -half), (-half, 0, -half), (-half, 0, half)]
    faces = [((0, 2, 3), 0), ((0, 3, 4), 1), ((0, 4, 5), 0), ((0, 5, 2), 1),
             ((1, 3, 2), 1), ((1, 4, 3), 0), ((1, 5, 4), 1), ((1, 2, 5), 0)]
    return verts, faces

def inside(px, py, tri):
    (x0, y0), (x1, y1), (x2, y2) = tri
    d0 = (x1 - x0) * (py - y0) - (y1 - y0) * (px - x0)
    d1 = (x2 - x1) * (py - y1) - (y2 - y1) * (px - x1)
    d2 = (x0 - x2) * (py - y2) - (y0 - y2) * (px - x2)
    return (d0 >= 0 and d1 >= 0 and d2 >= 0) or (d0 <= 0 and d1 <= 0 and d2 <= 0)

def line(p, q):
    (x0, y0), (x1, y1) = p, q
    dx, dy = abs(x1 - x0), -abs(y1 - y0)
    sx, sy = (1 if x0 < x1 else -1), (1 if y0 < y1 else -1)
    err, out = dx + dy, set()
    while True:
        out.add((x0, y0))
        if (x0, y0) == (x1, y1): return out
        e2 = 2 * err
        if e2 >= dy: err += dy; x0 += sx
        if e2 <= dx: err += dx; y0 += sy

def hull(pts):
    pts = sorted(set(pts))
    if len(pts) < 3: return pts
    def half(seq):
        h = []
        for p in seq:
            while len(h) >= 2 and (h[-1][0] - h[-2][0]) * (p[1] - h[-2][1]) - (h[-1][1] - h[-2][1]) * (p[0] - h[-2][0]) <= 0:
                h.pop()
            h.append(p)
        return h
    return half(pts)[:-1] + half(pts[::-1])[:-1]

def in_poly(px, py, poly):
    c = False
    for i in range(len(poly)):
        (x1, y1), (x2, y2) = poly[i], poly[(i + 1) % len(poly)]
        if (y1 > py) != (y2 > py) and px < x1 + (py - y1) * (x2 - x1) / (y2 - y1): c = not c
    return c

def render(a, ang, pair):
    N = a.size
    verts, faces = gem(a)
    ang = ang if a.reverse else -ang                      # right to left across the front
    c, s = math.cos(ang), math.sin(ang)
    rot = [(x * c + z * s, y, -x * s + z * c) for x, y, z in verts]
    proj = [(x * a.fov / (a.distance + z), y * a.fov / (a.distance + z)) for x, y, z in rot]
    # pixel space: the points sit on the top and bottom rows in every frame
    c0 = (N - 1) / 2
    k = c0 / proj[0][1]
    pix = [(c0 + x * k, c0 - y * k) for x, y in proj]
    order = sorted(faces, key=lambda f: sum(rot[v][2] for v in f[0]))   # nearest first
    img = [[None] * N for _ in range(N)]
    if a.outline:
        # plot the corners, join them: the points always cover the middle
        # column(s), so the top and bottom never move
        def snap(v, cen):    # a point halfway between pixels covers both
            if abs(v - math.floor(v) - 0.5) < 1e-6: return [math.floor(v), math.ceil(v)]
            return [int(math.floor(v + 0.5)) if v >= cen else int(math.ceil(v - 0.5))]
        pts = [(xi, yi) for x, y in pix for xi in snap(x, c0) for yi in snap(y, c0)]
        h = hull(pts)
        edge = set()
        for i in range(len(h)): edge |= line(h[i], h[(i + 1) % len(h)])
        for j in range(N):
            for i in range(N):
                if (i, j) in edge: img[j][i] = (0, 0, 0)
                elif len(h) >= 3 and in_poly(i, j, h):
                    f = next((f for f in order if inside(i, j, [pix[v] for v in f[0]])), None) or \
                        min(order, key=lambda f: min((i - pix[v][0]) ** 2 + (j - pix[v][1]) ** 2 for v in f[0]))
                    img[j][i] = pair[f[1]]
        return img
    for (vs, col) in order[::-1]:                              # far to near
        tri = [pix[v] for v in vs]
        for j in range(N):
            for i in range(N):
                if inside(i, j, tri): img[j][i] = pair[col]
    return img

def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--size', type=int, default=8, help='cell size in pixels')
    p.add_argument('--height', type=float, default=None, help='gem height (and widest width) in pixels; default: size')
    p.add_argument('--frames', type=int, default=16, help='frames per full rotation (half are stored)')
    p.add_argument('--fov', type=float, default=420.0)
    p.add_argument('--distance', type=float, default=4.2)
    p.add_argument('--no-outline', dest='outline', action='store_false', help='no black outline')
    p.add_argument('--reverse', action='store_true', help='spin the other way')
    p.add_argument('--colors', help='four A,B hex pairs separated by ;')
    p.add_argument('--out', default='art/gems_gen.png')
    p.add_argument('--sheet')
    p.add_argument('--zoom', type=int, default=12)
    a = p.parse_args()
    if a.height is None: a.height = a.size
    pairs = COLORS
    if a.colors:
        hx = lambda h: tuple(int(h.strip('#')[k:k + 2], 16) for k in (0, 2, 4))
        pairs = [tuple(hx(h) for h in pr.split(',')) for pr in a.colors.split(';')]

    N, F = a.size, a.frames // 2
    step = 2 * math.pi / a.frames
    strip = Image.new('RGB', (1 + F * (N + 1), 1 + 4 * (N + 1)), KEY)
    for r, pair in enumerate(pairs):
        for f in range(F):
            img = render(a, f * step, pair)
            for j in range(N):
                for i in range(N):
                    if img[j][i]: strip.putpixel((1 + f * (N + 1) + i, 1 + r * (N + 1) + j), img[j][i])
    strip.save(a.out)
    z = a.zoom
    strip.resize((strip.width * z, strip.height * z), Image.NEAREST).save(os.path.splitext(a.out)[0] + '_preview.png')
    print('wrote', a.out, '(%d frames)' % F)

    if a.sheet:
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        import sheet
        rows, W, H = sheet.layout()
        gems = [(n, w, h, c, y) for n, w, h, c, y in rows if n.startswith('GEM')]
        if N != 8 or any(c != F for _, _, _, c, _ in gems):
            raise SystemExit('the sheet takes 8x8 gems, %d frames (see tools/sheet.py)' % gems[0][3])
        sh = Image.open(a.sheet).convert('RGB')
        for r, (_, w, h, c, y) in enumerate(gems):
            sh.paste(KEY, (1, y, W, y + 8))
            for f in range(F):
                sh.paste(strip.crop((1 + f * 9, 1 + r * 9, 9 + f * 9, 9 + r * 9)), (1 + f * 9, y))
        sh.save(a.sheet)
        print('pasted into', a.sheet)

if __name__ == '__main__':
    main()
