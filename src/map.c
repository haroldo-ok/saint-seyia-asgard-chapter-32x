/*
 * Asgard Chapter 32X - map scene: panorama, tiles, hero, events, camera.
 */
#include "rt.h"

const map_rec_t *cur_map;
const u8 *map_base;
event_state_t events[MAX_EVENTS];
int nevents;

static const u8  *lay_lo, *lay_up;   /* row-RLE blobs: u32 rowdir[h] + rle */
static const u8  *lay_pa, *lay_te;
/* decoded layer rows, per CPU: the two SH2s render their bands in parallel */
static u16 lrow_buf[2][2][260];
static s16 lrow_id[2][2] = { { -1, -1 }, { -1, -1 } };

/* decode one map row of one layer (cached by row id across frames).
 * The render sweeps call this ONCE per visible row and then walk the row
 * buffer directly - the per-cell call/decode-check used to run ~700x/frame */
static const u16 *lay_row(int layer, int y)
{
    const u8 *base = layer ? lay_up : lay_lo, *src;
    int cpu = V_Cpu();
    u16 *dst;
    int w = cur_map->w, n = 0;
    if (lrow_id[cpu][layer] == y) return lrow_buf[cpu][layer];
    src = base + ((const u32 *)base)[y];
    dst = lrow_buf[cpu][layer];
    while (n < w) {
        u8 t = *src++;
        int c = (t & 0x80) ? ((t & 0x7F) + 2) : (t + 1);
        if (t & 0x80) {
            u16 v = (u16)((src[0] << 8) | src[1]); src += 2;
            while (c-- && n < w) dst[n++] = v;
        } else {
            while (c-- && n < w) { dst[n++] = (u16)((src[0] << 8) | src[1]); src += 2; }
        }
    }
    lrow_id[cpu][layer] = (s16)y;
    return dst;
}
static const event_rec_t *ev_recs;
static const page_rec_t  *ev_pages;

u8 screen_erased;
#ifdef RT_DEBUG
u16 dbg_jobwait, dbg_jobtimeout;   /* slave handshake health */
#endif

/* ----- random encounters (RM2K3 map/area model) ---------------------------
 * Per completed hero tile-step the accumulated terrain encounter_rate is
 * divided by the map's encounter_steps; a progressive probability table
 * (the values EasyRPG measures from RPG_RT) then decides whether a battle
 * starts.  Troop candidates = the map's own encounter list plus every
 * type-2 AREA node of the map tree whose rectangle contains the hero;
 * one of them is picked uniformly at random. */
typedef struct { u16 steps, n_own; u32 off_own; u16 n_area, pad; u32 off_area; } enc_rec_t;
typedef struct { s16 l, t, r, b; u16 n, pad; u32 off;  } enc_area_t;
static const enc_rec_t *enc_rec;
static u16 enc_total;               /* accumulated terrain rates */
static u8  enc_ridx;                /* progressive table row (sticky) */
static u8  wild_enc;                /* running battle came from a step */

#define STEP_UNITS 256
static int step_amount(int speed)
{
    if (speed < 1) speed = 1;
    if (speed > 6) speed = 6;
    return 1 << (1 + speed);
}

/* ------------------------------------------------------------ map load */
static int map_slot(int map_id)
{
    int i;
    for (i = 0; i < AST_NMAPS; i++)
        if (map_id_of[i] == map_id) return i;
    return 0;
}

const page_rec_t *EV_ActivePage(int i);

static int cond_ok(const page_rec_t *p)
{
    if ((p->cflags & 1) && !G.switches[p->sw_a]) return 0;
    if ((p->cflags & 2) && !G.switches[p->sw_b]) return 0;
    if ((p->cflags & 4) && G.vars[p->var_id & (NVARS - 1)] < p->var_value) return 0;
    if ((p->cflags & 8) && G.items[p->item_id % MAX_ITEMS] == 0) return 0;
    if ((p->cflags & 16) && P_Find(p->actor_id) < 0) return 0;
    return 1;
}

const page_rec_t *EV_ActivePage(int i)
{
    int p;
    if (events[i].page == 0) return 0;
    p = events[i].page - 1;
    return ev_pages + ev_recs[i].first_page + p;
}

static void refresh_event(int i)
{
    const event_rec_t *er = ev_recs + i;
    int p, chosen = -1;

    for (p = er->npages - 1; p >= 0; p--) {
        if (cond_ok(ev_pages + er->first_page + p)) { chosen = p; break; }
    }
    if (chosen < 0) {
        events[i].page = 0;
        events[i].active = 0;
        return;
    }
    {
        const page_rec_t *pg = ev_pages + er->first_page + chosen;
        event_state_t *e = &events[i];
        int fresh = (e->page != (u8)(chosen + 1));
        e->page = (u8)(chosen + 1);
        e->active = 1;
        e->spr = pg->spr;
        e->cidx = pg->cidx;
        e->layer = pg->layer;
        e->trigger = pg->trigger;
        e->move_type = pg->move_type;
        e->move_speed = pg->move_speed;
        e->move_freq = pg->move_freq;
        e->animate = pg->anim_type;
        e->code = pg->code;
        if (fresh) {
            e->dir = pg->dir;
            e->pattern = pg->pattern;
            e->ox = e->oy = 0;
            e->moving = 0;
        }
    }
}

#ifdef RT_DEBUG
const page_rec_t *EV_DbgPage(int i)
{
    if (i < 0 || i >= nevents) return 0;
    return ev_pages + ev_recs[i].first_page;
}
#endif

void M_RefreshEvents(void)
{
    int i;
    for (i = 0; i < nevents; i++)
        if (!events[i].erased) refresh_event(i);
}

void M_LoadMap(int map_id, int x, int y)
{
    int slot = map_slot(map_id);
    const u32 *dir = MAPDIR_PTR + slot * 2;
    int i;

    map_base = AST + dir[0];
    cur_map  = (const map_rec_t *)(AST + dir[1]);
    enc_rec = (const enc_rec_t *)(ENCDIR_PTR + slot * 16);
    enc_total = 0; enc_ridx = 0;

    lay_lo = map_base + cur_map->lo;
    lay_up = map_base + cur_map->up;
    lrow_id[0][0] = lrow_id[0][1] = lrow_id[1][0] = lrow_id[1][1] = -1;
    lay_pa = map_base + cur_map->pa;
    lay_te = map_base + cur_map->te;
    ev_recs  = (const event_rec_t *)(map_base + cur_map->ev);
    ev_pages = (const page_rec_t  *)(map_base + cur_map->pg);

    nevents = cur_map->nev;
    if (nevents > MAX_EVENTS) nevents = MAX_EVENTS;

    EV_ClearRoutes();

    for (i = 0; i < nevents; i++) {
        event_state_t *e = &events[i];
        e->active = 0; e->erased = 0; e->page = 0;
        e->x = ev_recs[i].x; e->y = ev_recs[i].y;
        e->ox = e->oy = 0; e->dir = 2; e->pattern = 1; e->anim = 0;
        e->remain = 0; e->sdx = e->sdy = 0;
        e->moving = 0; e->movetick = (u16)(RND(60));
        e->through = 0;
    }

    G.map = (u8)map_id;
    if (x >= 0) { G.px = (u8)x; G.py = (u8)y; }
    G.pox = G.poy = 0; G.pmoving = 0; G.premain = 0;
    if (!G.pspeed) G.pspeed = 4;
    G.psdx = G.psdy = 0;
    G.steps = 0;
    screen_erased = 0;

    EV_OnMapLoaded();
    M_RefreshEvents();
}

/* --------------------------------------------------------- passability */
static int pass_at(int x, int y)
{
    if (x < 0 || y < 0 || x >= cur_map->w || y >= cur_map->h) return 0;
    return lay_pa[y * cur_map->w + x];
}

int M_Terrain(int x, int y)
{
    if (x < 0 || y < 0 || x >= cur_map->w || y >= cur_map->h) return 1;
    return lay_te[y * cur_map->w + x];
}

static const u8 bit_of_dir[4] = { 8, 4, 1, 2 };
static const s8 dx_of_dir[4] = { 0, 1, 0, -1 };
static const s8 dy_of_dir[4] = { -1, 0, 1, 0 };

int M_EventAt(int x, int y)
{
    int i;
    for (i = 0; i < nevents; i++) {
        event_state_t *e = &events[i];
        if (!e->active || e->erased) continue;
        if (e->x == x && e->y == y) return i;
    }
    return -1;
}

int M_Passable(int x, int y, int dir)
{
    int nx = x + dx_of_dir[dir], ny = y + dy_of_dir[dir];
    int from = pass_at(x, y), to = pass_at(nx, ny);
    int bit_from = bit_of_dir[dir];
    int bit_to = bit_of_dir[(dir + 2) & 3];
    int i;

    if (nx < 0 || ny < 0 || nx >= cur_map->w || ny >= cur_map->h) return 0;
    if ((from & bit_from) == 0) return 0;
    if ((to & bit_to) == 0) return 0;

    for (i = 0; i < nevents; i++) {
        event_state_t *e = &events[i];
        if (!e->active || e->erased || e->through) continue;
        if (e->layer != 1) continue;
        if (e->x == nx && e->y == ny) return 0;
    }
    return 1;
}

static void hero_begin_step(int dir)
{
    G.px = (u8)(G.px + dx_of_dir[dir]);
    G.py = (u8)(G.py + dy_of_dir[dir]);
    G.psdx = dx_of_dir[dir];
    G.psdy = dy_of_dir[dir];
    G.premain = STEP_UNITS;
    G.pox = (s8)(-G.psdx * TILE);
    G.poy = (s8)(-G.psdy * TILE);
    G.pmoving = 1;
}

/* --------------------------------------------------------------- hero */

/* ratio thresholds and fixed-point (1/65536) probability modifiers, as
 * measured from RPG_RT: low step density barely rolls, over-due steps roll
 * up to 16x.  Row index is sticky until a battle actually triggers. */
static const u16 enc_thr[7]  = { 20, 40, 60, 100, 140, 160, 180 };
static const u32 enc_pmod[8] = { 4096, 8192, 16384, 32768,
                                 131072, 262144, 524288, 1048576 };

static void encounter_check(void)
{
    int steps, terr, rate, ratio, n = 0, i, k;
    static u16 cand[48];            /* static: stack is precious near loop end */

    if (bt_active || menu_active || EV_Busy() || MSG_Busy()) return;
    if (!enc_rec) return;
    steps = enc_rec->steps;
    if (steps <= 0) return;

    terr = M_Terrain(G.px, G.py);
    rate = (terr >= 0 && terr < (int)(sizeof(terrain_rate) / sizeof(terrain_rate[0])))
           ? (int)terrain_rate[terr] : 100;
    enc_total = (u16)(enc_total + (u16)rate);
    ratio = enc_total / steps;
    while (enc_ridx < 7 && ratio >= enc_thr[enc_ridx]) enc_ridx++;
    if ((u32)RND(65536) >= (enc_pmod[enc_ridx] * (u32)rate) / (100u * (u32)steps))
        return;
    enc_total = 0; enc_ridx = 0;

    if (enc_rec->n_own) {
        const u16 *own = (const u16 *)(ENCTAB_PTR + enc_rec->off_own);
        for (i = 0; i < enc_rec->n_own && n < 48; i++)
            if (own[i] > 0 && own[i] < NTROOPS) cand[n++] = own[i];
    }
    if (enc_rec->n_area) {
        const enc_area_t *a = (const enc_area_t *)(ENCTAB_PTR + enc_rec->off_area);
        for (i = 0; i < enc_rec->n_area; i++, a++) {
            const u16 *tl;
            if (G.px < a->l || G.px >= a->r || G.py < a->t || G.py >= a->b) continue;
            tl = (const u16 *)(ENCTAB_PTR + a->off);
            for (k = 0; k < a->n && n < 48; k++)
                if (tl[k] > 0 && tl[k] < NTROOPS) cand[n++] = tl[k];
        }
    }
    if (!n) return;
    if (BT_Start(cand[RND(n)], 1, 0)) wild_enc = 1;
}

static void start_move(int dir)
{
    G.pdir = (u8)dir;
    if (!M_Passable(G.px, G.py, dir)) {
        int i = M_EventAt(G.px + dx_of_dir[dir], G.py + dy_of_dir[dir]);
        if (i >= 0 && events[i].active && !EV_Busy() &&
            (events[i].trigger == 1 || events[i].trigger == 2))
            EV_Start(i, events[i].code);
        return;
    }
    hero_begin_step(dir);
}

static void hero_update(int ticks)
{
    int i;

    if (G.pmoving) {
        int amount = step_amount(G.pspeed ? G.pspeed : 4) * ticks;
        if (G.premain > amount) G.premain = (u16)(G.premain - amount);
        else G.premain = 0;
        G.pox = (s8)(-G.psdx * (int)(G.premain >> 4));
        G.poy = (s8)(-G.psdy * (int)(G.premain >> 4));
        G.panim_count = (u16)(G.panim_count + amount);
        if (G.panim_count >= STEP_UNITS / 2) {
            G.panim_count = 0;
            G.ppat = (u8)((G.ppat + 1) & 3);
        }
        if (G.premain == 0) {
            G.pox = G.poy = 0;
            G.pmoving = 0;
            G.steps++;
            i = M_EventAt(G.px, G.py);
            if (i >= 0 && !EV_Busy() &&
                (events[i].trigger == 1 || events[i].trigger == 2))
                EV_Start(i, events[i].code);
            if (!EV_Busy()) encounter_check();
        }
        return;
    }

    if (EV_Busy() || MSG_Busy()) return;

    if (pad_now & PAD_UP)         start_move(0);
    else if (pad_now & PAD_RIGHT) start_move(1);
    else if (pad_now & PAD_DOWN)  start_move(2);
    else if (pad_now & PAD_LEFT)  start_move(3);
    else {
        G.ppat = 1;
        if (pad_hit & (PAD_A | PAD_C)) {
            int fx = G.px + dx_of_dir[G.pdir], fy = G.py + dy_of_dir[G.pdir];
            i = M_EventAt(fx, fy);
            if (i < 0) i = M_EventAt(G.px, G.py);
            if (i >= 0 && events[i].active && events[i].trigger == 0) {
                if (events[i].layer != 2)
                    events[i].dir = (u8)((G.pdir + 2) & 3);
                EV_Start(i, events[i].code);
            }
        } else if (pad_hit & PAD_B) {
            if (!G.menu_disabled) MENU_Open();
        }
    }
}

/* ------------------------------------------------------------- events */
static void event_update(int i, int ticks)
{
    event_state_t *e = &events[i];

    if (!e->moving && (!e->active || e->erased)) return;

    if (e->moving) {
        int amount = step_amount(e->move_speed) * ticks;
        if (e->remain > amount) e->remain = (u16)(e->remain - amount);
        else e->remain = 0;
        e->ox = (s8)(-e->sdx * (int)(e->remain >> 4));
        e->oy = (s8)(-e->sdy * (int)(e->remain >> 4));
        e->anim = (u8)(e->anim + (amount >> 3));
        if (e->anim >= 16) { e->anim = 0; e->pattern = (u8)((e->pattern + 1) & 3); }
        if (e->remain == 0) { e->ox = e->oy = 0; e->moving = 0; }
        return;
    }

    if (e->animate == 1 || e->animate == 2) {
        e->anim = (u8)(e->anim + ticks);
        if (e->anim >= 12) { e->anim = 0; e->pattern = (u8)((e->pattern + 1) & 3); }
    }

    if (e->move_type == 1) {
        if (e->movetick > (u16)ticks) { e->movetick = (u16)(e->movetick - ticks); return; }
        e->movetick = (u16)(60 + RND(120));
        {
            int d = RND(4);
            int nx = e->x + dx_of_dir[d], ny = e->y + dy_of_dir[d];
            e->dir = (u8)d;
            if (nx == G.px && ny == G.py) return;
            if (M_EventAt(nx, ny) >= 0) return;
            if (!M_Passable(e->x, e->y, d)) return;
            e->x = (u8)nx; e->y = (u8)ny;
            e->sdx = dx_of_dir[d]; e->sdy = dy_of_dir[d];
            e->remain = STEP_UNITS;
            e->ox = (s8)(-e->sdx * TILE);
            e->oy = (s8)(-e->sdy * TILE);
            e->moving = 1;
        }
    }
}

/* ------------------------------------------------------------- camera */
static void camera_update(void)
{
    s32 cx = (s32)G.px * TILE + G.pox + TILE / 2 - SCR_W / 2;
    s32 cy = (s32)G.py * TILE + G.poy + TILE / 2 - SCR_H / 2;
    s32 maxx = (s32)cur_map->w * TILE - SCR_W;
    s32 maxy = (s32)cur_map->h * TILE - SCR_H;

    if (maxx < 0) cx = maxx / 2; else if (cx > maxx) cx = maxx;
    if (maxy < 0) cy = maxy / 2; else if (cy > maxy) cy = maxy;
    if (maxx >= 0 && cx < 0) cx = 0;
    if (maxy >= 0 && cy < 0) cy = 0;
    G.camx = cx; G.camy = cy;
}

/* ------------------------------------- character helpers for move routes */
int M_Moving(int who)
{
    if (who < 0) return G.pmoving;
    if (who >= nevents) return 0;
    return events[who].moving;
}

void M_SetDir(int who, int dir)
{
    dir &= 3;
    if (who < 0) G.pdir = (u8)dir;
    else if (who < nevents) events[who].dir = (u8)dir;
}

#ifdef RT_DEBUG
u16 dbg_step_ok, dbg_step_fail, dbg_step_calls;
#endif

int M_TryStep(int who, int dir)
{
    dir &= 3;
#ifdef RT_DEBUG
    dbg_step_calls++;
#endif
    if (who < 0) {
        if (!M_Passable(G.px, G.py, dir)) {
#ifdef RT_DEBUG
            dbg_step_fail++;
#endif
            return 0;
        }
        hero_begin_step(dir);
#ifdef RT_DEBUG
        dbg_step_ok++;
#endif
        return 1;
    }
    if (who >= nevents) return 0;
    if (events[who].erased || !events[who].active) return 0;
    {
        event_state_t *e = &events[who];
        int nx = e->x + dx_of_dir[dir], ny = e->y + dy_of_dir[dir];
        if (!e->through) {
            if (!M_Passable(e->x, e->y, dir)) return 0;
            if (nx == G.px && ny == G.py) return 0;
        }
        if (nx < 0 || ny < 0 || nx >= cur_map->w || ny >= cur_map->h) return 0;
        e->x = (u8)nx; e->y = (u8)ny;
        e->sdx = dx_of_dir[dir]; e->sdy = dy_of_dir[dir];
        e->remain = STEP_UNITS;
        e->ox = (s8)(-e->sdx * TILE);
        e->oy = (s8)(-e->sdy * TILE);
        e->moving = 1;
        return 1;
    }
}

int M_DirTo(int who, int towards_hero)
{
    int cx, cy, dx, dy, d;
    if (who < 0) return G.pdir;
    if (who >= nevents) return 2;
    cx = events[who].x; cy = events[who].y;
    dx = G.px - cx; dy = G.py - cy;
    if (dx * dx > dy * dy) d = (dx > 0) ? 1 : 3;
    else                   d = (dy > 0) ? 2 : 0;
    if (!towards_hero) d = (d + 2) & 3;
    return d;
}

void M_SetSpeed(int who, int delta)
{
    if (who < 0) {
        int sp = (G.pspeed ? G.pspeed : 4) + delta;
        if (sp < 1) sp = 1;
        if (sp > 6) sp = 6;
        G.pspeed = (u8)sp;
        return;
    }
    if (who >= nevents) return;
    {
        int s = events[who].move_speed + delta;
        if (s < 1) s = 1;
        if (s > 6) s = 6;
        events[who].move_speed = (u8)s;
    }
}

void M_SetGraphic(int who, int spr, int cidx)
{
    if (who < 0 || who >= nevents) return;
    events[who].spr = (u16)spr;
    events[who].cidx = (u8)cidx;
}

void M_SetThrough(int who, int on)
{
    if (who < 0 || who >= nevents) return;
    events[who].through = (u8)on;
}

/* ------------------------------------------------------------- update */
int g_ticks = 1;
static int logic_ticks = 1;

void M_SetTicks(int t) { logic_ticks = t; g_ticks = t; }

void M_Update(void)
{
    int i;

#ifdef RT_DEBUG
    { extern u16 dbg_mu; dbg_mu++; }
#endif
    V_TintStep();
    PIC_Update();

#ifdef PROF_NOUPD2
    /* measurement gate: on the perf map, skip all of M_Update except tint/pic
       so the harness windows attribute loop time to update vs render+flip */
    if (G.map == 2) { camera_update(); return; }
#endif
#ifdef PROF_NOEVT2
    /* measurement gate: on the perf map, skip only the 252-event tick loop */
    if (G.map == 2) {
        if (bt_active) {
        BT_Update();
        if (!bt_active && wild_enc) {
            /* random encounter: no interpreter handlers; defeat = game over */
            wild_enc = 0;
            if (bt_result == 3) req_gameover = 1;
        }
        return;
    }
        if (menu_active) { MENU_Update(); return; }
        if (MSG_Busy()) MSG_Update();
        if (numinput_active) { extern void MSG_NumInputUpdate(void); MSG_NumInputUpdate(); }
        EV_CheckAuto();
        EV_Update();
        EV_RouteUpdate(logic_ticks);
        if (!MSG_Busy() && !EV_Busy()) hero_update(logic_ticks);
        else if (G.pmoving) hero_update(logic_ticks);
        camera_update();
        return;
    }
#endif

    if (bt_active) {
        BT_Update();
        if (!bt_active && wild_enc) {
            /* random encounter: no interpreter handlers; defeat = game over */
            wild_enc = 0;
            if (bt_result == 3) req_gameover = 1;
        }
        return;
    }
    if (menu_active) { MENU_Update(); return; }

    if (MSG_Busy()) {
#ifdef RT_DEBUG
        { extern u16 dbg_msgbranch; dbg_msgbranch++; }
#endif
        MSG_Update();
    }
    if (numinput_active) {
        extern void MSG_NumInputUpdate(void);
        MSG_NumInputUpdate();
    }

    EV_CheckAuto();
    EV_Update();
    EV_RouteUpdate(logic_ticks);

    if (!MSG_Busy() && !EV_Busy()) {
#ifdef RT_DEBUG
        { extern u16 dbg_hero; dbg_hero++; }
#endif
        hero_update(logic_ticks);
    } else if (G.pmoving)
        hero_update(logic_ticks);

    for (i = 0; i < nevents; i++)
        event_update(i, logic_ticks);

    camera_update();
}

/* ------------------------------------------------------------- render */
static void draw_charsprite(int spr, int cidx, int dir, int pattern, int sx, int sy)
{
    int cx, cy, fx, fy;
    static const u8 pat_of[4] = { 1, 0, 1, 2 };
    if (spr == 0xFFFF) return;
    cx = (cidx & 3) * 72;
    cy = ((cidx >> 2) & 1) * 128;
    fx = cx + pat_of[pattern & 3] * 24;
    fy = cy + (dir & 3) * 32;
    V_Sprite(spr, fx, fy, 24, 32, sx, sy);
}

/* the hero's own sheet: default from actor, overridable by events */
static void draw_hero(int px, int py)
{
    int spr, cidx;
    if (G.hero_hidden) return;
    if (G.hero_spr) { spr = G.hero_spr; cidx = G.hero_cidx; }
    else if (G.nparty) { spr = actor_db[G.party[0].id].spr; cidx = actor_db[G.party[0].id].cidx; }
    else return;
    draw_charsprite(spr, cidx, G.pdir, G.ppat, px, py);
}

/* parallax panorama, scrolled at half rate, wrapped per axis.
 *
 * Perf: a 320x224 screen wraps a 16x16 looping sheet 280x per frame; the old
 * transparent V_Sprite path re-decoded every row and byte-tested every pixel
 * (~6.5 vblanks on the village map - 3/4 of the entire main loop).  Small
 * sheets are now decoded ONCE into a per-CPU cache and blit_row'd out; big
 * opaque sheets blit via V_BlitOpaque; only truly transparent sheets take
 * the old path. (A Doom-32XR-style "hoist everything out of the loop".) */
static u8 pano_cache[2][32 * 32];
static s16 pano_cache_id[2] = { -1, -1 };

/* who draws the panorama this frame:
 * 0 = nobody (map fills the viewport: under the engine's opaque lower
 *     layer pass the panorama is never visible - skipping it changes no
 *     pixel), 1 = master pre-pass (whole-image LZ sheet: the shared decode
 *     slot forbids band rendering), 2 = both CPUs banded */
static int pano_mode;

static int pano_is_lz(int spr)
{
    return *(const u32 *)(SPRPX_PTR + SPRDIR_PTR[spr].off) == 0xFFFFFFFFu;
}

static void draw_panorama(void)
{
    const sprite_rec_t *sr;
    int px, py, x, y, cpu;
    if (cur_map->pan_id < 0) return;
    sr = SPRDIR_PTR + cur_map->pan_id;
    px = (int)(G.camx >> 1);
    py = (int)(G.camy >> 1);
    if (cur_map->pan_flags & 1) {
        px %= sr->w;
        if (px < 0) px += sr->w;
    }
    if (cur_map->pan_flags & 2) {
        py %= sr->h;
        if (py < 0) py += sr->h;
    }
    if (cur_map->pan_flags == 3 && sr->w <= 32 && sr->h <= 32 &&
        V_SpriteIsOpaque(cur_map->pan_id)) {
        /* small wrapping opaque sheet: whole-sheet decode cache + blits */
        int yy, sx0, sy0;
        u8 *csh;
        cpu = V_Cpu();
        if (pano_cache_id[cpu] != (s16)cur_map->pan_id) {
            for (yy = 0; yy < (int)sr->h; yy++) {
                const u8 *s;
                s = V_SprRow(sr, yy);
                if (!s) return;
                if ((int)sr->w > 32) return;
                { int k; for (k = 0; k < (int)sr->w; k++)
                    pano_cache[cpu][yy * sr->w + k] = s[k]; }
            }
            pano_cache_id[cpu] = (s16)cur_map->pan_id;
        }
        csh = pano_cache[cpu];
        sy0 = -(py > 0 ? py : 0);
        sx0 = -px;
        {
            int band_lo = 0, band_hi = SCR_H;
            V_GetBand(cpu, &band_lo, &band_hi);
            for (y = sy0; y < SCR_H; y += sr->h) {
                int ry0 = 0, ry1 = sr->h, yy2;
                if (y < 0) ry0 = -y;
                if (y + ry1 > SCR_H) ry1 = SCR_H - y;
                if (y + ry0 < band_lo) ry0 = band_lo - y;
                if (y + ry1 > band_hi) ry1 = band_hi - y;
                if (ry0 >= ry1) continue;
                for (x = sx0; x < SCR_W; x += sr->w) {
                    int rx0 = 0, rx1 = sr->w, n;
                    u8 *d;
                    const u8 *srow;
                    if (x < 0) rx0 = -x;
                    if (x + rx1 > SCR_W) rx1 = SCR_W - x;
                    if (rx0 >= rx1) continue;
                    n = rx1 - rx0;
                    d = backbuf + (y + ry0) * SCR_W + x + rx0;
                    srow = csh + ry0 * sr->w + rx0;
                    for (yy2 = ry0; yy2 < ry1; yy2++) {
                        V_BlitRow(d, srow, n);
                        d += SCR_W; srow += sr->w;
                    }
                }
            }
        }
        return;
    }
    if (V_SpriteIsOpaque(cur_map->pan_id)) {
        for (y = (cur_map->pan_flags & 2) ? -py : -(py > 0 ? py : 0); y < SCR_H; y += sr->h)
            for (x = (cur_map->pan_flags & 1) ? -px : 0; x < SCR_W; x += sr->w)
                V_BlitOpaque(cur_map->pan_id, x, y);
        return;
    }
    for (y = (cur_map->pan_flags & 2) ? -py : -(py > 0 ? py : 0); y < SCR_H; y += sr->h)
        for (x = (cur_map->pan_flags & 1) ? -px : 0; x < SCR_W; x += sr->w)
            V_Sprite(cur_map->pan_id, 0, 0, sr->w, sr->h, x, y);
}

/* ------------------------------------------------------------------ world
 * The band-renderable portion of the frame (lower/upper tiles, event
 * sprites, above-hero tiles).  Both SH2s run this concurrently on disjoint
 * backbuf bands - d32xr splits sprite drawing by screen half the same way
 * (Mars_R_BeginDrawSprites over COMM) - so everything stateful here is
 * either ROM, read-only shared state (G/events), or per-CPU buffers
 * (lrow_buf, linebuf, the tile-cache slot partition).
 *
 * Invariant calculations were hoisted out of every loop nest (user ask):
 * the visible cell span is computed once per frame instead of per cell,
 * layer rows decode once per row instead of once per cell, screen X walks
 * by += TILE, passability/upper rows are pre-indexed, and the three
 * 252-event scans + 15x252 Y-sort scan collapsed into a single pass that
 * buckets events for the draw order the original loops produced. */
#define EV_BUCKET_MAX 128
static void draw_world(int x0, int y0, int ox, int oy, int w, int h)
{
    int x, y, i;
    /* stack locals, NOT statics: both SH2s run this function at the same
       time on different bands (~900 bytes total, well within the stacks) */
    u16 abv_t[64];
    s8  abv_x[64], abv_y[64];
    u8  ev_lo[EV_BUCKET_MAX], ev_hi[EV_BUCKET_MAX];
    u8  same_y[EV_BUCKET_MAX], same_i[EV_BUCKET_MAX];
    int nabv = 0;

    /* band panorama (modes 0 and 1 are handled by M_Render itself) */
    if (pano_mode == 2)
        draw_panorama();

    /* visible cell span, computed ONCE for both layer sweeps */
    int cl = -1, cr = SCR_W / TILE + 1;
    int ct = -1, cb = SCR_H / TILE + 1;
    if (x0 + cl < 0) cl = -x0;
    if (x0 + cr > w - 1) cr = w - 1 - x0;
    if (y0 + ct < 0) ct = -y0;
    if (y0 + cb > h - 1) cb = h - 1 - y0;

    /* lower layer: row decoded once, then a straight u16 walk */
#ifndef REN_NOLOW
    for (y = ct; y <= cb; y++) {
        const u16 *rp = lay_row(0, y0 + y) + (x0 + cl);
        int dy = y * TILE - oy;
        int dxv = cl * TILE - ox;
        for (x = cl; x <= cr; x++, dxv += TILE)
            V_Tile(dxv, dy, *rp++, 0);
    }
#endif
    /* upper layer (below-hero part).  Above-hero cells are deferred into a
       tiny spill list instead of a second full sweep later */
#ifndef REN_NOUP
    for (y = ct; y <= cb; y++) {
        const int my = y0 + y;
        const u16 *rp = lay_row(1, my) + (x0 + cl);
        const u8 *pa = lay_pa + my * w + (x0 + cl);
        int dy = y * TILE - oy;
        int dxv = cl * TILE - ox;
        for (x = cl; x <= cr; x++, dxv += TILE) {
            u16 t = *rp++;
            u8 above = *pa++;
            if (!t) continue;
            if (above & 0x80) {
                if (nabv < 64) {
                    abv_t[nabv] = t;
                    abv_x[nabv] = (s8)x;
                    abv_y[nabv] = (s8)y;
                    nabv++;
                }
                continue;
            }
            V_Tile(dxv, dy, t, 1);
        }
    }
#endif

    /* events: ONE pass buckets all three draw groups (was: three 252-event
       scans plus a 15x252 nested Y-sort scan per frame) */
#ifndef REN_NOSPR
    {
        int nlo = 0, nhi = 0, nsame = 0;
        int hero_y, drawn_hero = 0;
        int yb0 = y0 - 2, yb1 = y0 + SCR_H / TILE + 3;
        int camx = (int)G.camx, camy = (int)G.camy;
        if (yb0 < 0) yb0 = 0;
        if (yb1 > h - 1) yb1 = h - 1;

        for (i = 0; i < nevents; i++) {
            event_state_t *e = &events[i];
            if (!e->active || e->erased) continue;
            if (e->layer == 0) {
                if (nlo < EV_BUCKET_MAX) { ev_lo[nlo++] = (u8)i; }
            } else if (e->layer == 2) {
                if (nhi < EV_BUCKET_MAX) { ev_hi[nhi++] = (u8)i; }
            } else if (e->y >= yb0 && e->y <= yb1) {
                if (nsame < EV_BUCKET_MAX) {
                    same_y[nsame] = (u8)e->y;
                    same_i[nsame] = (u8)i;
                    nsame++;
                }
            }
        }

        /* events below the hero */
        for (i = 0; i < nlo; i++) {
            event_state_t *e = &events[ev_lo[i]];
            draw_charsprite(e->spr, e->cidx, e->dir, e->pattern,
                            e->x * TILE + e->ox - camx - 4,
                            e->y * TILE + e->oy - camy - 16);
        }

        /* same-level events and the hero, sorted by Y (bucket order keeps
           the original index order inside each row) */
        hero_y = G.py * TILE + G.poy;
        for (y = yb0; y <= yb1; y++) {
            for (i = 0; i < nsame; i++) {
                event_state_t *e;
                if (same_y[i] != y) continue;
                e = &events[same_i[i]];
                if (!drawn_hero && hero_y <= y * TILE) {
                    draw_hero(G.px * TILE + G.pox - camx - 4,
                              hero_y - camy - 16);
                    drawn_hero = 1;
                }
                draw_charsprite(e->spr, e->cidx, e->dir, e->pattern,
                                e->x * TILE + e->ox - camx - 4,
                                e->y * TILE + e->oy - camy - 16);
            }
        }
        if (!drawn_hero)
            draw_hero(G.px * TILE + G.pox - camx - 4,
                      hero_y - camy - 16);

        /* events above everything */
        for (i = 0; i < nhi; i++) {
            event_state_t *e = &events[ev_hi[i]];
            draw_charsprite(e->spr, e->cidx, e->dir, e->pattern,
                            e->x * TILE + e->ox - camx - 4,
                            e->y * TILE + e->oy - camy - 16);
        }
    }
#endif

    /* upper tiles marked "above hero": drawn from the spill list */
#ifndef REN_NOUP2
    while (nabv > 0) {
        nabv--;
        V_Tile((int)abv_x[nabv] * TILE - ox, (int)abv_y[nabv] * TILE - oy,
               abv_t[nabv], 1);
    }
#endif
}

/* slave SH2 entry: render the top band of the current frame (sound.c's
 * slave loop calls this when the master posts a render job) */
void M_RenderSlaveBand(void)
{
#ifndef REN_SLVIDLE
    int x0 = (int)(G.camx >> 4), y0 = (int)(G.camy >> 4);
    draw_world(x0, y0, (int)(G.camx & 15), (int)(G.camy & 15),
               cur_map->w, cur_map->h);
#endif
}

void M_Render(void)
{
#ifdef RT_DEBUG
    { extern u16 dbg_render; dbg_render++; }
#endif
    static u16 job_seq;
    int x0 = (int)(G.camx >> 4), y0 = (int)(G.camy >> 4);
    int ox = (int)(G.camx & 15), oy = (int)(G.camy & 15);
    int w = cur_map->w, h = cur_map->h;

    if (screen_erased) {
        V_Clear(C_BLACK);
        PIC_Draw();
        if (MSG_Busy()) MSG_Draw();
        if (numinput_active) {
            extern void MSG_NumInputDraw(void);
            MSG_NumInputDraw();
        }
        return;
    }

#ifdef PROF_NORENDER
    PIC_Draw();
    if (MSG_Busy()) MSG_Draw();
    return;
#endif

    /* an opaque fullscreen story still hides the whole world: skip it all */
    if (PIC_CoverTop()) {
        PIC_Draw();
        if (MSG_Busy()) MSG_Draw();
        if (numinput_active) {
            extern void MSG_NumInputDraw(void);
            MSG_NumInputDraw();
        }
        if (menu_active) MENU_Render();
        return;
    }

    /* decide the panorama's fate once, on the master, before the job post */
    pano_mode = 0;
#ifndef PROF_NOPAN
    if (cur_map->pan_id >= 0 && !(cur_map->pan_flags & 128)) {
        int fills = (w * TILE >= SCR_W && h * TILE >= SCR_H);
        if (!fills) {
            if (pano_is_lz(cur_map->pan_id)) {
                /* LZ sheets decode into a single shared slot: master only */
                pano_mode = 1;
                V_SetBand(0, 0, SCR_H);
                draw_panorama();
            } else {
                pano_mode = 2;      /* both CPUs blit their own band */
            }
        }
    }
#endif

#ifdef PROF_NOSLV
    V_SetBand(0, 0, SCR_H);
    draw_world(x0, y0, ox, oy, w, h);
#else
    /* dual-SH2 band split (Doom 32X Resurrection style): post the job on
     * COMM0, render our own bottom band meanwhile, then wait for the slave
     * to ack (it clears COMM0 when done - its Mars_R_SecWait equivalent) */
    {
        volatile u32 guard = 0;
        MARS_SYS_COMM0 = (u16)(0xA000 | (job_seq++ & 0x0FFF));
        V_SetBand(0, 112, SCR_H);
        draw_world(x0, y0, ox, oy, w, h);
        while (MARS_SYS_COMM0 != 0 && guard++ < 4000000u)
            ;
#ifdef RT_DEBUG
        { extern u16 dbg_jobwait; if (guard > 2000) dbg_jobwait++; }
        { extern u16 dbg_jobtimeout; if (guard >= 4000000u) dbg_jobtimeout++; }
#endif
        V_SetBand(0, 0, SCR_H);
    }
#endif

    /* weather sits above the world, pictures above weather, dialog on top */
    WTH_Draw();
    PIC_Draw();
    if (MSG_Busy()) MSG_Draw();
    if (numinput_active) {
        extern void MSG_NumInputDraw(void);
        MSG_NumInputDraw();
    }
    if (menu_active) MENU_Render();
}
