// Joe 2: A Pigment of Your Imagination - CHGame port (level 1 demo).
//
// Ported from the Pico build of the Pokitto original. What changed for the
// CHGame's 48 MHz / 20 KB RAM / 128x128:
//  - No framebuffer: every frame is drawn straight into the panel's DMA
//    chunks (gfx_stream), two rows at a time, in full RGB565. CHGfx's 8 KB
//    framebuffer is borrowed as a 128-tile cache instead.
//  - The map stays on the SD card (JOE2L1.DAT, column-major). A ring of 28
//    map columns around the camera is kept in RAM, and the 8x8 tiles the
//    view needs are cached from the card between frames.
//  - One master palette (tiles + sprites, assets.h). The grey-to-colour
//    effect re-computes the world colours when a gem is collected.
//  - Background scenery layer replaced by a sky gradient (a plasma cycle
//    once every gem is collected); buzzer sound effects, two at a time (Sounds.cpp, Buzzer.cpp);
//    level 1 only. The view is 128x128 (was 320x240 / 220x176).
// Controls: A jump, B run, UP enter door, DOWN drop through, START pause.

#include <string.h>
#include <Arduino.h>
#include <CHGame.h>
#include <Fat.h>
#include <SdSpi.h>
#include "assets.h"
#include "Sounds.h"
#include "Buzzer.h"
#include "music.h"
#include "music_main.h"

// the title's flute tune (tools/tuneconv.py) and the in-game music (tools/midiconv.py)
static const buzz::Tune TITLE_MUSIC = {{TITLE_TUNE, nullptr}, {TITLE_TUNE_NOTES, 0}, 10000,
                                       {TUNE_OCTAVE_UP, 0}, 0, true, true, 1500, false};
static const buzz::Tune MAIN_MUSIC = {{MAIN_LEAD, MAIN_DRUMS}, {MAIN_LEAD_NOTES, MAIN_DRUMS_NOTES}, MAIN_UNIT_US,
                                      {MAIN_LEAD_UP, 0}, MAIN_GAP_MS, false, true, 0, true};
#include "title.h"

// ------------------------------------------------------------------ config
// The world is drawn at 50%: the 128x128 screen shows 256x256 world pixels,
// from 4x4 tiles and 8x8 sprites the converter made by halving the
// originals. The game itself (physics, collisions, items) still works in
// the original's full-size coordinates.
#define VIEW        128         // screen pixels
#define WVIEW       256         // world pixels across the screen
#define TS          4           // a map cell on screen
#define TILE_BYTES  16
#define VCOLS       33          // map cells across a screen row (+1 for scrolling)
#define WIN_COLS    40          // map columns held in RAM (ring)
#define CACHE_SLOTS 160         // tiles held in RAM (a view needs at most 124)
#define MAXQ        48          // sprites per frame
#define MAXANIMS    8

#define NOTHING     0
#define SOLID       1
#define JUMPTHROUGH 2
#define DEATHCOLOUR 10

#define GRAVITY      56
#define MAXGRAVITY   0x1FFF
#define PLAYER_SPEED 512
#define JUMP_HEIGHT  1250
#define P_CENTRE     7
#define P_RIGHT      15
#define P_LEFT       0
#define P_UPPER      1
#define P_LOWER      15
#ifndef START_LIVES
#define START_LIVES  3
#endif
#define MAX_LIVES    99
#define INVINCIBLE_TICKS 100
#define HUD_TIMER    60

static const char DAT_NAME[] = "JOE2L1  DAT";

// ------------------------------------------------------------------ state
enum { MODE_TITLE, MODE_PLAY, MODE_OVER, MODE_DONE, MODE_NOCARD, MODE_INTRO };
static uint8_t mode = MODE_TITLE;
static bool paused;

// CHGfx's 8 KB framebuffer is not used by gfx_stream(): it holds the tile
// cache and the ring of map columns instead.
static uint8_t *const tileCache = gfx_fb;
static uint16_t (*const winMap)[MAP_H] = (uint16_t (*)[MAP_H])(gfx_fb + CACHE_SLOTS * TILE_BYTES);
static_assert(CACHE_SLOTS * TILE_BYTES + WIN_COLS * MAP_H * 2 <= GFX_FB_BYTES, "tile cache + map window must fit gfx_fb");
static_assert(CACHE_SLOTS < 255, "slot numbers are bytes");
static int16_t  winTag[WIN_COLS];          // map column held by each ring slot
static uint8_t  slotOf[NUM_TILES];         // tile -> cache slot, 0xFF none
static uint16_t slotTile[CACHE_SLOTS];
static uint8_t  slotStamp[CACHE_SLOTS];
static uint8_t  stamp;
static uint16_t wpal[NUM_COLOURS];
static uint16_t skyPal[SKY_BANDS];         // the sky gradient, desaturated like the world
static bool     plasmaOn;                  // every gem collected: the sky cycles instead
static uint8_t  plasmaT;
// the title picture (title.h), unpacked a row at a time while it streams
static bool           titleOn;
static const uint8_t *titleSrc;
static uint8_t        titleRow[TITLE_W] __attribute__((aligned(4)));
#define TITLE_Y 0                  // working (desaturated) palette

static fat::Run runs[8];
static uint8_t  nRuns;
static uint32_t cachedBlk = 0xFFFFFFFF;
static bool     sdFail;

static int camX, camY;                     // view's top-left in pixels
static int32_t camFX, camFY;               // eased, 8.8
// world -> screen at 50% (the tiles are drawn from camX / 2 the same way)
static inline int scrX(int wx) { return (wx >> 1) - (camX >> 1); }
static inline int scrY(int wy) { return (wy >> 1) - (camY >> 1); }
// the player's cell may be bigger than his 8x8 half-size box: centre it, feet down
#define P_SX (-(SPR_PLAYER.w - 8) / 2)
#define P_SY (-(SPR_PLAYER.h - 8))
// the hat frames 6-8 (standing, jumping, top of a jump) are drawn this far
// from the body's cell; the rest of the offset is drawn into the sheet
static const int8_t HAT_OX[3] = {0, -3, -2};
static const int8_t HAT_OY[3] = {-2, 0, 0};

struct Player {
    int32_t x, y, vy, lastGroundX, lastGroundY;
    int16_t speed;
    int8_t  hatX, hatY;
    uint8_t frame, step, hatFrame, numLives;
    bool flip, onGround, falling, jumping, dropping;
} pl;
static uint8_t onGroundHist[8];
static uint8_t playerDying, deathFrame, starCount, invincibleCount;

// kind, arg and y never change: they are read from ITEM_DEFS (flash)
struct Item { int16_t x; uint8_t frame; uint8_t dir : 1, collected : 1; };
static Item items[NUM_ITEMS];
static uint8_t numRed, numGreen, numBlue, gotRed, gotGreen, gotBlue;
static uint8_t wordCollected[3];
static uint8_t hudGem, hudWord, hudHeart, hudGemFrame, hudWordFrame;

struct Anim { int16_t sx, sy, ex, ey, x, y; uint8_t kind, arg, frame, fc, used; };
static Anim anims[MAXANIMS];

// sprite queue, drawn by the stream callback
struct Q { int16_t x, y; uint8_t w, h, bpp, flip, rb, sh; const uint8_t *px; const uint8_t *rm; };
static Q q[MAXQ];
static uint8_t nq;
static uint8_t doorRm[16];
static bool inOn;                    // the opening scene is showing (see introFrame)
static uint8_t inFlash;
static uint16_t inPal[16];
static uint8_t line[VCOLS * TS] __attribute__((aligned(4)));   // whole tiles, tile-aligned
static uint8_t *vis;                                             // line + (camX / 2 & 3): screen x 0

static const uint8_t PLAYER_DEATH_FRAMES[] = {9,10,11,12,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13,13};
static const uint8_t DEATH_HAT_FRAME[] = {6,14,6,6,6};
static const uint8_t DEATH_HAT_X[]     = {1,0,0,0,0};
static const uint8_t DEATH_HAT_Y[]     = {4,4,4,4,4};
static const uint8_t DEATH_HAT_FLIP[]  = {0,0,1,1,1};
static const uint8_t SAT_RAMP[] = {0,0,0,0,0,0,0,0,0,0,0,0,1,1,1,1,1,1,1,2,2,2,2,2,3,3,3,3,4,4,4,5,5,6,6,6,7,7,8,8,9,9,10,11,11,12,13,14,15,15,16,17,18,19,20,21,22,23,25,26,27,28,30,31,32,34,35,37,39,40,42,44,45,47,48,51,53,54,57,58,60,62,64,67,68,71,72,75,76,79,81,82,85,87,90,92,93,95,96,98,100};

// ------------------------------------------------------------------ SD
static uint8_t *scratch() { return gfx_chunkScratch(); }

static const uint8_t *block(uint32_t k) {
    if (k != cachedBlk) {
        if (sdFail || !fat::read(runs, nRuns, k, scratch())) { sdFail = true; cachedBlk = 0xFFFFFFFF; return nullptr; }
        cachedBlk = k;
    }
    return scratch();
}

static bool readBytes(uint32_t off, uint8_t *dst, uint16_t n) {
    while (n) {
        const uint8_t *b = block(off >> 9);
        if (!b) return false;
        uint16_t o = off & 511, take = 512 - o;
        if (take > n) take = n;
        for (uint16_t i = 0; i < take; i++) dst[i] = b[o + i];
        dst += take; off += take; n -= take;
    }
    return true;
}

static bool openCard() {
    uint8_t *buf = scratch();
    cachedBlk = 0xFFFFFFFF;
    if (!sd::init() || fat::mount(buf) != fat::OK) return false;
    fat::File dir, f;
    bool found = fat::folder("JOE2       ", dir, buf) == fat::OK &&
                 fat::match(dir, DAT_NAME, 0, f, nullptr, buf) == fat::OK;
    if (!found && fat::find(DAT_NAME, f, buf) != fat::OK) return false;
    int8_t n = fat::runs(f, runs, 8, buf);
    if (n <= 0) return false;
    nRuns = (uint8_t)n;
    const uint8_t *h = block(0);
    return h && h[0] == 'J' && h[1] == 'O' && h[2] == 'E' && h[3] == '2' &&
           (h[4] | h[5] << 8) == MAP_W && (h[6] | h[7] << 8) == MAP_H &&
           (h[8] | h[9] << 8) == NUM_TILES && (h[12] | h[13] << 8) == TS;
}

// ------------------------------------------------------------------ map window + tile cache
static inline uint16_t mapEntry(int col, int row) {
    if (col < 0 || col >= MAP_W || row < 0 || row >= MAP_H) return 0;
    uint8_t s = (uint8_t)(col % WIN_COLS);
    return winTag[s] == col ? winMap[s][row] : 0;
}

static void loadColumn(int col) {
    uint8_t s = (uint8_t)(col % WIN_COLS);
    if (winTag[s] == col) return;
    if (readBytes(512u + (uint32_t)col * (MAP_H * 2), (uint8_t *)winMap[s], MAP_H * 2)) winTag[s] = (int16_t)col;
    else winTag[s] = -1;
}

// keeps every column the view, the items' walk checks and the player need
static void ensureWindow() {
    int c0 = (camX >> 3) - 3, c1 = c0 + WIN_COLS;
    if (c0 < 0) c0 = 0;
    if (c1 > MAP_W) c1 = MAP_W;
    for (int c = c0; c < c1; c++) loadColumn(c);
}

static uint8_t loadTile(uint16_t t) {
    // the oldest slot not needed this frame
    uint8_t best = 0, bestAge = 0;
    for (uint8_t s = 0; s < CACHE_SLOTS; s++) {
        uint8_t age = (uint8_t)(stamp - slotStamp[s]);
        if (slotTile[s] == 0xFFFF) { best = s; break; }
        if (age > bestAge) { bestAge = age; best = s; }
    }
    if (slotTile[best] != 0xFFFF && (uint8_t)(stamp - slotStamp[best]) == 0) return 0xFF;   // cache full this frame
    uint32_t off = (uint32_t)TILE_BLK * 512u + (uint32_t)t * TILE_BYTES;
    if (!readBytes(off, tileCache + best * TILE_BYTES, TILE_BYTES)) return 0xFF;
    if (slotTile[best] != 0xFFFF) slotOf[slotTile[best]] = 0xFF;
    slotTile[best] = t;
    slotOf[t] = best;
    return best;
}

static void ensureTiles() {
    stamp++;
    int cx = camX >> 3, cy = camY >> 3;   // the view spans VCOLS cells each way
    for (int r = 0; r < VCOLS; r++)
        for (int c = 0; c < VCOLS; c++) {
            uint16_t t = mapEntry(cx + c, cy + r) & 1023;
            if (t >= NUM_TILES) continue;
            uint8_t s = slotOf[t];
            if (s == 0xFF) s = loadTile(t);
            if (s != 0xFF) slotStamp[s] = stamp;
        }
}

static void resetCaches() {
    for (int i = 0; i < WIN_COLS; i++) winTag[i] = -1;
    for (int i = 0; i < NUM_TILES; i++) slotOf[i] = 0xFF;
    for (int i = 0; i < CACHE_SLOTS; i++) slotTile[i] = 0xFFFF;
}

// ------------------------------------------------------------------ palette
static void setSaturation(int s) {   // 0 = grey .. 100 = full colour
    for (int i = 0; i < NUM_COLOURS; i++) {
        uint16_t c = MASTER565[i];
        if (MASTER_DESAT[i >> 3] & (1 << (i & 7))) {
            int r = (c >> 11) << 3, g = ((c >> 5) & 63) << 2, b = (c & 31) << 3, p = MASTER_GREY[i];
            r = p + (r - p) * s / 100; g = p + (g - p) * s / 100; b = p + (b - p) * s / 100;
            if (r < 0) r = 0; if (r > 255) r = 255;
            if (g < 0) g = 0; if (g > 255) g = 255;
            if (b < 0) b = 0; if (b > 255) b = 255;
            c = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
        }
        wpal[i] = c;
    }
    for (int b = 0; b < SKY_BANDS; b++) {
        int p = SKY_GREY[b];
        int r = p + (SKY_RGB[b * 3] - p) * s / 100, g = p + (SKY_RGB[b * 3 + 1] - p) * s / 100, bl = p + (SKY_RGB[b * 3 + 2] - p) * s / 100;
        skyPal[b] = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (bl >> 3));
    }
}

static void updateColours() {
    int big = numRed + numGreen + numBlue, little = gotRed + gotGreen + gotBlue;
    int pc = big ? little * 100 / big : 0;
    if (pc > 100) pc = 100;
    setSaturation(SAT_RAMP[pc]);
}

// ------------------------------------------------------------------ sprite queue
static void queue(int x, int y, const SprSet &s, int frame, const uint8_t *rm, bool flip, uint8_t sh = 0) {
    if (nq >= MAXQ) return;
    int w = s.w << sh, h = s.h << sh;
    if (x >= VIEW || y >= VIEW || x + w <= 0 || y + h <= 0) return;
    Q &e = q[nq++];
    e.x = (int16_t)x; e.y = (int16_t)y; e.w = (uint8_t)w; e.h = (uint8_t)h;
    e.bpp = s.bpp; e.flip = flip; e.sh = sh;
    e.rb = (uint8_t)((s.w * s.bpp + 7) >> 3);
    e.px = s.data + (uint32_t)frame * s.frameBytes;
    e.rm = rm;
}

static int textWidth(const char *t, uint8_t sh = 0) { int n = 0; while (*t++) n++; return n ? (n * 4 - 1) << sh : 0; }

// one queue entry per string: glyph numbers go into a small pool, drawn with a shadow
static uint8_t textPool[96];
static uint8_t textUsed;
static void text(int x, int y, const char *t, uint8_t sh = 0) {
    int n = 0;
    while (t[n]) n++;
    if (!n || nq >= MAXQ || textUsed + n > (int)sizeof(textPool)) return;
    uint8_t *g = textPool + textUsed;
    for (int i = 0; i < n; i++) {
        int k = 0;
        while (FONT_CHARS[k] && FONT_CHARS[k] != t[i]) k++;
        g[i] = FONT_CHARS[k] ? (uint8_t)k : 0xFF;
    }
    textUsed += n;
    Q &e = q[nq++];
    e.x = (int16_t)x; e.y = (int16_t)y;
    e.w = (uint8_t)n;                       // characters
    e.h = (uint8_t)((5 << sh) + 1);         // + the shadow row
    e.bpp = 0; e.sh = sh; e.flip = 0; e.rb = 1;
    e.px = g; e.rm = nullptr;
}

static void textC(int y, const char *t, uint8_t sh = 0) { text((VIEW - textWidth(t, sh)) / 2, y, t, sh); }

// centred text in the door's rainbow, shifting by `phase`
static void textRainbow(int y, const char *t, uint8_t phase) {
    uint8_t n = nq;
    textC(y, t);
    if (nq > n) { q[n].rm = RAINBOW; q[n].rb = (uint8_t)(phase % 15); }
}

static char *fmtNum(char *p, int v) {
    char tmp[6]; int n = 0;
    do { tmp[n++] = (char)('0' + v % 10); v /= 10; } while (v && n < 5);
    while (n) *p++ = tmp[--n];
    *p = 0;
    return p;
}

// ------------------------------------------------------------------ renderer (runs from SRAM)
static void textRow(const Q &e, int row) {
    uint8_t *dst = vis;
    for (int pass = 0; pass < 2; pass++) {
        int r = (row - (pass ? 0 : 1)) >> e.sh;
        if (r < 0 || r >= 5) continue;
        uint8_t c = pass ? C_WHITE : C_BLACK;
        int cx = e.x + (pass ? 0 : 1), step = 4 << e.sh;
        for (int i = 0; i < e.w; i++, cx += step) {
            uint8_t g = e.px[i];
            if (g == 0xFF) continue;
            if (pass && e.rm) c = e.rm[(i + e.rb) % 15];   // rainbow text: a colour per letter
            uint8_t bits = SPR_FONT_DATA[g * 5 + r];
            for (int b = 0; b < (3 << e.sh); b++) {
                int x = cx + b;
                if (x >= 0 && x < VIEW && ((bits >> (7 - (b >> e.sh))) & 1)) dst[x] = c;
            }
        }
    }
}

RAMFUNC(j2blit) static void blitRow(const Q &e, int row) {
    const uint8_t *src = e.px + (row >> e.sh) * e.rb;
    int x0 = e.x < 0 ? -e.x : 0, x1 = e.w;
    if (e.x + x1 > VIEW) x1 = VIEW - e.x;
    uint8_t *dst = vis + e.x;
    const uint8_t *rm = e.rm;
    // source x of screen column i: (i*dir + base) >> sh
    int dir = e.flip ? -1 : 1, base = e.flip ? e.w - 1 : 0;
    uint8_t sh = e.sh;
    if (e.bpp == 8) {
        for (int i = x0; i < x1; i++) { uint8_t v = src[(i * dir + base) >> sh]; if (v) dst[i] = rm ? rm[v] : v; }
    } else if (e.bpp == 4) {
        for (int i = x0; i < x1; i++) {
            int sx = (i * dir + base) >> sh;
            uint8_t v = (uint8_t)((src[sx >> 1] >> ((~sx & 1) << 2)) & 15);
            if (v) dst[i] = rm[v];
        }
    } else {
        for (int i = x0; i < x1; i++) {
            int sx = (i * dir + base) >> sh;
            if ((src[sx >> 3] >> (7 - (sx & 7))) & 1) dst[i] = rm[1];
        }
    }
}

static inline uint32_t rev8(uint32_t v) {   // reverse the 4 bytes of a word
    return (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24);
}

// Runs for each 2-row chunk while the previous chunk goes out by DMA:
// tiles -> sprites -> RGB565.
RAMFUNC(j2rows) static void renderRows(uint8_t *dst, int y0, int rows, void *) {
    uint32_t *out = (uint32_t *)dst;
    uint32_t *lw = (uint32_t *)line;
    if (y0 == 0) titleSrc = TITLE_DATA;
    for (int r = 0; r < rows; r++) {
        int y = y0 + r, wy = (camY >> 1) + y;          // half-size world row
        if (inOn) {
            // the backdrop (and dialogue box) from the framebuffer, sprites and text over it
            for (int i = 0; i < VCOLS; i++) lw[i] = 0;
            for (int i = 0; i < nq; i++) {
                const Q &e = q[i];
                int row = y - e.y;
                if ((unsigned)row < e.h) { if (e.bpp) blitRow(e, row); else textRow(e, row); }
            }
            const uint8_t *lp = vis, *fb = gfx_fb + y * GFX_FB_STRIDE;
            uint16_t *o = (uint16_t *)out;
            bool bar = y >= VIEW - 4;
            for (int x = 0; x < VIEW; x++) {
                uint8_t v = lp[x];
                o[x] = inFlash ? 0xFFFF : v ? wpal[v] : bar ? 0 : inPal[(fb[x >> 1] >> ((x & 1) << 2)) & 15];
            }
            out += VIEW / 2;
            continue;
        }
        if (titleOn) {
            if (y >= TITLE_Y && y < TITLE_Y + TITLE_H) {
                // runs: literal, repeat, or "same as the row above" (left in place)
                const uint8_t *p = titleSrc;
                for (int x = 0; x < TITLE_W;) {
                    uint8_t c = *p++;
                    int n = (c & (c & 0x80 ? 0x7F : 0x3F)) + 1;
                    if (c & 0x80) x += n;
                    else if (c & 0x40) { uint8_t v = *p++; while (n--) titleRow[x++] = v; }
                    else while (n--) titleRow[x++] = *p++;
                }
                titleSrc = p;
                for (int x = 0; x < VIEW; x += 2)
                    *out++ = TITLE_PAL[titleRow[x]] | ((uint32_t)TITLE_PAL[titleRow[x + 1]] << 16);
                continue;
            }
            for (int i = 0; i < VCOLS; i++) lw[i] = 0;   // black bars, with text over them
            wpal[0] = 0;
            for (int i = 0; i < nq; i++) {
                const Q &e = q[i];
                int row = y - e.y;
                if ((unsigned)row < e.h) { if (e.bpp) blitRow(e, row); else textRow(e, row); }
            }
            const uint8_t *lp = vis;
            for (int x = 0; x < VIEW; x += 2) *out++ = wpal[lp[x]] | ((uint32_t)wpal[lp[x + 1]] << 16);
            continue;
        }
        if (wy >= 0 && wy < MAP_H * TS) {
            int tr = wy >> 2, ty = (wy & 3) << 2;
            int cx = camX >> 3;
            int s = cx % WIN_COLS;
            for (int c = 0; c < VCOLS; c++) {
                int col = cx + c;
                uint32_t w = 0;
                if (winTag[s] == col) {
                    uint16_t e = winMap[s][tr];
                    uint8_t slot = slotOf[e & 1023];
                    if (slot != 0xFF) {
                        w = *(const uint32_t *)(tileCache + slot * TILE_BYTES + ty);
                        if (e & 0x8000) w = rev8(w);
                    }
                }
                lw[c] = w;
                if (++s == WIN_COLS) s = 0;
            }
        } else {
            for (int i = 0; i < VCOLS; i++) lw[i] = 0;
        }
        for (int i = 0; i < nq; i++) {
            const Q &e = q[i];
            int row = y - e.y;
            if ((unsigned)row < e.h) { if (e.bpp) blitRow(e, row); else textRow(e, row); }
        }
        // index 0 is the sky: a gradient down the level, or the plasma cycle
        int band = wy < 0 ? 0 : wy >= MAP_H * TS ? SKY_BANDS - 1 : wy >> 3;
        wpal[0] = plasmaOn ? PLASMA565[((wy >> 1) + plasmaT) & 63] : skyPal[band];
        const uint8_t *lp = vis;
        for (int x = 0; x < VIEW; x += 4, lp += 4) {
            *out++ = wpal[lp[0]] | ((uint32_t)wpal[lp[1]] << 16);
            *out++ = wpal[lp[2]] | ((uint32_t)wpal[lp[3]] << 16);
        }
    }
}

// ------------------------------------------------------------------ collision
static int checkCollision(int x, int y) {
    if (x < 0 || y < 0) return NOTHING;
    int t = (mapEntry(x >> 3, y >> 3) >> 10) & 31;
    return (COL_MASK[t * 8 + (y & 7)] >> (x & 7)) & 1 ? COL_VAL[t] : NOTHING;
}
static inline bool solidish(int c) { return c == SOLID || c == JUMPTHROUGH; }

// ------------------------------------------------------------------ items
static bool isEnemyKind(uint8_t k) { return k >= KIND_KEITH && k <= KIND_BEE; }

// world sprites are the halved 8 bpp sets; the HUD uses the full-size ones
static const SprSet &itemSet(uint8_t k) {
    if (isEnemyKind(k)) return SPR_ENEMIES;
    if (k == KIND_LETTER) return SPR_LETTERS;
    return SPR_GEMS;
}
static uint8_t itemMaxFrame(uint8_t k) { return k <= KIND_GEM_B || k == KIND_BONUS ? 8 : k == KIND_LETTER ? 8 : 4; }
static uint8_t itemSpeed(uint8_t k)    { return k <= KIND_GEM_B || k == KIND_BONUS ? 7 : k == KIND_LETTER ? 15 : k == KIND_KEITH ? 4 : 8; }
static int     itemOffY(uint8_t k)     { return k == KIND_BIRD || k == KIND_BEE ? 32 : 0; }
static int     itemFrame(uint8_t kind, uint8_t arg, uint8_t frame) {
    int base = kind == KIND_LETTER ? arg * 8
             : isEnemyKind(kind) ? (kind - KIND_KEITH) * 4
             : (kind == KIND_BONUS ? 3 : kind - KIND_GEM_R) * 8;   // GEMS: red, green, blue, gold
    return base + frame / itemSpeed(kind);
}

static void startAnim(const Item &it, const ItemDef &d, int ex, int ey) {
    for (int i = 0; i < MAXANIMS; i++) if (!anims[i].used) {
        Anim &a = anims[i];
        a.sx = a.x = (int16_t)(scrX(it.x)); a.sy = a.y = (int16_t)(scrY(d.y));
        a.ex = (int16_t)ex; a.ey = (int16_t)ey;
        a.kind = d.kind; a.arg = d.arg; a.frame = 0; a.fc = 1; a.used = 1;
        return;
    }
}

static void checkItemCollisions() {
    int px = (pl.x >> 8) + P_CENTRE, py = (pl.y >> 8) + P_CENTRE;
    for (int t = 0; t < NUM_ITEMS; t++) {
        Item &it = items[t];
        const ItemDef &d = ITEM_DEFS[t];
        if (it.collected) continue;
        int sx = it.x - camX, sy = d.y - camY;
        if (sx <= -16 || sx >= WVIEW || sy <= -16 || sy >= WVIEW) continue;
        int oy = itemOffY(d.kind);
        if (px < it.x - 4 || px > it.x + 20 || py < d.y - oy - 4 || py > d.y - oy + 20) continue;
        switch (d.kind) {
            case KIND_GEM_R: case KIND_GEM_G: case KIND_GEM_B:
                startAnim(it, d, 0, 0);
                if (d.kind == KIND_GEM_R) gotRed++; else if (d.kind == KIND_GEM_G) gotGreen++; else gotBlue++;
                it.collected = 1;
                updateColours();
                // the last one: the world is in full colour and the sky turns to plasma
                buzz::sfx(gotRed + gotGreen + gotBlue == numRed + numGreen + numBlue ? Sfx::AllGems : Sfx::Gem);
                break;
            case KIND_KEITH: case KIND_TOM: case KIND_BIRD: case KIND_BEE:
                if (invincibleCount == 0 && playerDying == 0) {
                    playerDying = 1;
                    pl.numLives--;
                    hudHeart = HUD_TIMER;
                    buzz::sfx(Sfx::Hit);
                }
                break;
            case KIND_BONUS:
                startAnim(it, d, 43, 0);
                it.collected = 1;
                buzz::sfx(Sfx::Bonus);
                break;
            case KIND_LETTER:
                startAnim(it, d, 43 + d.arg * 14, 0);
                it.collected = 1;
                buzz::sfx(Sfx::Letter);
                break;
        }
    }
}

// ------------------------------------------------------------------ level
static void updateCamera(bool snap) {
    int32_t tx = pl.x - ((WVIEW / 2 - 8) << 8), ty = pl.y - ((WVIEW / 2 - 8) << 8);
    if (snap) { camFX = tx; camFY = ty; }
    camFX += (tx - camFX) / 15;
    camFY += (ty - camFY) / 15;
    camX = camFX >> 8; camY = camFY >> 8;
    if (camX < 0) camX = 0;
    if (camX > MAP_W * 8 - WVIEW) camX = MAP_W * 8 - WVIEW;
    if (camY < 0) camY = 0;
    if (camY > MAP_H * 8 - WVIEW) camY = MAP_H * 8 - WVIEW;
}

static void startLevel() {
    numRed = numGreen = numBlue = gotRed = gotGreen = gotBlue = 0;
    for (int i = 0; i < NUM_ITEMS; i++) {
        Item &it = items[i];
        uint8_t k = ITEM_DEFS[i].kind;
        it.x = ITEM_DEFS[i].x;
        it.collected = 0; it.dir = 0;
        it.frame = (k == KIND_GEM_G || k == KIND_GEM_B || k == KIND_BONUS) ? (uint8_t)random(8 * 7) : 0;
        if (k == KIND_GEM_R) numRed++;
        if (k == KIND_GEM_G) numGreen++;
        if (k == KIND_GEM_B) numBlue++;
    }
    for (int i = 0; i < MAXANIMS; i++) anims[i].used = 0;
    wordCollected[0] = wordCollected[1] = wordCollected[2] = 0;
#ifdef JOE2_LIFETEST
    wordCollected[1] = wordCollected[2] = 1;   // O and E already: the J test grab earns the life
#endif
    pl = Player();
    pl.x = pl.lastGroundX = (int32_t)START_X << 8;
    pl.y = pl.lastGroundY = (int32_t)START_Y << 8;
    pl.speed = PLAYER_SPEED; pl.numLives = START_LIVES; pl.hatFrame = 6;
    playerDying = deathFrame = invincibleCount = 0;
    hudGem = hudWord = hudHeart = 0;
    for (int i = 0; i < 8; i++) onGroundHist[i] = 0;
    paused = false;
    updateCamera(true);
    plasmaOn = false;
    setSaturation(0);
}

static int gemsTotal() { return numRed + numGreen + numBlue; }
static int gemsGot()   { return gotRed + gotGreen + gotBlue; }

// ------------------------------------------------------------------ game logic (one tick; two per frame)
static void gameLogic(bool newA, bool newUp, bool newDown) {
    bool heldL = chgame.pressed(LEFT_BUTTON), heldR = chgame.pressed(RIGHT_BUTTON);
    bool heldB = chgame.pressed(B_BUTTON);
    if (playerDying == 2 && ++invincibleCount >= INVINCIBLE_TICKS) { invincibleCount = 0; playerDying = 0; }

    int32_t opx = pl.x, opy = pl.y;
    int px = pl.x >> 8, py = pl.y >> 8;

    if (playerDying == 0 || playerDying == 2) {
        if (!chgame.anyPressed(UP_BUTTON | DOWN_BUTTON | LEFT_BUTTON | RIGHT_BUTTON)) { pl.frame = 0; pl.step = 0; }
        if (heldB && (heldL || heldR) && pl.onGround) { pl.speed += 8; if (pl.speed > PLAYER_SPEED * 2) pl.speed = PLAYER_SPEED * 2; }
        else { pl.speed -= 8; if (pl.speed < PLAYER_SPEED) pl.speed = PLAYER_SPEED; }

        if (heldR) {
            pl.flip = 0;
            for (int g = 32; g > 0 && checkCollision(px + P_RIGHT, py + P_LOWER) == SOLID && checkCollision(px + 1 + P_RIGHT, py - 8 + P_LOWER) == SOLID; g--) { pl.x -= 128; px = pl.x >> 8; }
            pl.x += pl.speed; px = pl.x >> 8;
            pl.step++;
        }
        if (heldL) {
            pl.flip = 1;
            for (int g = 32; g > 0 && checkCollision(px + P_LEFT, py + P_LOWER) == SOLID && checkCollision(px - 1 + P_LEFT, py - 8 + P_LOWER) == SOLID; g--) { pl.x += 128; px = pl.x >> 8; }
            pl.x -= pl.speed; px = pl.x >> 8;
            pl.step++;
        }
        if (pl.x < 0) { pl.x = 0; px = 0; }
        if (pl.x > ((MAP_W * 8 - 16) << 8)) { pl.x = (MAP_W * 8 - 16) << 8; px = pl.x >> 8; }
        if (pl.step >= 4) { pl.frame++; pl.step = 0; }   // 2 render-frame steps in the original, 2 ticks each
        if (pl.frame >= 4) pl.frame = 0;

        if (newDown) pl.dropping = true;

        if (newUp) {
            for (int t = 0; t < NUM_DOORS; t++) {
                if (px + P_CENTRE >= DOOR_XY[t][0] && px + P_CENTRE <= DOOR_XY[t][0] + 32 &&
                    py + P_CENTRE >= DOOR_XY[t][1] && py + P_CENTRE <= DOOR_XY[t][1] + 42) {
                    if (gemsTotal() > 0 && gemsGot() == gemsTotal()) { mode = MODE_DONE; buzz::stopMusic(); buzz::sfx(Sfx::Complete); return; }
                    int to = (t + 1) % NUM_DOORS;
                    pl.x = (int32_t)DOOR_XY[to][0] << 8; px = pl.x >> 8;
                    pl.y = (int32_t)DOOR_XY[to][1] << 8; py = pl.y >> 8;
                    buzz::sfx(Sfx::Door);
                    break;
                }
            }
        }
    }

    pl.onGround = false;
    if (py < camY + WVIEW && py > camY) {
        pl.vy += GRAVITY;
        if (pl.vy > MAXGRAVITY) pl.vy = MAXGRAVITY;
        pl.y += pl.vy; py = pl.y >> 8;
    }

    if (pl.vy < 0) {
        if (checkCollision(px + P_CENTRE, py + P_UPPER) == SOLID) pl.vy = 0;
    } else {
        int b4 = heldB ? 4 : 0;
        int c = checkCollision(px + P_CENTRE, py + P_LOWER + b4);
        if (c == SOLID || (c == JUMPTHROUGH && !pl.dropping)) { pl.y += b4 << 8; py = pl.y >> 8; }
        c = checkCollision(px + P_CENTRE, py + P_LOWER);
        for (int g = 32; g > 0 && (c == SOLID || (c == JUMPTHROUGH && !pl.dropping)); g--) {
            pl.y -= 128; py = pl.y >> 8;
            c = checkCollision(px + P_CENTRE, py + P_LOWER);
        }
        c = checkCollision(px + P_CENTRE, ((pl.y + 128) >> 8) + P_LOWER);
        if (c == SOLID || (c == JUMPTHROUGH && !pl.dropping)) { pl.vy = 0; pl.onGround = true; pl.dropping = false; }
    }
    if (pl.dropping && checkCollision(px + P_CENTRE, ((pl.y + 128) >> 8) + P_LOWER) == 0) pl.dropping = false;

    if (pl.vy < 0)      { pl.jumping = true;  pl.falling = false; pl.frame = 4; }
    else if (pl.vy > 0) { pl.falling = true;  pl.jumping = false; pl.frame = 5; }
    else                { pl.falling = false; pl.jumping = false; }

    // hazards: spikes (the map's death tiles), or falling out of the bottom
    // of the map. They cost a life, like an enemy (the original only put Joe
    // back); while he's still flashing after a hit, they only put him back.
    bool hazard = checkCollision(px + P_CENTRE, py + P_CENTRE) == DEATHCOLOUR || py > MAP_H * 8;
    if (hazard && playerDying != 1) {
        pl.x = pl.lastGroundX; px = pl.x >> 8;
        pl.y = pl.lastGroundY; py = pl.y >> 8;
        pl.vy = 0;
        if (playerDying == 0) {
            playerDying = 1;
            pl.numLives--;
            hudHeart = HUD_TIMER;
            buzz::sfx(Sfx::Spikes);
        }
    }

    for (int t = 0; t < 7; t++) onGroundHist[t] = onGroundHist[t + 1];
    onGroundHist[7] = pl.onGround;
    if (pl.onGround && checkCollision(px + P_CENTRE, ((pl.y + 128) >> 8) + P_LOWER) == SOLID) {
        pl.lastGroundX = pl.x; pl.lastGroundY = pl.y;
    }

    if ((playerDying == 0 || playerDying == 2) && newA) {
        for (int t = 0; t < 7; t++) if (onGroundHist[t]) { pl.vy = -JUMP_HEIGHT; buzz::sfx(Sfx::Jump); break; }
    }

    updateCamera(false);

    // hat pose
    pl.hatX = 1; pl.hatY = 5; pl.hatFrame = 6;
    if (pl.flip) pl.hatX = -1;
    if (pl.frame == 2) pl.hatY = 4;
    if (pl.vy < 0) { pl.hatFrame = 7; pl.hatX *= 6; pl.hatY = 2; }
    else if (pl.vy > -200 && pl.vy < 200 && pl.jumping) {
        pl.frame = 0; pl.hatX = pl.flip ? -4 : 4; pl.hatY = 5; pl.hatFrame = 8;
    }

    for (int t = 0; t < NUM_ITEMS; t++) {
        Item &it = items[t];
        uint8_t k = ITEM_DEFS[t].kind;
        if (!it.collected && ++it.frame >= itemMaxFrame(k) * itemSpeed(k)) it.frame = 0;
    }
    // the original only checked when the player had moved; enemies walk into a
    // player standing still too, so check every tick
    (void)opx; (void)opy;
    checkItemCollisions();
}

// ------------------------------------------------------------------ per-frame sprites (enemy walk, anims, HUD)
static void buildSprites() {
    nq = 0; textUsed = 0;
    int px = pl.x >> 8, py = pl.y >> 8;

    plasmaOn = gemsTotal() > 0 && gemsGot() == gemsTotal();
    if (plasmaOn && !paused) plasmaT++;
    if (plasmaOn) {
        static uint8_t cyc;
        cyc++;
        for (int i = 1; i < 16; i++) doorRm[i] = RAINBOW[(i + cyc) % 15];
        for (int t = 0; t < NUM_DOORS; t++) queue(scrX(DOOR_XY[t][0]), scrY(DOOR_XY[t][1]), SPR_DOOR, 0, doorRm, false);
    }

    for (int t = 0; t < NUM_ITEMS; t++) {
        Item &it = items[t];
        const ItemDef &d = ITEM_DEFS[t];
        if (it.collected) continue;
        int sx = it.x - camX, sy = d.y - camY;
        if (sx <= -16 || sx >= WVIEW || sy <= -16 || sy >= WVIEW + 32) continue;
        if (isEnemyKind(d.kind) && !paused) {
            if (it.dir == 0) {
                if (solidish(checkCollision(it.x + 15, d.y + 15)) || !solidish(checkCollision(it.x + 15, d.y + 16))) it.dir = 1;
                else it.x += 2;
            }
            if (it.dir == 1) {
                if (solidish(checkCollision(it.x - 1, d.y + 15)) || !solidish(checkCollision(it.x - 1, d.y + 16))) it.dir = 0;
                else it.x -= 2;
            }
            sx = it.x - camX;
        }
        queue(scrX(it.x), scrY(d.y - itemOffY(d.kind)) - (isEnemyKind(d.kind) ? 1 : 0), itemSet(d.kind), itemFrame(d.kind, d.arg, it.frame), nullptr, it.dir);
    }

    // player
    if (playerDying == 0 || playerDying == 2) {
        if (invincibleCount % 4 == 0 || playerDying == 0) {
            queue(scrX(px) + P_SX, scrY(py) + P_SY, SPR_PLAYER, pl.frame, nullptr, pl.flip);
            // the hat: where you lined it up against the body (screen pixels,
            // facing right; mirrored when he faces left), bobbing down a
            // pixel on the crouched walk frame
            int k = pl.hatFrame - 6;
            int hx = HAT_OX[k], hy = HAT_OY[k] + (k == 0 && pl.frame == 2 ? 1 : 0);
            queue(scrX(px) + P_SX + (pl.flip ? -hx : hx), scrY(py) + P_SY + hy, SPR_PLAYER, pl.hatFrame, nullptr, pl.flip);
        }
    } else {
        int f = PLAYER_DEATH_FRAMES[deathFrame], k = f - 9;
        queue(scrX(px) + P_SX, scrY(py) + P_SY, SPR_PLAYER, f, nullptr, pl.flip);
        bool fh = DEATH_HAT_FLIP[k] ^ pl.flip;
        queue(scrX(px - DEATH_HAT_X[k]) + P_SX, scrY(py - DEATH_HAT_Y[k]) + P_SY, SPR_PLAYER, DEATH_HAT_FRAME[k], nullptr, fh);
        queue(scrX(px - 4), scrY(py - 8), SPR_STARS, starCount, RM_STARS, false);
        if (!paused) {
            if (++starCount >= SPR_STARS.frames) starCount = 0;
            if (++deathFrame >= sizeof(PLAYER_DEATH_FRAMES)) {
                deathFrame = 0; invincibleCount = 0; playerDying = 2;
                if (pl.numLives == 0) { mode = MODE_OVER; buzz::stopMusic(); }
            }
        }
    }

    // collect animations, flying to the HUD
    const int n = 15;
    for (int i = 0; i < MAXANIMS; i++) {
        Anim &a = anims[i];
        if (!a.used) continue;
        queue(a.x, a.y, itemSet(a.kind), itemFrame(a.kind, a.arg, a.frame), nullptr, false);
        if (paused) continue;
        if (++a.frame >= itemMaxFrame(a.kind) * itemSpeed(a.kind)) a.frame = 0;
        a.x = (int16_t)(a.sx - (a.fc * (a.sx - a.ex)) / n);
        a.y = (int16_t)(a.sy - (a.fc * (a.sy - a.ey)) / n);
        if (a.kind == KIND_LETTER || a.kind == KIND_BONUS) hudWord = HUD_TIMER; else hudGem = HUD_TIMER;
        if (++a.fc >= n) {
            a.used = 0;
            if (a.kind == KIND_LETTER && a.arg < 3) {
                wordCollected[a.arg] = 1;
                if (wordCollected[0] && wordCollected[1] && wordCollected[2]) {   // J-O-E: an extra life
                    if (pl.numLives < MAX_LIVES) pl.numLives++;
                    hudHeart = HUD_TIMER;
                    buzz::sfx(Sfx::OneUp);
                }
            }
        }
    }

    // HUD
    char buf[12];
    if (hudGem) {
        int gy = hudGem > 16 ? 16 : hudGem;
        if (!paused) hudGem--;
        queue(0, gy - 16, SPR_GEM, hudGemFrame / 2, RM_GEM_R, false);
        hudGemFrame = (uint8_t)((hudGemFrame + 1) % 32);
        char *p = fmtNum(buf, gemsGot()); *p++ = '/'; fmtNum(p, gemsTotal());
        text(18, gy - 11, buf);
    } else hudGemFrame = 0;
    if (hudWord) {
        int gy = hudWord > 16 ? 16 : hudWord;
        if (!paused) hudWord--;
        hudWordFrame = (uint8_t)((hudWordFrame + 1) % 32);
        for (int t = 0; t < 3; t++)
            if (wordCollected[t]) queue(43 + t * 14, gy - 16, SPR_LETTER, hudWordFrame / 4 + t * 8, RM_LETTER, false);
    } else hudWordFrame = 0;
    if (hudHeart) {
        int gy = hudHeart > 16 ? 16 : hudHeart;
        if (!paused) hudHeart--;
        queue(VIEW - 34, gy - 14, SPR_HEART, pl.numLives ? 0 : 1, RM_HEART, false);
        buf[0] = 'x'; fmtNum(buf + 1, pl.numLives);
        text(VIEW - 16, gy - 11, buf);
    }
}

// ------------------------------------------------------------------ frame
#ifdef JOE2_TRACE
#include <stdio.h>
#endif
// ------------------------------------------------------------------ game over picture
// Not streamed: the picture (on the card, after the tiles) goes to the
// panel once, a band of OVER_BAND_H rows at a time through CHGfx's 4 bpp
// framebuffer, each band with its own 16 colours. The panel keeps it, so
// later frames only resend the strip with "PRESS A". The framebuffer is the
// tile cache and map window during play, so those are reloaded afterwards.
#define OVER_Y ((VIEW - OVER_H) / 2)
static uint8_t overT;                      // frames since game over; 0: not drawn yet

static void fbChar(int x, int y, char ch, uint8_t c) {
    int k = 0;
    while (FONT_CHARS[k] && FONT_CHARS[k] != ch) k++;
    if (!FONT_CHARS[k]) return;
    for (int r = 0; r < 5; r++)
        for (int b = 0; b < 3; b++)
            if ((SPR_FONT_DATA[k * 5 + r] >> (7 - b)) & 1) gfx_pixel(x + b, y + r, c);
}

static void fbText(int y, const char *s) {
    int x = (VIEW - (int)strlen(s) * 4 + 1) / 2;
    for (; *s; s++, x += 4) fbChar(x, y, *s, 1);
}

static void overFrame() {
    static const uint16_t TEXT_PAL[16] = {0x0000, 0xFFFF};
    gfx_wait();
    if (overT == 0) {
        memset(gfx_fb, 0, GFX_FB_BYTES);
        gfx_setPalette(TEXT_PAL, 16);
        gfx_flushRect(0, 0, VIEW, VIEW);                         // black all over
        uint16_t pal[16];
        for (int b = 0; b < OVER_H / OVER_BAND_H; b++) {
            uint32_t off = (uint32_t)OVER_BLK * 512 + (uint32_t)b * OVER_BAND_BYTES;
            int y = OVER_Y + b * OVER_BAND_H;
            if (!readBytes(off, (uint8_t *)pal, 32) ||
                !readBytes(off + 32, gfx_fb + y * GFX_FB_STRIDE, OVER_BAND_H * GFX_FB_STRIDE)) break;
            gfx_setPalette(pal, 16);
            gfx_flushRect(0, y, VIEW, OVER_BAND_H);
            cachedBlk = 0xFFFFFFFF;                              // the flush used the scratch
        }
        cachedBlk = 0xFFFFFFFF;
        resetCaches();                                           // gfx_fb was the tile cache
    }
    if (overT < 255) overT++;
    int y0 = OVER_Y + OVER_H;
    memset(gfx_fb + y0 * GFX_FB_STRIDE, 0, (VIEW - y0) * GFX_FB_STRIDE);
    if (overT > 30 && (chgame.frameCount & 16)) fbText(y0 + 6, "PRESS A");
    gfx_setPalette(TEXT_PAL, 16);
    gfx_flushRect(0, y0, VIEW, VIEW - y0);
}

static void drawFrame();

// ------------------------------------------------------------------ opening scene
// Your mockup (art/opening_scene_mockup.html) at half size: Grampa wakes Joe
// on the ledge, they talk, Joe asks you to press A, then his hat jumps onto
// his head, his colour comes back and the screen flashes into the title.
// The backdrop (grey, 4 bpp, from the card: tools/introconv.py) sits in
// CHGfx's framebuffer with the dialogue box drawn into it; Joe, Grampa and
// the hat are the game's own sprites, drawn over it by the game's renderer.
#define IN_OFF   ((uint32_t)INTRO_BLK * 512)
#define IN_PANEL 36          // rows 0..IN_PANEL-1 are redrawn each frame (the dialogue box)
#define IN_GY    76          // sprite cell top standing on the ledge
#define IN_JOEX  24
#define IN_HATX  33
#define IN_HOP   14          // frames in a hop
#define IN_FLY   12          // frames the hat takes to fly onto Joe
static const uint8_t RM_WHITE1[2] = {0, C_WHITE}, RM_LID[2] = {0, JOE_LID};
static char inLine[INTRO_BEAT_BYTES - 3];
static uint8_t inBeat, inWho, inAct, inLen, inTyped, inHop, inLook, inSat;
static uint16_t inT, inBeatT;
static int16_t inGrampaX8, inFinale;
static bool inAsleep, inFaceYou, inWaitA, inTimedOut;
#define IN_GRAMPA_RM (gfx_fb + (VIEW - 4) * GFX_FB_STRIDE)   // 256 bytes under the bottom bar

static void introRect(int x, int y, int w, int h, uint8_t c) { gfx_fillRect(x, y, w, h, c); }

static void introPanel(int x, int y, int w, int h) {    // the mockup's bevelled box, in greys
    introRect(x, y, w, h, 0);
    introRect(x + 1, y + 1, w - 2, h - 2, 3);
    introRect(x + 1, y + 1, w - 2, 1, 15);
    introRect(x + 1, y + 1, 1, h - 2, 15);
    introRect(x + 1, y + h - 2, w - 2, 1, 7);
    introRect(x + w - 2, y + 1, 1, h - 2, 7);
}

static void introLoad(uint8_t i) {
    uint8_t h[3];
    inBeat = i; inTyped = 0; inBeatT = 0;
    uint32_t off = IN_OFF + INTRO_SCRIPT + (uint32_t)i * INTRO_BEAT_BYTES;
    if (i >= INTRO_BEATS || !readBytes(off, h, 3)) { inWho = 0; inAct = IA_FINALE; inLen = 0; }
    else { inWho = h[0]; inAct = h[1]; inLen = h[2]; readBytes(off + 3, (uint8_t *)inLine, inLen); }
    if (inAct == IA_CHEER && inTimedOut) { introLoad(i + 1); return; }      // the shrug instead
    if (inAct == IA_CHEER_ALT && !inTimedOut) { introLoad(i + 1); return; }
    if (inAct == IA_WAKE) { inAsleep = false; inHop = IN_HOP; }
    if (inAct == IA_LOOK) inLook = 32;
    if (inAct == IA_FACE_YOU) inFaceYou = true;
    if (inAct == IA_WAIT_A) inWaitA = true;
    if (inAct == IA_CHEER) inHop = IN_HOP;
    if (inAct == IA_FACE_GRAMPA) inFaceYou = false;
    if (inAct == IA_FINALE) { inFinale = 0; inHop = IN_HOP; }
}

static void introStart() {
    inGrampaX8 = -14 * 8; inAsleep = true; inFaceYou = inWaitA = inTimedOut = false;
    inHop = inLook = inFlash = inSat = 0; inT = 0; inFinale = -1; inOn = true;
    gfx_wait();
    memset(gfx_fb, 0, GFX_FB_BYTES);
    readBytes(IN_OFF, (uint8_t *)inPal, 32);
    readBytes(IN_OFF + 32, gfx_fb + INTRO_BG_Y * GFX_FB_STRIDE, INTRO_BG_H * GFX_FB_STRIDE);
    // Grampa: Joe's colours a shade darker, keeping to the greyest colours
    for (int i = 0; i < NUM_COLOURS; i++) {
        int want = MASTER_GREY[i] * 5 / 8, best = i, bs = 1 << 30;
        for (int j = 3; j < NUM_COLOURS; j++) {
            if (!(MASTER_DESAT[j >> 3] & (1 << (j & 7)))) continue;
            uint16_t c = MASTER565[j];
            int r = (c >> 11) << 3, g = ((c >> 5) & 63) << 2, b = (c & 31) << 3, p = MASTER_GREY[j];
            int d = (p - want) * (p - want) * 4 + (r - p) * (r - p) + (g - p) * (g - p) + (b - p) * (b - p);
            if (d < bs) { bs = d; best = j; }
        }
        IN_GRAMPA_RM[i] = (uint8_t)best;
    }
    setSaturation(0);
    introLoad(0);
}

static void introEnd() {
    inOn = false;
    cachedBlk = 0xFFFFFFFF;
    resetCaches();                         // gfx_fb was the backdrop
    setSaturation(0);
    mode = MODE_TITLE;
}

// a + (b - a) * k / n, and an arc 4h.k(n-k)/n^2 above it
static int introLerp(int a, int b, int k, int n) { return a + (b - a) * k / n; }
static int introArc(int h, int k, int n) { return 4 * h * k * (n - k) / (n * n); }

static void introFrame() {
    bool a = chgame.justPressed(A_BUTTON);
    if (chgame.justPressed(START_BUTTON) || chgame.justPressed(B_BUTTON)) { introEnd(); return; }
    inT++; inBeatT++;

    // the story (30 frames a second)
    if (inAct == IA_WALK_IN) {
        inGrampaX8 += 3;                                         // 11 px a second
        if (inGrampaX8 >= 7 * 8) { inGrampaX8 = 7 * 8; introLoad(inBeat + 1); }
    } else if (inFinale >= 0) {
        inFinale++;
        if (inFinale == IN_FLY + 1) buzz::sfx(Sfx::AllGems);    // the colour's coming back
        if (inFinale > IN_FLY && inSat < 100) { inSat += 4; setSaturation(inSat > 100 ? 100 : inSat); }
        if (inFinale > IN_FLY + 50) inFlash++;
        if (inFlash > 6) { introEnd(); return; }
    } else if (inLen) {
        if (inTyped < inLen) {
            inTyped++;
            if ((inTyped & 1) && inLine[inTyped - 1] != ' ') buzz::sfx(Sfx::Blip);
            if (a) { inTyped = inLen; a = false; }
        }
        if (inWaitA) {
            if (a) { inWaitA = false; introLoad(inBeat + 1); }
            else if (inBeatT > 270) { inWaitA = false; inTimedOut = true; introLoad(inBeat + 1); }
        } else if (inTyped >= inLen && (a || inBeatT > 36 + inLen * 2)) introLoad(inBeat + 1);
    }
    if (inHop) inHop--;
    if (inLook) inLook--;

    // the dialogue box, into the framebuffer over a fresh copy of the sky
    gfx_wait();
    memset(gfx_fb, 0, INTRO_BG_Y * GFX_FB_STRIDE);
    readBytes(IN_OFF + 32, gfx_fb + INTRO_BG_Y * GFX_FB_STRIDE, (IN_PANEL - INTRO_BG_Y) * GFX_FB_STRIDE);
    if (inLen && inFinale < 0) {
        introPanel(2, 6, 124, 29);
        const char *name = inWho == 1 ? "GRAMPA" : "JOE";
        introPanel(6, 1, (int)strlen(name) * 4 + 7, 10);
        for (int i = 0; name[i]; i++) fbChar(10 + i * 4, 4, name[i], 15);
        int x = 7, y = 13;
        for (int i = 0; i < inTyped; i++) {
            if (inLine[i] == '\n') { x = 7; y += 7; continue; }
            fbChar(x + 1, y + 1, inLine[i], 0);
            fbChar(x, y, inLine[i], 15);
            x += 4;
        }
        if (inTyped >= inLen) {
            if (inWaitA) {                                        // the A button, pulsing
                gfx_fillCircle(114, 27, (inT & 8) ? 5 : 4, 14);
                fbChar(113, 25, 'A', 15);
            } else if (inT & 8) {                                 // more to come
                for (int i = 0; i < 3; i++) introRect(118 + i, 27 + i, 1, 5 - 2 * i, 15);
            }
        }
    }

    // the characters: the game's own sprites
    nq = 0; textUsed = 0;
    int gx = inGrampaX8 >> 3, gf = inAct == IA_WALK_IN ? (inT >> 2) & 3 : 0;
    bool gflip = inLook ? (inLook >> 3) & 1 : false;
    queue(gx, IN_GY, SPR_PLAYER, gf, IN_GRAMPA_RM, gflip);
    queue(gx, IN_GY, SPR_GRAMPA_FX, gf, RM_WHITE1, gflip);

    int jy = IN_GY - (inHop ? introArc(7, IN_HOP - inHop, IN_HOP) : 0) + (inAsleep && (inT & 32) ? 1 : 0);
    bool jflip = !inFaceYou;
    queue(IN_JOEX, jy, SPR_PLAYER, inHop ? 4 : 0, nullptr, jflip);
    if (inAsleep) {
        queue(IN_JOEX, jy, SPR_JOE_LIDS, 0, RM_LID, jflip);
        for (int i = 0; i < 3; i++) {                             // Zzz
            int p = (inT + i * 30) % 90;
            if (p < 75) text(IN_JOEX + 8 + p / 15, IN_GY - 1 - p * 11 / 90, "Z");
        }
    }
    int hx = IN_HATX, hy = IN_GY, hf = 14;
    if (inFinale >= 0 && inFinale < IN_FLY) {
        int k = inFinale;
        hx = introLerp(IN_HATX, IN_JOEX + HAT_OX[0], k, IN_FLY);
        hy = introLerp(IN_GY, jy + HAT_OY[0], k, IN_FLY) - introArc(13, k, IN_FLY);
        hf = 8 - k * 3 / IN_FLY;
    } else if (inFinale >= IN_FLY) { hx = IN_JOEX + HAT_OX[0]; hy = jy + HAT_OY[0]; hf = 6; }
    queue(hx, hy, SPR_PLAYER, hf, nullptr, inFinale >= 0);
    drawFrame();
}

static void drawFrame() {
    if (mode != MODE_NOCARD && !inOn) { ensureWindow(); ensureTiles(); }
    vis = line + ((camX >> 1) & 3);
    titleOn = mode == MODE_TITLE;
#ifdef JOE2_TRACE
    fprintf(stderr, "T %lu f %d mode %d cam %d %d pl %ld %ld vy %ld lives %d dying %d gems %d/%d nq %d\n", (unsigned long)chgame.frameCount, pl.frame, mode, camX, camY,
            (long)(pl.x >> 8), (long)(pl.y >> 8), (long)pl.vy, pl.numLives, playerDying, gemsGot(), gemsTotal(), nq);
#endif
    gfx_stream(renderRows, nullptr);
    cachedBlk = 0xFFFFFFFF;   // the stream used the scratch
}

#ifdef JOE2_TEST
#include <stdio.h>
// simulator-only checks: teleports the player onto things (chsim -D JOE2_TEST=1)
static void place(int x, int y) { pl.x = (int32_t)x << 8; pl.y = (int32_t)y << 8; pl.vy = 0; updateCamera(true); }
static void testHook(uint32_t f) {
    if (mode != MODE_PLAY) return;
    if (f == 20) place(80, 284);       // green gem
    if (f == 40) place(360, 300);      // red gem
    if (f == 60) place(900, 330);      // in Keith's way
    if (f == 130) place(3192, 90);     // the J
    if (f == 150) {                    // every gem but one, then onto the last one
        int last = -1;
        for (int t = 0; t < NUM_ITEMS; t++) if (ITEM_DEFS[t].kind <= KIND_GEM_B && !items[t].collected) {
            if (last < 0) { last = t; continue; }
            items[t].collected = 1;
            if (ITEM_DEFS[t].kind == KIND_GEM_R) gotRed++; else if (ITEM_DEFS[t].kind == KIND_GEM_G) gotGreen++; else gotBlue++;
        }
        updateColours();
        if (last >= 0) place(items[last].x + 4, ITEM_DEFS[last].y + 2);
    }
    if (f == 160) fprintf(stderr, "TEST last gem: sound %d (AllGems is %d), gems %d/%d\n", buzz::simLast, (int)Sfx::AllGems, gemsGot(), gemsTotal());
    if (f == 165) place(DOOR_XY[0][0] + 8, DOOR_XY[0][1] + 20);
#if JOE2_TEST == 2
    if (f == 168) place(START_X, START_Y);   // back outside, to see the plasma sky
#endif
}
#endif

void setup() {
    chgame.boot();
    dbg::begin("JOE2 0.1");
    gfx_begin(GFX_DIV2, GFX_16BPP);
    chgame.setFrameRate(30);
    buzz::begin(SOUNDS, (uint8_t)Sfx::COUNT);
    resetCaches();
    for (int i = 0; i < NUM_COLOURS; i++) wpal[i] = 0;
    wpal[C_WHITE] = 0xFFFF;
    if (!openCard()) { mode = MODE_NOCARD; return; }
    randomSeed(1);
    startLevel();
#if !defined(JOE2_TEST) && !defined(JOE2_OVERTEST)
    introStart();
    mode = MODE_INTRO;
#endif
}

void loop() {
    dbg::poll();
    if (!chgame.nextFrame()) return;
    chgame.pollButtons();

    if (mode == MODE_NOCARD) {
        nq = 0; textUsed = 0;
        textC(50, "NO SD CARD", 0);
        textC(60, "PUT JOE2L1.DAT IN", 0);
        textC(68, "JOE2 OR THE ROOT", 0);
        drawFrame();
        return;
    }
    if (sdFail) {   // card pulled mid-game: try to get it back
        sdFail = false;
        if (!openCard()) { mode = MODE_NOCARD; return; }
        resetCaches();
    }

#ifdef JOE2_SNDTEST
    {   // device-only check of overlapping effects (the emulator's --wav)
        uint32_t f = chgame.frameCount;
        if (f == 60) buzz::sfx(Sfx::Gem);
        if (f == 63) buzz::sfx(Sfx::Jump);
        if (f == 100) buzz::sfx(Sfx::Letter);
        if (f == 104) buzz::sfx(Sfx::Jump);
        if (f == 140) buzz::sfx(Sfx::Hit);
        if (f == 142) buzz::sfx(Sfx::Gem);
        if (f == 144) buzz::sfx(Sfx::Jump);
        if (f == 175) buzz::sfx(Sfx::AllGems);
    }
#endif
#ifdef JOE2_OVERTEST
    if (mode == MODE_TITLE && chgame.frameCount == 60) mode = MODE_OVER;   // straight to the game over picture
#endif
    if (mode == MODE_PLAY) {
        if (chgame.justPressed(START_BUTTON)) { paused = !paused; buzz::sfx(Sfx::Pause); buzz::pauseMusic(paused); }
        if (paused) {
            if (chgame.justPressed(A_BUTTON)) { paused = false; buzz::pauseMusic(false); }
            else if (chgame.justPressed(B_BUTTON)) { paused = false; buzz::stopMusic(); startLevel(); mode = MODE_TITLE; }
        } else {
            bool a = chgame.justPressed(A_BUTTON), u = chgame.justPressed(UP_BUTTON), d = chgame.justPressed(DOWN_BUTTON);
#ifdef JOE2_TEST
            testHook(chgame.frameCount);
#endif
            for (int tick = 0; tick < 2 && mode == MODE_PLAY; tick++) {
                ensureWindow();               // the logic may have moved the camera
                gameLogic(a, u, d);
                a = u = d = false;
            }
        }
        buildSprites();
        if (paused) { textC(28, "PAUSED", 1); textC(44, "A TO CONTINUE", 0); textC(52, "B TO QUIT", 0); }
    } else {
        nq = 0; textUsed = 0;
        if (mode == MODE_TITLE) {
            static uint8_t t;
            t++;
            // the original title picture fills the middle; text in the bars
            textRainbow(TITLE_Y + TITLE_H + 3, "A PIGMENT OF YOUR IMAGINATION", (uint8_t)(15 - (t >> 2) % 15));
            if (t & 16) textC(108, "PRESS A", 0);
            if (buzz::musicPlaying() != &TITLE_MUSIC) buzz::music(&TITLE_MUSIC);
            if (chgame.justPressed(A_BUTTON)) { startLevel(); mode = MODE_PLAY; buzz::music(&MAIN_MUSIC); }
        } else if (mode == MODE_INTRO) {
            introFrame();
            return;
        } else if (mode == MODE_OVER) {
            overFrame();
            if (overT > 30 && chgame.justPressed(A_BUTTON)) { overT = 0; startLevel(); mode = MODE_TITLE; }
            return;
        } else {
            textC(44, "WELL DONE!", 1);
            if (mode == MODE_DONE) { textC(64, "LEVEL COMPLETE", 0); textC(72, "ALL THE COLOUR IS BACK", 0); }
            textC(96, "PRESS A", 0);
            if (chgame.justPressed(A_BUTTON)) { startLevel(); mode = MODE_TITLE; }
        }
    }
    drawFrame();
}
