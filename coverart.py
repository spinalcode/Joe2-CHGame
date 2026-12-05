# Joe2CH/cart.png from art/titlescreen.bmp: 11 k-means colours plus the menu's free four, Floyd-Steinberg dithered.
# Run from tools/ with: python3 -c "import coverart" after editing make()'s crop (used: (56,-22,312,234), subtitle blacked out, seed 2).
import sys, numpy as np
from PIL import Image
sys.path.insert(0, '/home/claude/port/tools'); import titleconv
FIXED = [(255,244,214),(128,128,128),(0,0,0),(214,32,32)]
def snap(c): r,g,b=[int(v) for v in c]; return ((r>>3)*255//31, (g>>2)*255//63, (b>>3)*255//31)
def make(box, out, seed=1):
    src = titleconv.load('/home/claude/port/art/titlescreen.bmp').crop(box).resize((128,128), Image.LANCZOS)
    a = np.asarray(src, np.float32).reshape(-1,3)
    rng = np.random.default_rng(seed)
    free = a[rng.choice(len(a), 11, replace=False)]
    fx = np.array(FIXED, np.float32)
    for _ in range(40):
        cen = np.vstack([free, fx])
        lab = ((a[:,None,:]-cen[None])**2).sum(2).argmin(1)
        for k in range(11):
            m = a[lab==k]
            free[k] = m.mean(0) if len(m) else a[rng.integers(len(a))]
    pal = [snap(c) for c in free] + FIXED + [(255,0,255)]
    p = Image.new('P',(1,1)); p.putpalette([v for c in pal for v in c] + [0]*(256-16)*3)
    # keep the dither away from magenta: quantize against the 15 only
    p15 = Image.new('P',(1,1)); p15.putpalette([v for c in pal[:15] for v in c] + list(pal[14])*(256-15))
    q = src.quantize(palette=p15, dither=Image.Dither.FLOYDSTEINBERG).convert('RGB')
    q.save(out); return len(set(q.getdata()))
print(make((64,0,304,240), 'a.png'))
print(make((40,0,280,240), 'b.png'))
