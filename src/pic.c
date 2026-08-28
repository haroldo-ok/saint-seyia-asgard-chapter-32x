/*
 * Asgard Chapter 32X - RM2K3 pictures: Show / Move / Erase.
 *
 * Pictures are scripted fullscreen story stills or small UI arrows (seta).
 * Pixels never live in SDRAM: each visible picture is decoded from its ROM
 * RLE blob straight into the back buffer, one scanline at a time, so we can
 * have as many as RM2K3 allows with zero RAM per slot.
 *
 * RM2K3 picture coordinates are the CENTRE of the image on a 320x240 field;
 * we centre on the 32X's 320x224 viewport (y bitmaps are centre-cropped at
 * conversion), so anchors stay (160,120)->~screen centre.
 */
#include "rt.h"

typedef struct {
    s16 spr;
    s16 x, y;          /* anchor (image centre), 320x240 space */
    s16 zoom;
    s16 fromx, fromy, fromzoom;
    s16 tgtx, tgty, tgtzoom;
    u16 move_frames, move_total;
} pic_t;

static pic_t pics[PIC_SLOTS + 1];   /* slots are 1-based like RPG_RT */

static int pic_lofi(int spr)
{
    int i;
    for (i = 0; i < NLOFISPRITES; i++)
        if (lofi_sprite_tbl[i] == spr) return 1;
    return 0;
}

void PIC_Reset(void)
{
    int i;
    for (i = 0; i <= PIC_SLOTS; i++) {
        pics[i].spr = -1;
        pics[i].move_frames = 0;
    }
}

void PIC_Show(int id, int spr, int x, int y, int zoom)
{
    pic_t *p;
    if (id < 1 || id > PIC_SLOTS) return;
    p = &pics[id];
    p->spr = (s16)spr;
    p->x = (s16)x; p->y = (s16)y; p->zoom = (s16)zoom;
    p->move_frames = 0;
}

void PIC_Move(int id, int x, int y, int zoom, int dur_tenths)
{
    pic_t *p;
    if (id < 1 || id > PIC_SLOTS) return;
    p = &pics[id];
    if (p->spr < 0) { p->x = (s16)x; p->y = (s16)y; p->zoom = (s16)zoom; return; }
    p->fromx = p->x; p->fromy = p->y; p->fromzoom = p->zoom;
    p->tgtx = (s16)x; p->tgty = (s16)y; p->tgtzoom = (s16)zoom;
    p->move_total = p->move_frames = (u16)(dur_tenths * 6 > 0 ? dur_tenths * 6 : 1);
}

void PIC_Erase(int id)
{
    if (id < 1 || id > PIC_SLOTS) return;
    pics[id].spr = -1;
}

/* Highest slot whose picture currently fills the whole viewport opaquely
 * (story stills).  Everything under it — map, actors, weather, lower stills —
 * is invisible, and on a fill-limited machine drawing 19 stacked fullscreen
 * RLE sheets per frame drops the main loop to ~5% speed (observed on the
 * title slideshow: waits ticking 1 frame per ~20 rendered), so cull it. */
#ifdef RT_DEBUG
void PIC_Dbg(int id, int *spr, int *x, int *y, int *zoom)
{
    pic_t *p;
    if (id < 1 || id > PIC_SLOTS) id = 1;
    p = &pics[id];
    if (spr) *spr = p->spr;
    if (x) *x = p->x;
    if (y) *y = p->y;
    if (zoom) *zoom = p->zoom;
}
#endif

static int spr_opaque(int spr)
{
    int i;
    if (spr < 0) return 0;
#ifdef NOPAQUESPRITES
    for (i = 0; i < NOPAQUESPRITES; i++)
        if (opaque_sprite_tbl[i] == spr) return 1;
#endif
    return 0;
}

int PIC_CoverTop(void)
{
    int i, best = 0;
    for (i = 1; i <= PIC_SLOTS; i++) {
        pic_t *p = &pics[i];
        const sprite_rec_t *sr;
        int zmul, zoom, w, h, dx, dy;
        if (p->spr < 0 || p->spr >= AST_NSPRITES) continue;
        sr = SPRDIR_PTR + p->spr;
        /* mostly-transparent overlays (menu frames, cursors) fill the
           viewport rect but you can still see through them: not a cover */
        if (!spr_opaque(p->spr)) continue;
        zmul = pic_lofi(p->spr) ? 2 : 1;
        zoom = (int)p->zoom * zmul;
        if (zoom < 100) continue;
        w = (int)sr->w * zoom / 100;
        h = (int)sr->h * zoom / 100;
        dx = p->x - w / 2;
        dy = p->y - h / 2 - 8;
        if (dx <= 0 && dy <= 0 && dx + w >= 320 && dy + h >= 224)
            if (i > best) best = i;
    }
    return best;
}

void PIC_Update(void)
{
    int i;
    for (i = 1; i <= PIC_SLOTS; i++) {
        pic_t *p = &pics[i];
        int t;
        if (p->spr < 0 || !p->move_frames) continue;
        if ((int)p->move_frames <= g_ticks) {
            p->move_frames = 0;
            p->x = p->tgtx; p->y = p->tgty; p->zoom = p->tgtzoom;
            continue;
        }
        p->move_frames = (u16)(p->move_frames - g_ticks);
        t = p->move_total - p->move_frames;
        p->x = (s16)(p->fromx + (p->tgtx - p->fromx) * t / p->move_total);
        p->y = (s16)(p->fromy + (p->tgty - p->fromy) * t / p->move_total);
        p->zoom = (s16)(p->fromzoom + (p->tgtzoom - p->fromzoom) * t / p->move_total);
    }
}

void PIC_Draw(void)
{
    int i;
    int top = PIC_CoverTop();       /* slots below it are fully hidden */
    for (i = 1; i <= PIC_SLOTS; i++) {
        pic_t *p = &pics[i];
        const sprite_rec_t *sr;
        int w2, h2, dx, dy, zmul, zoom;
        if (i < top) continue;
        if (p->spr < 0 || p->spr >= AST_NSPRITES) continue;
        sr = SPRDIR_PTR + p->spr;
        /* story stills are stored half-scale (asset budget) and doubled here */
        zmul = pic_lofi(p->spr) ? 2 : 1;
        zoom = (int)p->zoom * zmul;
        w2 = (int)sr->w * zoom / 100 / 2;
        h2 = (int)sr->h * zoom / 100 / 2;
        dx = p->x - w2;
        dy = p->y - h2 - 8;        /* 240 -> 224 crop keeps optical centre */
        if (zoom == 200 && spr_opaque(p->spr))
            V_BlitZoom2Opaque(p->spr, dx, dy);  /* word-expanded, byte tests hoisted */
        else if (zoom == 100 && spr_opaque(p->spr))
            V_BlitOpaque(p->spr, dx, dy);
        else if (zoom == 100)
            V_Sprite(p->spr, 0, 0, sr->w, sr->h, dx, dy);
        else
            V_SpriteScaled(p->spr, dx, dy, zoom);
    }
}
