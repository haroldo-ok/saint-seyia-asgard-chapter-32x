/*
 * Asgard Chapter 32X - video: 8bpp SDRAM back buffer -> 32X framebuffer.
 *
 * Sprites, pictures and panoramas are packed in ROM as per-row RLE
 * (transparent runs collapse), decoded a scanline at a time into one small
 * line buffer - so 100+ large images never touch SDRAM.
 */
#include <string.h>
#include "rt.h"

u8 backbuf[SCR_W * SCR_H];

/* Tile pixels live in ROM; touching them every frame costs the cartridge
 * bus's latency on every access and the fills throttle the whole game to a
 * crawl on real hardware (measured: the map render alone caps the main loop
 * at ~7%).  Keep a small LRU cache of hot tiles in SDRAM instead — the SH2
 * cache can actually keep those lines resident. */
#define TILE_CACHE_SLOTS 192
static u32 tile_cache_px[TILE_CACHE_SLOTS][64] __attribute__((aligned(32)));
static s16 tile_cache_id[TILE_CACHE_SLOTS];

/* direct-mapped: one tag compare per call instead of a 192-entry LRU scan
   (the scan itself cost ~70k compares per field frame - measurable vblanks).
   Slot count is RAM-limited (bss must stay clear of the stacks), so fold
   with a modulo rather than a power-of-two mask: one cheap divide per call. */
u16 tile_miss;
static const u8 *tile_pixels(u16 tile)
{
    /* slot space is partitioned per CPU: 0-95 master band, 96-191 slave
     * band.  Sharing one direct-map cache across both SH2s would need a
     * coherency protocol (no bus snooping on the SH2); separate slot
     * ranges + a tag written strictly after the fill make races impossible */
    int slot = (tile % (TILE_CACHE_SLOTS / 2)) + V_Cpu() * (TILE_CACHE_SLOTS / 2);
    if (tile_cache_id[slot] != (s16)tile) {
        tile_miss++;
        const u32 *s = (const u32 *)(TILES_PTR + (u32)tile * 256);
        u32 *dq = tile_cache_px[slot];
        int i;
        for (i = 0; i < 64; i++) dq[i] = s[i];
        tile_cache_id[slot] = (s16)tile;
    }
    return (const u8 *)tile_cache_px[slot];
}

#define FB_WORDS ((volatile u16 *)0x24000000)
#define FB_PIX   ((volatile u8  *)0x24000200)

static u16 base_pal[256];           /* untinted CRAM image */
static void init_linetable(void)
{
    volatile u16 *lt = FB_WORDS;
    int i;
    for (i = 0; i < SCR_H; i++)
        lt[i] = (u16)(0x100 + i * (SCR_W / 2));
    for (; i < 256; i++)
        lt[i] = (u16)(0x100 + (SCR_H - 1) * (SCR_W / 2));
}

/* ---- RLE row decoding -------------------------------------------------- */
/* one decode buffer per CPU: the slave decodes its band's charset rows while
 * the master decodes pictures/faces on top of the same frame */
static u8 linebuf[2][1024];

/* whole-image LZ77 sheets (flag: first u32 of blob = 0xFFFFFFFF) are decoded
 * into this single SDRAM slot, keyed by blob address.  Bigger sheets are
 * story stills/backdrops: at steady state one big image owns the screen, so
 * one slot is enough; two big images at once just re-decode per draw. */
u8 bigpic[LZBUF_SIZE];
static const u8 *bigpic_key;

static const u8 *lz_pixels(const u8 *blob, u32 w)
{
    const u8 *src;
    u32 usize, out = 0;
    if (bigpic_key == blob) return bigpic;
    usize = ((const u32 *)blob)[1];
    if (usize > LZBUF_SIZE) return 0;
    src = blob + 8;
    while (out < usize) {
        u8 flags = *src++;
        int b;
        for (b = 0; b < 8 && out < usize; b++) {
            if (flags & (1 << b)) {
                bigpic[out++] = *src++;
            } else {
                u32 off = ((u32)src[0] << 4) | (src[1] >> 4);
                u32 ln = (src[1] & 15) + 3, k, p;
                src += 2;
                p = out - off;
                for (k = 0; k < ln && out + k < usize; k++)
                    bigpic[out + k] = bigpic[p + k];
                out += ln;
            }
        }
    }
    bigpic_key = blob;
    return bigpic;
}

/* decode one image row into this CPU's linebuf; returns 0 when out of range.
 * NOTE: whole-image LZ sheets decode into the shared single-slot bigpic[],
 * which the slave renderer MUST NOT touch while the master might - validated
 * by construction: panoramas are pre-drawn by the master and Picture/FaceSet
 * LZ sheets only reach the screen in master-only phases. */
static int spr_row(const sprite_rec_t *sr, int y)
{
    const u8 *blob, *src;
    u8 *lb = linebuf[V_Cpu()];
    u32 off;
    int x = 0, w = sr->w;
    if (y < 0 || y >= sr->h) return 0;
    blob = SPRPX_PTR + sr->off;
    if (*(const u32 *)blob == 0xFFFFFFFFu) {   /* whole-image LZ */
        const u8 *px = lz_pixels(blob, w);
        if (!px) return 0;
        memcpy(lb, px + (u32)y * w, w);
        return 1;
    }
    off = ((const u32 *)blob)[y];
    src = blob + off;
    while (x < w) {
        u8 t = *src++;
        if (t & 0x80) {
            int c = (t & 0x7F) + 2;
            u8 v = *src++;
            if (x + c > w) c = w - x;
            while (c--) lb[x++] = v;
        } else {
            int c = t + 1;
            if (x + c > w) c = w - x;
            while (c--) lb[x++] = *src++;
        }
    }
    return 1;
}

/* ---- frame push --------------------------------------------------------- */
s16 shake_x, shake_y;

void V_Flip(void)
{
#ifdef RT_DEBUG
    { extern u16 dbg_flip; dbg_flip++; }
#endif
    volatile u32 *dst = (volatile u32 *)FB_PIX;
    u16 cur, want;

#ifdef PROF_NOFLIP
    (void)dst;
    cur = MARS_VDP_FBCTL & MARS_VDP_FS;
    want = cur ^ MARS_VDP_FS;
    MARS_VDP_FBCTL = want;
    while ((MARS_VDP_FBCTL & MARS_VDP_FS) != want)
        ;
    init_linetable();
    return;
#endif

    if (shake_x || shake_y) {
        /* copy with an offset; borders filled with palette 0 */
        u32 v0 = 0;
        int y;
        for (y = 0; y < SCR_H; y++) {
            int sy = y - shake_y;
            u32 *d4 = (u32 *)(FB_PIX + y * SCR_W);
            int x;
            if (sy < 0 || sy >= SCR_H) {
                for (x = 0; x < SCR_W / 4; x++) d4[x] = v0;
                continue;
            }
            {
                const u8 *s = backbuf + sy * SCR_W;
                for (x = 0; x < SCR_W; x++) {
                    int sx = x - shake_x;
                    ((u8 *)FB_PIX)[y * SCR_W + x] =
                        (sx < 0 || sx >= SCR_W) ? 0 : s[sx];
                }
            }
        }
    } else {
        /* source through the cache-through alias (SDRAM @ 0x26000000):
         * the 70 KB sweep would otherwise evict the whole 4 KB CPU cache
         * every frame, and after the slave CPU wrote its band the master's
         * cache could hold stale lines for those rows (no snooping on the
         * SH2 - d32xr clears its cache at phase boundaries for this reason) */
        const u32 *src = (const u32 *)((u32)backbuf | 0x20000000u);
        int n = SCR_W * SCR_H / 32;
        while (n--) {
            dst[0] = src[0]; dst[1] = src[1]; dst[2] = src[2]; dst[3] = src[3];
            dst[4] = src[4]; dst[5] = src[5]; dst[6] = src[6]; dst[7] = src[7];
            dst += 8; src += 8;
        }
    }

    cur = MARS_VDP_FBCTL & MARS_VDP_FS;
    want = cur ^ MARS_VDP_FS;
    MARS_VDP_FBCTL = want;
    while ((MARS_VDP_FBCTL & MARS_VDP_FS) != want)
        ;
    init_linetable();
}

void V_Init(void)
{
    int i;
    while ((MARS_SYS_INTMSK & MARS_SH2_ACCESS_VDP) == 0)
        ;
    MARS_VDP_DISPMODE = MARS_224_LINES | MARS_VDP_MODE_256;
    V_SetBand(0, 0, SCR_H);
    V_SetBand(1, 0, SCR_H);

    for (i = 0; i < SCR_W * SCR_H; i++)
        backbuf[i] = 0;
    for (i = 0; i < 2; i++) {
        init_linetable();
        V_Flip();
    }
}

void V_LoadPalette(void)
{
    const u16 *p = (const u16 *)(AST + AST_OFF_PAL);
    int i;
    for (i = 0; i < 256; i++) {
        base_pal[i] = p[i];
        MARS_CRAM[i] = p[i];
    }
}

/* ------------------------------------------------------- tint and flash */
/* RM2K3 TintScreen: channel strengths 0..200 (100 = neutral) + saturation,
   animated over a duration. We rebuild all 256 CRAM entries when animating -
   256 16-bit writes is cheaper than touching even one picture row. */
static s16 tin_r = 100, tin_g = 100, tin_b = 100, tin_sat = 0;
static s16 tgt_r = 100, tgt_g = 100, tgt_b = 100, tgt_sat = 0;
static s16 stp_r, stp_g, stp_b, stp_sat;
static u16 tin_frames;
static u8  flash_level, flash_frames;
static u16 shake_amp, shake_frames;

#ifdef RT_DEBUG
/* pack the tint/flash state for the telemetry ring (interp.c diag_fill) */
u16 V_DbgTint(void)
{
    return (u16)(((u16)flash_level << 11) | ((u16)(tin_frames > 0) << 10) |
                 ((u16)(tin_r & 7) << 7) | ((u16)(tin_g & 7) << 4) |
                 ((u16)(tin_b & 7) << 1) | (tin_sat ? 1 : 0));
}
u16 V_DbgTint2(void)
{
    return (u16)(((u16)(tin_r / 8 & 31) << 11) | ((u16)(tin_g / 8 & 31) << 6) |
                 ((u16)(tin_b / 8 & 31) << 1) | (tin_frames ? 1 : 0));
}
#endif

void V_SetTint(int r, int g, int b, int sat, int tenths)
{
    int f = tenths * 6;
    tgt_r = (s16)r; tgt_g = (s16)g; tgt_b = (s16)b; tgt_sat = (s16)sat;
    if (f < 1) f = 1;
    tin_frames = (u16)f;
    stp_r = (s16)((tgt_r - tin_r) / f);
    stp_g = (s16)((tgt_g - tin_g) / f);
    stp_b = (s16)((tgt_b - tin_b) / f);
    stp_sat = (s16)((tgt_sat - tin_sat) / f);
}

void V_Flash(u8 power, u8 frames)
{
    flash_level = power;            /* 0..31, added to every channel */
    flash_frames = frames;
}

void V_SetShake(int amp, int frames)
{
    shake_amp = (u16)amp;
    shake_frames = (u16)frames;
}

/* called once per frame from M_Update: animates tint, decays flash/shake */
void V_TintStep(void)
{
    int ticks = g_ticks > 0 ? g_ticks : 1;
    int dirty = 0;
    int i;

    while (tin_frames && ticks--) {
        tin_frames--;
        if (!tin_frames) {
            tin_r = tgt_r; tin_g = tgt_g; tin_b = tgt_b; tin_sat = tgt_sat;
        } else {
            tin_r += (s16)stp_r; tin_g += (s16)stp_g;
            tin_b += (s16)stp_b; tin_sat += (s16)stp_sat;
        }
    }
    if (tin_frames || tin_r != 100 || tin_g != 100 || tin_b != 100 || tin_sat) dirty = 1;
    if (flash_frames) {
        if ((int)flash_frames <= g_ticks) { flash_frames = 0; flash_level = 0; }
        else flash_frames = (u16)(flash_frames - g_ticks);
        dirty = 1;
    } else if (flash_level) { flash_level = 0; dirty = 1; }

    if (shake_frames) {
        if ((int)shake_frames <= g_ticks) {
            shake_frames = 0; shake_amp = 0; shake_x = shake_y = 0;
        } else {
            shake_frames = (u16)(shake_frames - g_ticks);
            shake_x = (s16)(RND(2 * shake_amp + 1) - shake_amp);
            shake_y = (s16)(RND(2 * shake_amp + 1) - shake_amp);
        }
    }

    if (!dirty) return;

    for (i = 0; i < 256; i++) {
        u16 c = base_pal[i];
        int r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
        int sat, lum;
        /* saturation: blend toward luma (RM2K3 grey-darkens instead of lightens) */
        if (tin_sat > 0) {
            lum = (r * 3 + g * 6 + b * 2) / 11;
            r = r + (lum - r) * (100 - tin_sat) / 100;
            g = g + (lum - g) * (100 - tin_sat) / 100;
            b = b + (lum - b) * (100 - tin_sat) / 100;
        } else if (tin_sat < 0) {
            lum = (r * 3 + g * 6 + b * 2) / 11;
            sat = -tin_sat;
            r = r + (lum - r) * sat / 100;
            g = g + (lum - g) * sat / 100;
            b = b + (lum - b) * sat / 100;
        }
        r = r * tin_r / 100; g = g * tin_g / 100; b = b * tin_b / 100;
        r += flash_level; g += flash_level; b += flash_level;
        if (r > 31) r = 31; if (g > 31) g = 31; if (b > 31) b = 31;
        if (r < 0) r = 0; if (g < 0) g = 0; if (b < 0) b = 0;
        MARS_CRAM[i] = (u16)((c & 0x8000) | (b << 10) | (g << 5) | r);
    }
}

void V_Clear(u8 color)
{
    u32 v = ((u32)color << 24) | ((u32)color << 16) | ((u32)color << 8) | color;
    u32 *p = (u32 *)backbuf;
    int n = SCR_W * SCR_H / 16;
    while (n--) {
        p[0] = v; p[1] = v; p[2] = v; p[3] = v;
        p += 4;
    }
}

void V_FillRect(int x, int y, int w, int h, u8 color)
{
    int yy;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > SCR_W) w = SCR_W - x;
    if (y + h > SCR_H) h = SCR_H - y;
    if (w <= 0 || h <= 0) return;
    /* word at a time once aligned: menus/message windows fill 320-wide rows */
    {
        u32 v = ((u32)color << 24) | ((u32)color << 16) |
                ((u32)color << 8) | color;
        for (yy = 0; yy < h; yy++) {
            u8 *d = backbuf + (y + yy) * SCR_W + x;
            int n = w;
            while (n > 0 && ((u32)d & 3)) { *d++ = color; n--; }
            {
                u32 *d4 = (u32 *)d;
                while (n >= 4) { *d4++ = v; n -= 4; }
                d = (u8 *)d4;
            }
            while (n > 0) { *d++ = color; n--; }
        }
    }
}

/* ---------------------------------------------------------------- tiles */
/* Per-CPU band clip (rows [lo,hi) of the backbuf each CPU owns).
 * Must live per-CPU: the master and the slave render the same frame into
 * disjoint bands concurrently (see M_Render in map.c). */
static u8 band_lo_of[2], band_hi_of[2];

void V_SetBand(int cpu, int lo, int hi)   /* called once per render phase */
{
    band_lo_of[cpu] = (u8)lo;
    band_hi_of[cpu] = (u8)hi;
}

/* d32xr lesson: pointer-induction inner loops - every stride multiply was
 * hoisted; rows walk s += TILE / d4 += SCR_W/4.  Row clip + destination
 * alignment are decided ONCE per tile, not once per row. */
void V_Tile(int x, int y, u16 tile, int transparent)
{
    const u8 *src;
    int ty, y0 = 0, y1 = TILE, x0 = 0, x1 = TILE, n, cpu;

    if (tile == 0 && transparent) return;
    if (x <= -TILE || x >= SCR_W || y <= -TILE || y >= SCR_H) return;
    src = tile_pixels(tile);

    if (y < 0) y0 = -y;
    if (y + TILE > SCR_H) y1 = SCR_H - y;
    if (x < 0) x0 = -x;
    if (x + TILE > SCR_W) x1 = SCR_W - x;

    /* band clip: this CPU owns only its own rows of the frame */
    cpu = V_Cpu();
    if (y + y0 < band_lo_of[cpu]) y0 = band_lo_of[cpu] - y;
    if (y + y1 > band_hi_of[cpu]) y1 = band_hi_of[cpu] - y;
    if (y0 >= y1) return;
    if (cpu) S_PwmTick(4);      /* slave: keep the PWM FIFOs fed mid-render */

    n = x1 - x0;
    {
        const u8 *s = src + y0 * TILE + x0;
        u8 *d = backbuf + (y + y0) * SCR_W + x + x0;
        int rows = y1 - y0;

        if (!transparent) {
            if (n == TILE && !((u32)d & 3)) {
                const u32 *s4 = (const u32 *)s;
                u32 *d4 = (u32 *)d;
                for (ty = rows; ty; ty--) {
                    d4[0] = s4[0]; d4[1] = s4[1]; d4[2] = s4[2]; d4[3] = s4[3];
                    s4 += TILE / 4; d4 += SCR_W / 4;
                }
            } else if (n == TILE && !((u32)d & 1)) {
                const u16 *s2 = (const u16 *)s;
                u16 *d2 = (u16 *)d;
                for (ty = rows; ty; ty--) {
                    d2[0] = s2[0]; d2[1] = s2[1]; d2[2] = s2[2]; d2[3] = s2[3];
                    d2[4] = s2[4]; d2[5] = s2[5]; d2[6] = s2[6]; d2[7] = s2[7];
                    s2 += TILE / 2; d2 += SCR_W / 2;
                }
            } else {
                for (ty = rows; ty; ty--) {
                    const u8 *se = s + n;
                    while (s != se) *d++ = *s++;
                    s += TILE - n; d += SCR_W - n;
                }
            }
        } else if (n == TILE && !((u32)d & 3)) {
            /* upper-layer tiles are mostly transparent: test a word at a
               time and only touch the pixels of nonzero words */
            const u32 *s4 = (const u32 *)s;
            u32 *d4 = (u32 *)d;
            for (ty = rows; ty; ty--) {
                int w;
                for (w = 0; w < 4; w++) {
                    u32 v = s4[w];      /* big-endian: byte 0 is the top byte */
                    u8 *db = (u8 *)d4 + w * 4;
                    if (!v) continue;
                    if (v & 0xFF000000u) db[0] = (u8)(v >> 24);
                    if (v & 0x00FF0000u) db[1] = (u8)(v >> 16);
                    if (v & 0x0000FF00u) db[2] = (u8)(v >> 8);
                    if (v & 0x000000FFu) db[3] = (u8)v;
                }
                s4 += TILE / 4; d4 += SCR_W / 4;
            }
        } else {
            for (ty = rows; ty; ty--) {
                const u8 *se = s + n;
                while (s != se) {
                    u8 v = *s++;
                    if (v) *d = v;
                    d++;
                }
                s += TILE - n; d += SCR_W - n;
            }
        }
    }
}

/* -------------------------------------------------------------- sprites */
void V_Sprite(int sprid, int sx, int sy, int sw, int sh, int dx, int dy)
{
    const sprite_rec_t *sr;
    int yy, x0 = 0, x1 = sw, y0 = 0, y1 = sh, cpu;

    if (sprid < 0 || sprid >= AST_NSPRITES) return;
    sr = SPRDIR_PTR + sprid;
    if (sx >= (int)sr->w || sy >= (int)sr->h) return;
    if (sx + sw > (int)sr->w) sw = sr->w - sx;
    if (sy + sh > (int)sr->h) sh = sr->h - sy;
    x1 = sw; y1 = sh;

    if (dx <= -sw || dx >= SCR_W || dy <= -sh || dy >= SCR_H) return;
    if (dx < 0) { x0 = -dx; }
    if (dx + sw > SCR_W) x1 = SCR_W - dx;
    if (dy < 0) y0 = -dy;
    if (dy + sh > SCR_H) y1 = SCR_H - dy;

    /* band clip (see V_Tile) */
    cpu = V_Cpu();
    if (dy + y0 < band_lo_of[cpu]) y0 = band_lo_of[cpu] - dy;
    if (dy + y1 > band_hi_of[cpu]) y1 = band_hi_of[cpu] - dy;
    if (y0 >= y1) return;

    {   /* hoisted out of the row loop: constant source offset and row base */
        const u8 *ls = linebuf[cpu] + sx + x0;
        u8 *d = backbuf + (dy + y0) * SCR_W + dx + x0;
        int n = x1 - x0;
        for (yy = y0; yy < y1; yy++) {
            const u8 *l = ls;
            int i;
            if (cpu && !(yy & 1)) S_PwmTick(2);  /* slave: feed PWM mid-row */
            if (spr_row(sr, sy + yy)) {
                for (i = 0; i < n; i++) {
                    u8 v = l[i];
                    if (v) d[i] = v;
                }
            }
            d += SCR_W;
        }
    }
}

/* copy n bytes d<=s as wide as the SH2's alignment rules allow.
 * (u32 when both sides agree mod 4, u16 when they agree mod 2, else bytes) */
static void blit_row(u8 *d, const u8 *s, int n)
{
    if ((((u32)d ^ (u32)s) & 3) == 0) {
        while (n > 0 && ((u32)d & 3)) { *d++ = *s++; n--; }
        {
            u32 *d4 = (u32 *)d;
            const u32 *s4 = (const u32 *)s;
            while (n >= 4) { *d4++ = *s4++; n -= 4; }
            d = (u8 *)d4; s = (const u8 *)s4;
        }
    } else if ((((u32)d ^ (u32)s) & 1) == 0) {
        if (n > 0 && ((u32)d & 1)) { *d++ = *s++; n--; }
        {
            u16 *d2 = (u16 *)d;
            const u16 *s2 = (const u16 *)s;
            while (n >= 2) { *d2++ = *s2++; n -= 2; }
            d = (u8 *)d2; s = (const u8 *)s2;
        }
    }
    while (n-- > 0) *d++ = *s++;
}

/* row pixel source without the linebuf round-trip for LZ sheets */
static const u8 *spr_pixels_row(const sprite_rec_t *sr, int y)
{
    const u8 *blob = SPRPX_PTR + sr->off;
    if (*(const u32 *)blob == 0xFFFFFFFFu) {
        const u8 *px = lz_pixels(blob, sr->w);
        if (!px) return 0;
        return px + (u32)y * sr->w;
    }
    if (!spr_row(sr, y)) return 0;
    return linebuf[V_Cpu()];
}

int V_SpriteIsOpaque(int spr)
{
    int i;
    if (spr < 0) return 0;
#ifdef NOPAQUESPRITES
    for (i = 0; i < NOPAQUESPRITES; i++)
        if (opaque_sprite_tbl[i] == spr) return 1;
#endif
    return 0;
}

const u8 *V_SprRow(const sprite_rec_t *sr, int y)
{
    return spr_pixels_row(sr, y);
}

void V_GetBand(int cpu, int *lo, int *hi)
{
    *lo = band_lo_of[cpu & 1];
    *hi = band_hi_of[cpu & 1];
}

void V_BlitRow(u8 *d, const u8 *s, int n)
{
    blit_row(d, s, n);
}

/* opaque blit with full clipping + band ownership: this is the workhorse for
 * panoramas (the "snow" 320x240 overlay cost ~6.5 vblanks/frame through the
 * transparent byte-test path - it has no transparent pixels, so it blits) */
void V_BlitOpaque(int sprid, int dx, int dy)
{
    const sprite_rec_t *sr;
    int yy, x0 = 0, x1, y0 = 0, y1, cpu, sw, sh, n;
    u8 *d;

    if (sprid < 0 || sprid >= AST_NSPRITES) return;
    sr = SPRDIR_PTR + sprid;
    sw = sr->w; sh = sr->h;
    if (sw > SCR_W) sw = SCR_W;
    if (sh > SCR_H) sh = SCR_H;
    x1 = sw; y1 = sh;

    if (dx <= -sw || dx >= SCR_W || dy <= -sh || dy >= SCR_H) return;
    if (dx < 0) { x0 = -dx; }
    if (dx + sw > SCR_W) x1 = SCR_W - dx;
    if (dy < 0) y0 = -dy;
    if (dy + sh > SCR_H) y1 = SCR_H - dy;

    cpu = V_Cpu();
    if (dy + y0 < band_lo_of[cpu]) y0 = band_lo_of[cpu] - dy;
    if (dy + y1 > band_hi_of[cpu]) y1 = band_hi_of[cpu] - dy;
    if (y0 >= y1 || x0 >= x1) return;

    n = x1 - x0;
    d = backbuf + (dy + y0) * SCR_W + dx + x0;
    for (yy = y0; yy < y1; yy++) {
        const u8 *s = spr_pixels_row(sr, yy);
        if (!s) continue;
        blit_row(d, s + x0, n);
        d += SCR_W;
    }
}

void V_SpriteOpaque(int sprid, int dx, int dy)
{
    V_BlitOpaque(sprid, dx, dy);
}

/* exact 200% nearest-neighbour for opaque sheets (lofi story stills):
 * expand once into a per-CPU double line, blit it to two rows */
static u8 zline[2][640] __attribute__((aligned(4)));

void V_BlitZoom2Opaque(int sprid, int dx, int dy)
{
    const sprite_rec_t *sr;
    int cpu, sx, sy, sh, sw, dy2, n, i;

    if (sprid < 0 || sprid >= AST_NSPRITES) return;
    sr = SPRDIR_PTR + sprid;
    cpu = V_Cpu();
    sw = sr->w;
    sh = sr->h;
    if (sw > 320) sw = 320;

    for (sy = 0; sy < sh; sy++) {
        const u8 *s = spr_pixels_row(sr, sy);
        u8 *z;
        if (!s) continue;
        z = zline[cpu];
        /* 2 bytes in -> 4 bytes out, one u32 store per source pair */
        if (sw >= 2) {
            const u16 *s2 = (const u16 *)s;       /* RLE linebuf is aligned;
                                                     LZ rows of even width ok
                                                     when s is even-aligned */
            u32 *z4 = (u32 *)z;
            if (((u32)s & 1) == 0) {
                for (i = 0; i < (sw & ~1) / 2; i++) {
                    u32 p = s2[i];               /* big-endian: [s0 s1] */
                    u32 hi = p & 0xFF00u;        /* s0 << 8            */
                    u32 lo = p & 0xFFu;          /* s1                 */
                    z4[i] = (hi << 16) | (hi << 8) | (lo << 8) | lo;
                }
                if (sw & 1) { z[2 * sw - 2] = s[sw - 1]; z[2 * sw - 1] = s[sw - 1]; }
            } else {
                for (i = 0; i < sw; i++) { z[2 * i] = s[i]; z[2 * i + 1] = s[i]; }
            }
        }
        for (dy2 = dy + 2 * sy; dy2 <= dy + 2 * sy + 1; dy2++) {
            int x0 = 0, x1 = 2 * sw;
            u8 *d;
            if (dy2 < band_lo_of[cpu] || dy2 >= band_hi_of[cpu]) continue;
            if (dy2 < 0 || dy2 >= SCR_H) continue;
            if (dx < 0) x0 = -dx;
            if (dx + x1 > SCR_W) x1 = SCR_W - dx;
            if (x0 >= x1) continue;
            n = x1 - x0;
            d = backbuf + dy2 * SCR_W + dx + x0;
            blit_row(d, zline[cpu] + x0, n);
        }
    }
}

/* nearest-neighbour % zoom (100 = native) */
void V_SpriteScaled(int sprid, int dx, int dy, int zoom)
{
    const sprite_rec_t *sr;
    const u8 *lb;
    int yy, dw, dh, i;
    int szx, szy;

    if (sprid < 0 || sprid >= AST_NSPRITES) return;
    if (zoom < 10) return;
    sr = SPRDIR_PTR + sprid;
    lb = linebuf[V_Cpu()];
    dw = (int)sr->w * zoom / 100;
    dh = (int)sr->h * zoom / 100;
    if (dw <= 0 || dh <= 0) return;
    if (dx >= SCR_W || dy >= SCR_H || dx + dw <= 0 || dy + dh <= 0) return;
    szx = 100 * 65536 / zoom;
    szy = szx;

    for (yy = 0; yy < dh; yy++) {
        int dy2 = dy + yy;
        int sy = (yy * szy) >> 16;
        u8 *d;
        if (dy2 < 0 || dy2 >= SCR_H) continue;
        if (!spr_row(sr, sy)) continue;
        d = backbuf + dy2 * SCR_W;
        for (i = 0; i < dw; i++) {
            int dx2 = dx + i;
            u8 v;
            if (dx2 < 0 || dx2 >= SCR_W) continue;
            v = lb[(i * szx) >> 16];
            if (v) d[dx2] = v;
        }
    }
}

/* ----------------------------------------------------------------- text */
static const u8 *glyph(int c)
{
    if (c < FONT_FIRST || c > FONT_LAST) c = '?';
    return AST + AST_OFF_FONT + (u32)(c - FONT_FIRST) * FONT_H;
}

static int advance(int c)
{
    if (c < FONT_FIRST || c > FONT_LAST) c = '?';
    return AST[AST_OFF_FONTADV + (c - FONT_FIRST)] + 1;
}

int V_TextWidth(const char *s)
{
    int w = 0;
    while (*s) w += advance((u8)*s++);
    return w;
}

static void draw_glyph(int x, int y, int c, u8 color)
{
    const u8 *g = glyph(c);
    int row;
    for (row = 0; row < FONT_H; row++) {
        u8 bits = g[row];
        int yy = y + row;
        u8 *d;
        if (!bits || yy < 0 || yy >= SCR_H) continue;
        d = backbuf + yy * SCR_W + x;
        if (bits & 0x80 && x + 0 >= 0 && x + 0 < SCR_W) d[0] = color;
        if (bits & 0x40 && x + 1 >= 0 && x + 1 < SCR_W) d[1] = color;
        if (bits & 0x20 && x + 2 >= 0 && x + 2 < SCR_W) d[2] = color;
        if (bits & 0x10 && x + 3 >= 0 && x + 3 < SCR_W) d[3] = color;
        if (bits & 0x08 && x + 4 >= 0 && x + 4 < SCR_W) d[4] = color;
        if (bits & 0x04 && x + 5 >= 0 && x + 5 < SCR_W) d[5] = color;
        if (bits & 0x02 && x + 6 >= 0 && x + 6 < SCR_W) d[6] = color;
        if (bits & 0x01 && x + 7 >= 0 && x + 7 < SCR_W) d[7] = color;
    }
}

void V_Text(int x, int y, const char *s, u8 color)
{
    while (*s) {
        int c = (u8)*s++;
        draw_glyph(x, y, c, color);
        x += advance(c);
    }
}

void V_TextShadow(int x, int y, const char *s, u8 color)
{
    const char *p = s;
    int sx = x;
    while (*p) {
        int c = (u8)*p++;
        draw_glyph(sx + 1, y + 1, c, C_BLACK);
        sx += advance(c);
    }
    V_Text(x, y, s, color);
}

char *V_Itoa(s32 v, char *buf)
{
    char tmp[12];
    int i = 0, j = 0;
    u32 u;
    if (v < 0) { buf[j++] = '-'; u = (u32)(-v); } else u = (u32)v;
    if (!u) tmp[i++] = '0';
    while (u) { tmp[i++] = (char)('0' + (u % 10)); u /= 10; }
    while (i) buf[j++] = tmp[--i];
    buf[j] = 0;
    return buf;
}

void V_Num(int x, int y, s32 v, u8 color)
{
    char buf[16];
    V_Text(x, y, V_Itoa(v, buf), color);
}

/* --------------------------------------------------------------- window */
void V_Window(int x, int y, int w, int h)
{
    int yy;
    if (w <= 2 || h <= 2) return;
    for (yy = 0; yy < h; yy++) {
        u8 c = (yy < h / 2) ? C_WINDOW2 : C_WINDOW;
        V_FillRect(x, y + yy, w, 1, c);
    }
    V_FillRect(x, y, w, 1, C_BORDER);
    V_FillRect(x, y + h - 1, w, 1, C_BORDER);
    V_FillRect(x, y, 1, h, C_BORDER);
    V_FillRect(x + w - 1, y, 1, h, C_BORDER);
    V_FillRect(x + 1, y + 1, w - 2, 1, C_LGREY);
    V_FillRect(x + 1, y + 1, 1, h - 2, C_LGREY);
}

void V_Darken(void)
{
    int y;
    for (y = 0; y < SCR_H; y += 2) {
        u8 *d = backbuf + y * SCR_W;
        int n = SCR_W;
        while (n--) *d++ = C_BLACK;
    }
}
