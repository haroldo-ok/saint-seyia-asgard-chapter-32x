/*
 * Asgard Chapter 32X - RPG Maker 2003 event interpreter.
 *
 * Executes the bytecode produced by tools/convert.py. Extends the Raintown
 * engine's subset to what Saint Seiya RPG - Asgard Chapter actually uses
 * (audit in docs/AUDIT.txt): wide vars/switches, waits, pictures, tints,
 * flashes, shakes, weather, key input, input number, loops, labels, battle
 * encounters with victory/defeat handlers, and troop-script commands
 * (monster HP / hidden monsters / terminate battle).
 *
 * Param layouts follow EasyRPG Player's game_interpreter*.cpp (the user's
 * reference interpreter); behaviour is re-implemented for the SH-2.
 */
#include "rt.h"

interp_t IP;
u8 req_title;
u8 req_gameover;
u16 last_sound;

/* ---- forced move routes ------------------------------------------- */
#define ROUTE_HERO MAX_EVENTS

typedef struct {
    const s16 *m;
    u16 n, i;
    u8  active, repeat, freq;
    u16 wait;
} route_t;

static route_t routes[MAX_EVENTS + 1];

/* ---- interpreter slots ----------------------------------------------
 * RM2K3 runs every active parallel page simultaneously, each on its own
 * interpreter.  A single shared interpreter let any long autostart (intro
 * slideshows) starve every parallel page forever, and one shared parallel
 * slot still let simultaneous pages starve each other (observed on map 47:
 * the option menu page and its backdrop-animation page).  Slot 0 = main
 * (autostart, touch, action, battle pages); slots 1..NPAR = parallel pool,
 * one bound slot per live parallel page. */
#define CALL_DEPTH 8
typedef struct { const cmd_hdr_t *pc; u8 event; } frame_t;
#define LOOP_DEPTH 6

typedef struct {
    interp_t *ip;                   /* &IP (main) or &PARIP[k] (parallel pool) */
    frame_t stack[CALL_DEPTH]; u8 sp;
    const cmd_hdr_t *loop_stack[LOOP_DEPTH]; u8 loop_sp;
    u8 pending_choice; u8 choice_indent; const cmd_hdr_t *choice_base;
    u16 keywait_var;
    int ni_state;
    u8 pending_battle; const cmd_hdr_t *battle_enc;
    u8 rr;                          /* round-robin cursor, per slot */
    u16 bind;                       /* parallel pool: bound event / common key */
    u32 base_off;                   /* code offset the slot was started with */
} slot_t;

/* RM2K3 runs every active parallel page simultaneously.  Slot 0 is the main
 * interpreter (autostart / action / touch / battle pages); slots 1..NPAR are
 * a pool serving one parallel page each, bound to the event (or common event)
 * they run — without this the title menu page and its animation page starve
 * each other and the title screen locks up. */
#define NPAR      6
#define SLOT_FREE 0xFFFF
#define PAR_COMMON(i) ((u16)(0x8000 | (i)))

static interp_t PARIP[NPAR];        /* parallel pool interpreters */
static slot_t SL[1 + NPAR];
static slot_t *cur;
static u8 slots_ready;

static u16 proceed_wait;
static u8 battle_escape_mode, battle_defeat_mode;
static s32 mem_map = -1, mem_x, mem_y;
static s32 timer1, timer1_on;           /* TimerOperation (rare) */

static void slots_init(void)
{
    int k;
    if (slots_ready) return;
    slots_ready = 1;
    memset(SL, 0, sizeof(SL));
    for (k = 0; k < 1 + NPAR; k++) {
        SL[k].ip = (k == 0) ? &IP : &PARIP[k - 1];
        SL[k].ni_state = -1;
        SL[k].bind = SLOT_FREE;
    }
}

/* From here on, \`IP\` names the CURRENT slot's interpreter state, so the
   (single-slot legacy) command dispatcher below runs unchanged per slot. */
#define IP (*cur->ip)

#define SLOT_BUSY(sl)     ((sl)->ip->active || MSG_Busy() || bt_active || numinput_active || (sl)->keywait_var)

/* world gate: hero/menu movement blocked by the MAIN slot or the shared UI */
int EV_Busy(void)
{
    slots_init();
    return SLOT_BUSY(&SL[0]);
}

#ifdef RT_DEBUG
u16 dbg_starts, dbg_ends;
u16 dbg_evu, dbg_wt0, dbg_mu;
u16 dbg_prune, dbg_prune_why, dbg_prune_pc, dbg_prune_off;
u16 dbg_choice_resolved;
u16 dbg_msgbranch, dbg_hero, dbg_render, dbg_flip;
u32 dbg_laststart, dbg_lastend;
u16 dbg_ring[8];
u8 dbg_ri;

void EV_DbgSlot(int k, int *active, int *ev, s32 *pc, s32 *code,
                int *wf, int *bind, int *kw)
{
    slot_t *sl;
    slots_init();
    if (k < 0 || k > NPAR) k = 0;
    sl = &SL[k];
    if (active) *active = sl->ip->active;
    if (ev)     *ev = (s8)sl->ip->event;
    if (pc)     *pc = sl->ip->pc ? (s32)((const u8 *)sl->ip->pc - (AST + AST_OFF_CODE)) : -1;
    if (code)   *code = (sl->ip->active && sl->ip->pc) ? (s32)sl->ip->pc->code : -1;
    if (wf)     *wf = sl->ip->wait_frames;
    if (bind)   *bind = sl->bind;
    if (kw)     *kw = sl->keywait_var;
}
#endif

static void start_on(slot_t *sl, int event_index, u32 code_off)
{
    if (sl->ip->active) return;
#ifdef RT_DEBUG
    dbg_starts++;
    dbg_laststart = ((u32)(sl - SL) << 28) | (code_off & 0x0FFFFFFF);
#endif
    sl->ip->pc = (const cmd_hdr_t *)(CODE_PTR + code_off);
    sl->ip->base = sl->ip->pc;
    sl->ip->active = 1;
    sl->ip->event = (u8)event_index;
    sl->ip->battle_ctx = 0;
    sl->ip->wait_frames = 0;
    sl->base_off = code_off;
    sl->sp = 0;
    sl->loop_sp = 0;
    sl->pending_choice = 0;
    sl->pending_battle = 0;
    sl->keywait_var = 0;
}

void EV_Start(int event_index, u32 code_off)
{
    slots_init();
    start_on(&SL[0], event_index, code_off);   /* main slot (touch/action/etc) */
}

void EV_StartParallel(int event_index, u32 code_off)
{
    slots_init();
    start_on(&SL[1], event_index, code_off);
}

void EV_StartCommonOn(int slot, int common_index)
{
    const u8 *ce = AST + AST_OFF_COMMON + common_index * 12;
    u32 off = *(const u32 *)(ce + 8);
    slots_init();
    start_on(slot ? &SL[1] : &SL[0], 0xFF, off);
}

void EV_StartCommon(int common_index)
{
    EV_StartCommonOn(0, common_index);
}

void EV_StartBattlePage(u32 code_off)
{
    slots_init();
    start_on(&SL[0], 0xFE, code_off);
    SL[0].ip->battle_ctx = 1;
}

static const cmd_hdr_t *skip_to(const cmd_hdr_t *c, int indent, u16 a, u16 b)
{
    for (;;) {
        if (c->code == 0xFFFF) return c;
        if (c->indent == indent && (c->code == a || c->code == b))
            return CMD_NEXT(c);
        c = CMD_NEXT(c);
    }
}

static const cmd_hdr_t *find_at(const cmd_hdr_t *c, int indent, u16 code, int param0)
{
    for (;;) {
        if (c->code == 0xFFFF) return 0;
        if ((indent < 0 || c->indent == indent) && c->code == code) {
            if (param0 < 0 || (c->nparams > 0 && CMD_PARAMS(c)[0] == param0))
                return c;
        }
        c = CMD_NEXT(c);
    }
}

static s32 *varptr(s32 id) { return &G.vars[id & (NVARS - 1)]; }
static u8  *swptr(s32 id)  { static u8 z; if (id < 1 || id >= NSWITCHES) return &z; return (u8 *)&G.switches[id]; }

static s32 value_or_var(int mode, s32 v)
{
    return mode ? G.vars[v & (NVARS - 1)] : v;
}

static int compare(s32 a, s32 b, int op)
{
    switch (op) {
    case 0: return a == b;
    case 1: return a >= b;
    case 2: return a <= b;
    case 3: return a > b;
    case 4: return a < b;
    case 5: return a != b;
    }
    return 0;
}

static void set_route(int who, const s16 *moves, int n, int freq, int repeat)
{
    route_t *r;
    if (who < 0 || who > MAX_EVENTS) return;
    r = &routes[who];
    r->m = moves; r->n = (u16)n; r->i = 0;
    r->active = (u8)(n > 0);
    r->repeat = (u8)repeat;
    r->freq = (u8)freq;
    r->wait = 0;
}

static int route_target(int id)
{
    if (id == 10001) return ROUTE_HERO;
    if (id == 10005 || id == 0) return IP.event == 0xFF ? -1 : IP.event;
    if (id >= 1 && id <= nevents) return id - 1;
    return -1;
}

#ifdef RT_DEBUG
int EV_DbgRoute(int *who, int *i, int *n, int *wait)
{
    int w;
    for (w = 0; w <= MAX_EVENTS; w++)
        if (routes[w].active) {
            *who = w; *i = routes[w].i; *n = routes[w].n; *wait = routes[w].wait;
            return 1;
        }
    return 0;
}
#endif

void EV_ClearRoutes(void)
{
    int i;
    for (i = 0; i <= MAX_EVENTS; i++) {
        routes[i].active = 0;
        routes[i].m = 0;
        routes[i].n = routes[i].i = routes[i].wait = 0;
    }
}

int EV_RoutesActive(void)
{
    int i;
    for (i = 0; i <= MAX_EVENTS; i++)
        if (routes[i].active) return 1;
    return 0;
}

/* map.c helpers */
int  M_TryStep(int who, int dir);
int  M_Moving(int who);
void M_SetDir(int who, int dir);
int  M_DirTo(int who, int towards_hero);
void M_SetSpeed(int who, int delta);
void M_SetGraphic(int who, int spr, int cidx);
void M_SetThrough(int who, int on);

void EV_RouteUpdate(int ticks)
{
    int w;
    for (w = 0; w <= MAX_EVENTS; w++) {
        route_t *r = &routes[w];
        int who = (w == ROUTE_HERO) ? -1 : w;
        int guard = 8;
        if (!r->active) continue;
        if (r->wait) { r->wait = (u16)(r->wait > ticks ? r->wait - ticks : 0); continue; }
        if (M_Moving(who)) continue;

        while (guard-- > 0 && r->active && !M_Moving(who) && !r->wait) {
            s32 cmd, a, b;
            if (r->i >= r->n) {
                if (r->repeat) r->i = 0;
                else { r->active = 0; break; }
            }
            cmd = r->m[r->i * 3];
            a   = r->m[r->i * 3 + 1];
            b   = r->m[r->i * 3 + 2];
            r->i++;
            switch (cmd) {
            case 0: case 1: case 2: case 3:
                M_SetDir(who, (int)cmd);
                M_TryStep(who, (int)cmd);
                break;
            case 8: { int d = RND(4); M_SetDir(who, d); M_TryStep(who, d); break; }
            case 9: { int d = M_DirTo(who, 1); M_SetDir(who, d); M_TryStep(who, d); break; }
            case 10:{ int d = M_DirTo(who, 0); M_SetDir(who, d); M_TryStep(who, d); break; }
            case 11: M_TryStep(who, (who < 0) ? G.pdir : events[who].dir); break;
            case 12: case 13: case 14: case 15:
                M_SetDir(who, (int)cmd - 12); break;
            case 16: M_SetDir(who, (((who < 0) ? G.pdir : events[who].dir) + 1) & 3); break;
            case 17: M_SetDir(who, (((who < 0) ? G.pdir : events[who].dir) + 3) & 3); break;
            case 18: M_SetDir(who, (((who < 0) ? G.pdir : events[who].dir) + 2) & 3); break;
            case 19: M_SetDir(who, (((who < 0) ? G.pdir : events[who].dir) + 1 + 2 * RND(2)) & 3); break;
            case 20: M_SetDir(who, RND(4)); break;
            case 21: M_SetDir(who, M_DirTo(who, 1)); break;
            case 22: M_SetDir(who, M_DirTo(who, 0)); break;
            case 23: r->wait = 20; break;
            case 24: case 25: break;
            case 26: case 27: break;
            case 28: M_SetSpeed(who, +1); break;
            case 29: M_SetSpeed(who, -1); break;
            case 30: case 31: break;
            case 32: *swptr(a) = 1; M_RefreshEvents(); break;
            case 33: *swptr(a) = 0; M_RefreshEvents(); break;
            case 34: M_SetGraphic(who, (int)b, (int)a); break;
            case 35: if (b >= 0) S_Play((int)b); break;
            case 36: M_SetThrough(who, 1); break;
            case 37: M_SetThrough(who, 0); break;
            default: break;
            }
        }
    }
}

/* ------------------------------------------------------------ execute */
static void end_event(void)
{
#ifdef RT_DEBUG
    extern u16 dbg_ends;
    dbg_ends++;
    dbg_lastend = ((u32)(cur - SL) << 28) | (cur->base_off & 0x0FFFFFFF);
#endif
    if (cur->sp > 0) {
        cur->sp--;
        cur->ip->pc = cur->stack[cur->sp].pc;
        cur->ip->event = cur->stack[cur->sp].event;
        return;
    }
    cur->ip->active = 0;
    if (cur != &SL[0]) cur->bind = SLOT_FREE;   /* release the pool slot */
}

static void exec_message(const cmd_hdr_t *c)
{
    MSG_Begin();
    MSG_AddLine(CMD_STR(c));
    c = CMD_NEXT(c);
    while (c->code == 20110) {
        MSG_AddLine(CMD_STR(c));
        c = CMD_NEXT(c);
    }
    MSG_Ready();
    cur->ip->pc = c;
}

static void exec_choice(const cmd_hdr_t *c)
{
    const char *opts[4];
    static char buf[4][40];
    const cmd_hdr_t *p = CMD_NEXT(c);
    int n = 0, i;
    int indent = c->indent;

    while (n < 4) {
        const cmd_hdr_t *o = find_at(p, indent, 20140, n);
        if (!o) break;
        {
            const char *s = CMD_STR(o);
            for (i = 0; i < 39 && s[i]; i++) buf[n][i] = s[i];
            buf[n][i] = 0;
            opts[n] = buf[n];
        }
        n++;
    }
    if (n == 0) { cur->ip->pc = CMD_NEXT(c); return; }

    MSG_Choices(opts, n, (int)CMD_PARAMS(c)[0]);
    cur->pending_choice = 1;
    cur->choice_indent = (u8)indent;
    cur->choice_base = c;
    cur->ip->pc = CMD_NEXT(c);
}

/* iterate the actors a 104xx command targets */
static int next_target_actor(s32 ttype, s32 id, int *k)
{
    if (ttype == 0) {                       /* whole party */
        if (*k >= G.nparty) return -1;
        return G.party[(*k)++].id;
    }
    if (*k) return -1;
    (*k)++;
    return (int)value_or_var(ttype == 2 ? 1 : 0, id);
}

static void exec_control_switch(const cmd_hdr_t *c)
{
    const s16 *p = CMD_PARAMS(c);
    int start, end, i, op = (int)p[3];
    if (p[0] == 0) { start = end = (int)p[1]; }
    else if (p[0] == 1) { start = (int)p[1]; end = (int)p[2]; }
    else { start = end = (int)G.vars[p[1] & (NVARS - 1)]; }
    for (i = start; i <= end; i++) {
        u8 *s = swptr(i);
        if (op == 0) *s = 1;
        else if (op == 1) *s = 0;
        else *s = (u8)!*s;
    }
    M_RefreshEvents();
}

static void exec_control_var(const cmd_hdr_t *c)
{
    const s16 *p = CMD_PARAMS(c);
    int start, end, i, op = (int)p[3];
    s32 v = 0;

    switch (p[4]) {
    case 0: v = p[5]; break;
    case 1: v = G.vars[p[5] & (NVARS - 1)]; break;
    case 2: v = G.vars[G.vars[p[5] & (NVARS - 1)] & (NVARS - 1)]; break;
    case 3: {
        s32 lo = p[5], hi = p[6];
        if (hi < lo) { s32 t = lo; lo = hi; hi = t; }
        v = lo + RND(hi - lo + 1);
        break;
    }
    case 4: v = G.items[p[5] % MAX_ITEMS]; break;
    case 5: {
        int slot = P_Find((int)p[5]);
        if (slot >= 0) {
            switch (p[6]) {
            case 0: v = G.party[slot].level; break;
            case 1: v = G.party[slot].exp; break;
            case 2: v = G.party[slot].hp; break;
            case 3: v = G.party[slot].sp; break;
            case 4: v = P_MaxHP(slot); break;
            case 5: v = P_MaxSP(slot); break;
            case 6: v = P_Atk(slot); break;
            case 7: v = P_Def(slot); break;
            case 8: v = P_Spi(slot); break;
            case 9: v = P_Agi(slot); break;
            default: v = 0;
            }
        }
        break;
    }
    case 6: {
        int who = route_target((int)p[5]);
        if (p[5] == 10001) {
            v = (p[6] == 0) ? G.px : (p[6] == 1) ? G.py : G.pdir;
        } else if (who >= 0 && who < nevents) {
            v = (p[6] == 0) ? events[who].x : (p[6] == 1) ? events[who].y : events[who].dir;
        }
        break;
    }
    case 7:
        switch (p[5]) {
        case 0: v = G.gold; break;
        case 3: v = G.steps; break;
        default: v = 0;
        }
        break;
    default: v = 0;
    }

    if (p[0] == 0) { start = end = (int)p[1]; }
    else if (p[0] == 1) { start = (int)p[1]; end = (int)p[2]; }
    else { start = end = (int)G.vars[p[1] & (NVARS - 1)]; }

    for (i = start; i <= end; i++) {
        s32 *d;
        if (i < 0 || i >= NVARS) continue;
        d = &G.vars[i];
        switch (op) {
        case 0: *d = v; break;
        case 1: *d += v; break;
        case 2: *d -= v; break;
        case 3: *d *= v; break;
        case 4: if (v) *d /= v; break;
        case 5: if (v) *d %= v; break;
        }
    }
    M_RefreshEvents();
}

static int cond_branch(const cmd_hdr_t *c)
{
    const s16 *p = CMD_PARAMS(c);
    switch (p[0]) {
    case 0: return *swptr(p[1]) == (p[2] == 0);
    case 1: return compare(G.vars[p[1] & (NVARS - 1)], value_or_var((int)p[2], p[3]), (int)p[4]);
    case 3: return p[2] == 0 ? (G.gold >= p[1]) : (G.gold <= p[1]);
    case 4: {
        int have = G.items[p[1] % MAX_ITEMS] > 0;
        int i;
        for (i = 0; i < G.nparty && !have; i++) {
            party_actor_t *a = &G.party[i];
            if (a->weapon == p[1] || a->shield == p[1] || a->armor == p[1] ||
                a->helmet == p[1] || a->accessory == p[1]) have = 1;
        }
        return p[2] == 0 ? have : !have;
    }
    case 5: {
        int slot = P_Find((int)p[1]);
        switch (p[2]) {
        case 0: return slot >= 0;
        case 2: return slot >= 0 && G.party[slot].level >= p[3];
        case 3: return slot >= 0 && G.party[slot].hp >= p[3];
        case 4: return slot >= 0 && P_HasSkill(slot, (int)p[3]);
        case 5: return slot >= 0 && (G.party[slot].weapon == p[3] ||
                                     G.party[slot].shield == p[3] ||
                                     G.party[slot].armor == p[3] ||
                                     G.party[slot].helmet == p[3] ||
                                     G.party[slot].accessory == p[3]);
        default: return 0;
        }
    }
    case 6: {
        int who = route_target((int)p[1]);
        int dir = (p[1] == 10001) ? G.pdir :
                  (who >= 0 && who < nevents) ? events[who].dir : 0;
        return dir == p[2];
    }
    case 8: return 0;       /* "started by decision key": best-effort no */
    default: return 0;
    }
}

/* after an EnemyEncounter + handlers, skip the remaining handler blocks */
static const cmd_hdr_t *skip_handlers(const cmd_hdr_t *c)
{
    int indent;
    for (;;) {
        if (c->code == 0xFFFF) return c;
        if (c->code == 20713) return CMD_NEXT(c);
        c = CMD_NEXT(c);
    }
    (void)indent;
}

/* is a parallel slot's bound page still live (and the same code)? */
static int par_binding_ok(const slot_t *sl)
{
    if (sl->bind == SLOT_FREE) return 0;
    if (sl->bind & 0x8000) {
        int i = sl->bind & 0x7FFF;
        const u8 *ce = AST + AST_OFF_COMMON + i * 12;
        u16 trig, swf, swid;
        if (i >= AST_NCOMMON) return 0;
        trig = *(const u16 *)(ce + 2);
        swf  = *(const u16 *)(ce + 4);
        swid = *(const u16 *)(ce + 6);
        return trig == 4 && (!swf || *swptr(swid));
    }
    if ((int)sl->bind >= nevents) return 0;
    {
        const event_state_t *e = &events[sl->bind];
        return e->active && !e->erased && e->trigger == 4 &&
               e->code == sl->base_off;
    }
}

#ifdef RT_DEBUG
/* why is this map-event binding dead? bits for the prune log */
static u16 par_why(const slot_t *sl)
{
    u16 w = 0;
    if (sl->bind & 0x8000) return 0x0100;                /* common page */
    if ((int)sl->bind >= nevents) return 0x0200;
    {
        const event_state_t *e = &events[sl->bind];
        if (!e->active)        w |= 1;
        if (e->erased)         w |= 2;
        if (e->trigger != 4)   w |= 4;
        if (e->code != sl->base_off) w |= 8;
        if (w == 0)            w |= 0x10;                /* !active flag */
    }
    return w;
}
#endif

static void update_slot(slot_t *sl)
{
    int guard = 400;

    cur = sl;

    if (cur->pending_choice && !msg_choice_active && msg_choice_result >= 0) {
        const cmd_hdr_t *o = find_at(cur->choice_base, cur->choice_indent, 20140,
                                     msg_choice_result);
        cur->pending_choice = 0;
#ifdef RT_DEBUG
        dbg_choice_resolved = (u16)(0x8000 | (msg_choice_result & 0xFF));
#endif
        msg_choice_result = -1;
        if (o) IP.pc = CMD_NEXT(o);
        else   IP.pc = skip_to(cur->choice_base, cur->choice_indent, 20141, 20141);
    }

    if (cur->ni_state >= 0 && !numinput_active) {
        G.vars[cur->ni_state & (NVARS - 1)] = ni_value;
        cur->ni_state = -1;
        M_RefreshEvents();
    }

    if (cur->pending_battle && !bt_active && !MSG_Busy()) {
        const cmd_hdr_t *c;
        cur->pending_battle = 0;
        c = cur->battle_enc;
        /* select the handler block for the battle's outcome */
        if (bt_result == 1) {
            const cmd_hdr_t *o = find_at(CMD_NEXT(c), c->indent, 20710, -1);
            IP.pc = o ? CMD_NEXT(o) : skip_handlers(CMD_NEXT(c));
        } else if (bt_result == 2) {
            const cmd_hdr_t *o = find_at(CMD_NEXT(c), c->indent, 20711, -1);
            IP.pc = o ? CMD_NEXT(o) : skip_handlers(CMD_NEXT(c));
        } else {                        /* defeat */
            const cmd_hdr_t *o = find_at(CMD_NEXT(c), c->indent, 20712, -1);
            if (o && battle_defeat_mode != 0) IP.pc = CMD_NEXT(o);
            else if (battle_defeat_mode == 0) {
                req_gameover = 1;
                IP.active = 0;
                return;
            } else IP.pc = skip_handlers(CMD_NEXT(c));
        }
    }

    if (!IP.active) return;
    if (sl != &SL[0] && !par_binding_ok(sl)) {  /* page died under us: drop it */
#ifdef RT_DEBUG
        dbg_prune++; dbg_prune_off = (u16)(sl->base_off & 0xFFFF);
        dbg_prune_pc = sl->pending_choice; dbg_prune_why = par_why(sl);
#endif
        sl->ip->active = 0;
        sl->bind = SLOT_FREE;
        return;
    }
    /* battle pages run *inside* BT_Update, so the usual "battle active" gate
       would deadlock them on their very first command: exempt them */
    if (MSG_Busy() || numinput_active || (bt_active && !IP.battle_ctx)) return;

    /* key-input wait: hold the interpreter until an allowed key is seen */
    if (cur->keywait_var) {
        u16 k = pad_hit & (PAD_UP | PAD_DOWN | PAD_LEFT | PAD_RIGHT |
                           PAD_A | PAD_B | PAD_C | PAD_START);
        int code = 0;
        if (k & PAD_DOWN)  code = 1;
        else if (k & PAD_LEFT)  code = 2;
        else if (k & PAD_RIGHT) code = 3;
        else if (k & PAD_UP)    code = 4;
        else if (k & (PAD_A | PAD_C | PAD_START)) code = 5;
        else if (k & PAD_B)     code = 6;
        if (code) {
            G.vars[cur->keywait_var & (NVARS - 1)] = code;
            cur->keywait_var = 0;
            M_RefreshEvents();
        } else return;
    }

    while (guard-- > 0 && IP.active) {
        const cmd_hdr_t *c = IP.pc;
        const s16 *p;
        u16 code;

        if (IP.wait_frames) {
#ifdef RT_DEBUG
            if (sl == &SL[0]) dbg_wt0++;
#endif
            IP.wait_frames = (u16)(IP.wait_frames > g_ticks ? IP.wait_frames - g_ticks : 0);
            return;
        }
        if (MSG_Busy() || numinput_active || (bt_active && !IP.battle_ctx)) return;
        if (!c) { IP.active = 0; return; }

        code = c->code;
        p = CMD_PARAMS(c);
#ifdef RT_DEBUG
        dbg_ring[dbg_ri & 7] = code; dbg_ri++;
#endif
        if (code == 0xFFFF) { end_event(); if (!IP.active) return; continue; }
        if (code == 10) { IP.pc = CMD_NEXT(c); continue; }

        switch (code) {
        case 10110: exec_message(c); return;
        case 20110: IP.pc = CMD_NEXT(c); break;
        case 10120:
            if (c->nparams > 1) MSG_SetPosition((int)p[1]);
            IP.pc = CMD_NEXT(c); break;
        case 10130:
            MSG_SetFace(CMD_STR(c), c->nparams ? (int)p[0] : 0);
            IP.pc = CMD_NEXT(c); break;
        case 10140: exec_choice(c); return;
        case 20140:
            IP.pc = skip_to(c, c->indent, 20141, 20141); break;
        case 20141: IP.pc = CMD_NEXT(c); break;
        case 10150: {                       /* input number */
            MSG_NumInput((int)p[0]);
            cur->ni_state = (int)p[1];
            IP.pc = CMD_NEXT(c);
            return;
        }

        case 10210: exec_control_switch(c); IP.pc = CMD_NEXT(c); break;
        case 10220: exec_control_var(c); IP.pc = CMD_NEXT(c); break;
        case 10230: {                       /* timer (rare in this game) */
            if (p[0] == 0) { timer1 = p[2] * 60; }
            else if (p[0] == 1) timer1_on = p[1];
            IP.pc = CMD_NEXT(c); break;
        }

        case 10310: {
            s32 v = value_or_var((int)p[1], p[2]);
            G.gold += (p[0] == 0) ? v : -v;
            if (G.gold < 0) G.gold = 0;
            IP.pc = CMD_NEXT(c); break;
        }
        case 10320: {
            int id = (int)value_or_var((int)p[1], p[2]);
            int n  = (int)value_or_var((int)p[3], p[4]);
            if (id > 0 && id < MAX_ITEMS) {
                if (p[0] == 0) G.items[id] = (u16)(G.items[id] + n);
                else G.items[id] = (u16)(G.items[id] > n ? G.items[id] - n : 0);
            }
            M_RefreshEvents();
            IP.pc = CMD_NEXT(c); break;
        }
        case 10330: {
            int id = (int)value_or_var((int)p[1], p[2]);
            if (p[0] == 0) P_AddActor(id); else P_RemoveActor(id);
            M_RefreshEvents();
            IP.pc = CMD_NEXT(c); break;
        }

        case 10410: {                       /* change exp */
            int k = 0, id, i;
            while ((id = next_target_actor(p[0], p[1], &k)) > 0) {
                i = P_Find(id);
                if (i >= 0) P_GainExp(i, (int)value_or_var((int)p[3], p[4]) *
                                     (p[2] == 1 ? -1 : 1));
            }
            IP.pc = CMD_NEXT(c); break;
        }
        case 10420: {                       /* change level */
            int k = 0, id, i;
            while ((id = next_target_actor(p[0], p[1], &k)) > 0) {
                i = P_Find(id);
                if (i >= 0) {
                    int d = (int)value_or_var((int)p[3], p[4]) * (p[2] == 1 ? -1 : 1);
                    int nl = G.party[i].level + d;
                    if (nl < 1) nl = 1;
                    while (G.party[i].level < nl) { G.party[i].exp += 1; P_GainExp(i, 0); G.party[i].level++; }
                    while (G.party[i].level > nl) G.party[i].level--;
                }
            }
            IP.pc = CMD_NEXT(c); break;
        }
        case 10430: IP.pc = CMD_NEXT(c); break;     /* params: level-table based, skip */

        case 10440: {                       /* learn / forget skill */
            int k = 0, id, i;
            while ((id = next_target_actor(p[0], p[1], &k)) > 0) {
                i = P_Find(id);
                if (i >= 0) {
                    int sk = (int)value_or_var((int)p[3], p[4]);
                    if (p[2] == 0) P_LearnSkill(i, sk);
                    else P_ForgetSkill(i, sk);
                }
            }
            IP.pc = CMD_NEXT(c); break;
        }
        case 10450: {                       /* change equipment */
            int k = 0, id, i;
            while ((id = next_target_actor(p[0], p[1], &k)) > 0) {
                i = P_Find(id);
                if (i >= 0) {
                    int slot = (int)p[2];
                    int item = (int)value_or_var((int)p[3], p[4]);
                    u8 *eq = &G.party[i].weapon;
                    if (slot >= 0 && slot < 5) eq[slot] = (u8)item;
                }
            }
            IP.pc = CMD_NEXT(c); break;
        }
        case 10460: case 10470: {           /* change hp / sp */
            int k = 0, id, i;
            while ((id = next_target_actor(p[0], p[1], &k)) > 0) {
                i = P_Find(id);
                if (i >= 0) {
                    s32 d = value_or_var((int)p[3], p[4]) * (p[2] == 1 ? -1 : 1);
                    s16 *hp = (code == 10460) ? &G.party[i].hp : &G.party[i].sp;
                    int mx = (code == 10460) ? P_MaxHP(i) : P_MaxSP(i);
                    int nv = *hp + d;
                    if (nv > mx) nv = mx;
                    if (nv < 0) {
                        if (code == 10460 && p[5] == 0) nv = 1;  /* cannot kill */
                        if (nv < 0) nv = 0;
                    }
                    *hp = (s16)nv;
                    if (code == 10460 && nv == 0) G.party[i].dead = 1;
                    if (code == 10460 && nv > 0 && G.party[i].dead) G.party[i].dead = 0;
                }
            }
            /* a scripted party death can end the game */
            {
                int a;
                for (a = 0; a < G.nparty && G.party[a].dead; a++);
                if (G.nparty && a == G.nparty && !bt_active) req_gameover = 1;
            }
            IP.pc = CMD_NEXT(c); break;
        }
        case 10480: {                       /* change condition (death only) */
            int k = 0, id, i;
            while ((id = next_target_actor(p[0], p[1], &k)) > 0) {
                i = P_Find(id);
                if (i >= 0) {
                    if (p[2] == 0 && p[4] == 1) { G.party[i].dead = 1; G.party[i].hp = 0; }
                    else if (p[2] != 0 && p[4] == 1) { G.party[i].dead = 0; if (G.party[i].hp < 1) G.party[i].hp = 1; }
                }
            }
            IP.pc = CMD_NEXT(c); break;
        }
        case 10490:
            P_FullHeal();
            IP.pc = CMD_NEXT(c); break;
        case 10500: {                       /* simulated attack: rough RM formula */
            int k = 0, id, i;
            while ((id = next_target_actor(p[0], p[1], &k)) > 0) {
                i = P_Find(id);
                if (i >= 0) {
                    int atk = (int)value_or_var((int)p[2], p[3]);
                    int def = (int)value_or_var((int)p[4], p[5]);
                    int var = (int)value_or_var((int)p[6], p[7]);
                    int dm = atk / 2 - def / 4;
                    if (dm <= 0) dm = RND(2);
                    else {
                        dm += dm * (RND(2 * var + 1) - var) / 100;
                        if (dm < 0) dm = 0;
                    }
                    G.party[i].hp = (s16)(G.party[i].hp > dm ? G.party[i].hp - dm :
                                          (p[10] ? 0 : 1));
                    if (G.party[i].hp == 0) G.party[i].dead = 1;
                }
            }
            IP.pc = CMD_NEXT(c); break;
        }

        case 10610: case 10620:             /* hero name / title: const names stay */
            IP.pc = CMD_NEXT(c); break;
        case 10630: {                       /* change sprite association */
            int aid = (int)p[0];
            int j;
            for (j = 0; j < NCHARSETS; j++) {
                const char *a = charset_tbl[j].name, *b = CMD_STR(c);
                while (*a && *a == *b) { a++; b++; }
                if (*a == 0 && *b == 0) {
                    if (G.nparty && G.party[0].id == aid) {
                        G.hero_spr = (u16)(charset_tbl[j].spr & 0xFFFF);
                        G.hero_cidx = (u8)p[1];
                    }
                    break;
                }
            }
            IP.pc = CMD_NEXT(c); break;
        }
        case 10640: case 10650:
        case 10660: case 10670: case 10680: case 10690:
            IP.pc = CMD_NEXT(c); break;

        case 10710: {                       /* enemy encounter */
            int troop = (int)value_or_var((int)p[0], p[1]);
            battle_escape_mode = (u8)p[3];
            battle_defeat_mode = (u8)p[4];
            cur->battle_enc = c;
            IP.pc = CMD_NEXT(c);
            if (BT_Start(troop, p[3] != 0, c->nparams > 5 && p[5] != 0)) {
                cur->pending_battle = 1;
                return;
            }
            break;
        }
        case 20710: case 20711: case 20712:
            /* fell out of a handler's body: skip the rest */
            IP.pc = skip_handlers(c);
            break;
        case 20713:
            IP.pc = CMD_NEXT(c); break;
        case 20720: case 20730:
            IP.pc = skip_to(c, c->indent, 20722, 20732); break;
        case 20721: case 20731:
            IP.pc = skip_to(c, c->indent, 20722, 20732) ; break;
        case 20722: case 20732:
            IP.pc = CMD_NEXT(c); break;

        case 10720:                                     /* shop */
            MSG_Show("A loja nao tem nada para vender aqui.");
            IP.pc = CMD_NEXT(c);
            return;
        case 10730:                                     /* inn */
            MSG_Show("Voce descansa um pouco.");
            P_FullHeal();
            IP.pc = CMD_NEXT(c);
            return;
        case 10740:                                     /* hero name input */
            IP.pc = CMD_NEXT(c); break;

        case 10810: {                                   /* teleport */
            int mid = (int)p[0];
            int x = (int)p[1], y = (int)p[2];
            M_LoadMap(mid, x, y);
            PIC_Reset();
            if (c->nparams > 3 && p[3] > 0) G.pdir = (u8)(p[3] - 1);
            IP.event = 0xFF;
            IP.pc = CMD_NEXT(c);
            return;
        }
        case 10820:                                     /* memorize location */
            mem_map = G.map; mem_x = G.px; mem_y = G.py;
            IP.pc = CMD_NEXT(c); break;
        case 10830:                                     /* recall to location */
            if (mem_map >= 0) {
                M_LoadMap((int)mem_map, (int)mem_x, (int)mem_y);
                IP.event = 0xFF;
                IP.pc = CMD_NEXT(c);
                return;
            }
            IP.pc = CMD_NEXT(c); break;
        case 10840: case 10850:
            IP.pc = CMD_NEXT(c); break;
        case 10860: {                                   /* change event location */
            int who = route_target((int)p[0]);
            int x = (int)value_or_var((int)p[1], p[2]);
            int y = (int)value_or_var((int)p[1], p[3]);
            if (who >= 0 && who < nevents && who != ROUTE_HERO) {
                events[who].x = (u8)x; events[who].y = (u8)y;
                events[who].ox = events[who].oy = 0;
                events[who].moving = 0; events[who].remain = 0;
                if (p[1] == 0 && c->nparams > 4 && p[4] > 0)
                    events[who].dir = (u8)(p[4] - 1);
            }
            IP.pc = CMD_NEXT(c); break;
        }
        case 10870: {                                   /* trade event locations */
            int a = route_target((int)p[0]);
            int b = route_target((int)p[1]);
            if (a >= 0 && b >= 0 && a < nevents && b < nevents) {
                u8 x = events[a].x, y = events[a].y;
                events[a].x = events[b].x; events[a].y = events[b].y;
                events[b].x = x; events[b].y = y;
            }
            IP.pc = CMD_NEXT(c); break;
        }
        case 10910: {                                   /* store terrain id */
            int x = (int)value_or_var((int)p[0], p[1]);
            int y = (int)value_or_var((int)p[0], p[2]);
            G.vars[p[3] & (NVARS - 1)] = M_Terrain(x, y);
            M_RefreshEvents();
            IP.pc = CMD_NEXT(c); break;
        }
        case 10920: {                                   /* store event id */
            int x = (int)value_or_var((int)p[0], p[1]);
            int y = (int)value_or_var((int)p[0], p[2]);
            int e = M_EventAt(x, y);
            G.vars[p[3] & (NVARS - 1)] = e >= 0 ? e + 1 : 0;
            M_RefreshEvents();
            IP.pc = CMD_NEXT(c); break;
        }

        case 11010: screen_erased = 1; IP.pc = CMD_NEXT(c); break;
        case 11020: screen_erased = 0; IP.pc = CMD_NEXT(c); break;
        case 11030:                                     /* tint screen */
            V_SetTint((int)p[0], (int)p[1], (int)p[2], (int)p[3], (int)p[4]);
            IP.pc = CMD_NEXT(c); break;
        case 11040:                                     /* flash screen */
            V_Flash((u8)(p[3] * 31 / 100 > 31 ? 31 : p[3] * 31 / 100),
                    (u8)(p[4] * 6 > 250 ? 250 : p[4] * 6));
            /* arm the wait AND move on: the guard-loop gate pauses before the
               next command; returning here without advancing re-fires the
               flash forever (observed soft-lock on the map-43 intro VN) */
            if (c->nparams > 5 && p[5]) IP.wait_frames = (u16)(p[4] * 6);
            IP.pc = CMD_NEXT(c); break;
        case 11050:                                     /* shake screen */
            V_SetShake((int)p[0] + 2, (int)p[2] * 6);
            IP.pc = CMD_NEXT(c); break;
        case 11060:                                     /* pan screen */
            IP.pc = CMD_NEXT(c); break;
        case 11070:                                     /* weather effects */
            WTH_Set((int)p[0], (int)p[1]);
            IP.pc = CMD_NEXT(c); break;

        case 11110: {                                   /* show picture */
            int spr = (c->nparams > 16) ? (int)p[16] : -1;
            PIC_Show((int)p[0], spr, (int)p[2], (int)p[3],
                     c->nparams > 5 && p[5] > 0 ? (int)p[5] : 100);
            IP.pc = CMD_NEXT(c); break;
        }
        case 11120:                                     /* move picture */
            PIC_Move((int)p[0], (int)p[2], (int)p[3],
                     c->nparams > 5 && p[5] > 0 ? (int)p[5] : 100,
                     c->nparams > 14 ? (int)p[14] : 10);
            IP.pc = CMD_NEXT(c); break;
        case 11130:                                     /* erase picture */
            PIC_Erase((int)p[0]);
            IP.pc = CMD_NEXT(c); break;

        case 11210:                                     /* battle animation */
            /* animations are large sprite sheets; the 32X shows a flash and
               keeps the script's pacing with the wait flag */
            S_PlayName("Attack1");
            V_Flash(16, 24);
            if (c->nparams > 2 && p[2]) { IP.wait_frames = 40; IP.pc = CMD_NEXT(c); return; }
            IP.pc = CMD_NEXT(c); break;
        case 11310:                                     /* player visibility */
            G.hero_hidden = (u8)(p[0] != 0);
            IP.pc = CMD_NEXT(c); break;
        case 11320:                                     /* flash sprite */
            V_Flash(8, 12);
            IP.pc = CMD_NEXT(c); break;

        case 11330: {                                   /* move event */
            int who = route_target((int)p[0]);
            int freq = (int)p[1];
            int nm = (c->nparams > 4) ? (int)p[4] : 0;
            if (who >= 0 || who == ROUTE_HERO) {
                int idx = (who == ROUTE_HERO) ? ROUTE_HERO : who;
                set_route(idx, p + 5, nm, freq, 0);
            }
            IP.pc = CMD_NEXT(c); break;
        }
        case 11340:
            if (EV_RoutesActive()) {
                proceed_wait = (u16)(proceed_wait + g_ticks);
                if (proceed_wait > 1800) {
                    EV_ClearRoutes();
                    proceed_wait = 0;
                    IP.pc = CMD_NEXT(c);
                    break;
                }
                return;
            }
            proceed_wait = 0;
            IP.pc = CMD_NEXT(c); break;
        case 11350:                                     /* halt all movement */
            EV_ClearRoutes();
            G.pmoving = 0; G.premain = 0; G.pox = G.poy = 0;
            IP.pc = CMD_NEXT(c); break;

        case 11410:
            IP.wait_frames = (u16)(p[0] ? p[0] * 6 : 1);
            IP.pc = CMD_NEXT(c);
            if (IP.wait_frames) return;
            break;

        case 11550:                                     /* play sound */
            S_PlayName(CMD_STR(c));
            last_sound++;
            IP.pc = CMD_NEXT(c); break;
        case 11510: case 11520: case 11530: case 11540:
            IP.pc = CMD_NEXT(c); break;                 /* music: silent (no ROM room) */
        case 11560:                                     /* play movie: 370 MiB of AVI */
            IP.pc = CMD_NEXT(c); break;                 /* replaced by surrounding stills */

        case 11610: {                                   /* key input */
            int w = (int)p[1];
            if (c->nparams > 1 && w) {
                cur->keywait_var = (u8)p[0];
                G.vars[cur->keywait_var & (NVARS - 1)] = 0;
                IP.pc = CMD_NEXT(c);
                return;
            }
            {
                int code2 = 0;
                u16 k = pad_now;
                if (k & PAD_DOWN) code2 = 1;
                else if (k & PAD_LEFT) code2 = 2;
                else if (k & PAD_RIGHT) code2 = 3;
                else if (k & PAD_UP) code2 = 4;
                else if (k & (PAD_A | PAD_C | PAD_START)) code2 = 5;
                else if (k & PAD_B) code2 = 6;
                G.vars[p[0] & (NVARS - 1)] = code2;
            }
            M_RefreshEvents();
            IP.pc = CMD_NEXT(c); break;
        }

        case 11710: case 11720: case 11740: case 11750:
        case 11810: case 11820: case 11830: case 11840:
            IP.pc = CMD_NEXT(c); break;
        case 11910:
            MSG_Show("Pontos de save nao estao disponiveis neste port.");
            IP.pc = CMD_NEXT(c);
            return;
        case 11930: G.save_disabled = (u8)(p[0] == 0); IP.pc = CMD_NEXT(c); break;
        case 11950:
            IP.pc = CMD_NEXT(c);
            if (!G.menu_disabled) MENU_Open();
            return;
        case 11960: G.menu_disabled = (u8)(p[0] == 0); IP.pc = CMD_NEXT(c); break;

        case 12010:
            if (cond_branch(c)) IP.pc = CMD_NEXT(c);
            else IP.pc = skip_to(c, c->indent, 22010, 22011);
            break;
        case 22010:
            IP.pc = skip_to(c, c->indent, 22011, 22011); break;
        case 22011: IP.pc = CMD_NEXT(c); break;

        case 12110: IP.pc = CMD_NEXT(c); break;
        case 12120: {
            const cmd_hdr_t *t = find_at(CMD_NEXT(c), -1, 12110, (int)p[0]);
            if (!t && IP.base) t = find_at(IP.base, -1, 12110, (int)p[0]);
            IP.pc = t ? CMD_NEXT(t) : CMD_NEXT(c);
            break;
        }

        case 12210:                                     /* loop */
            if (cur->loop_sp < LOOP_DEPTH)
                cur->loop_stack[cur->loop_sp++] = CMD_NEXT(c);
            IP.pc = CMD_NEXT(c); break;
        case 12220: {                                   /* break loop */
            const cmd_hdr_t *t;
            if (cur->loop_sp) cur->loop_sp--;
            t = skip_to(c, c->indent, 22210, 22210);
            IP.pc = t; break;
        }
        case 22210:                                     /* end loop */
            if (cur->loop_sp) IP.pc = cur->loop_stack[cur->loop_sp - 1];
            else IP.pc = CMD_NEXT(c);
            break;

        case 12310:                                     /* end event processing */
            end_event();
            if (!IP.active) return;
            break;
        case 12320:
            if (IP.event != 0xFF && IP.event < nevents) {
                events[IP.event].erased = 1;
                events[IP.event].active = 0;
            }
            IP.pc = CMD_NEXT(c);
            break;
        case 12330: {                                   /* call event (common index) */
            int idx = (int)p[1] - 1;
            if (p[0] == 0) {
                if (idx >= 0 && idx < AST_NCOMMON && cur->sp < CALL_DEPTH) {
                    const u8 *ce = AST + AST_OFF_COMMON + idx * 12;
                    u32 off = *(const u32 *)(ce + 8);
                    cur->stack[cur->sp].pc = CMD_NEXT(c);
                    cur->stack[cur->sp].event = IP.event;
                    cur->sp++;
                    IP.pc = (const cmd_hdr_t *)(CODE_PTR + off);
                    IP.event = 0xFF;
                    goto called;
                }
            }
            /* type 1/2 (RM2K3 map event pages) are not used by this game */
            IP.pc = CMD_NEXT(c);
        called:
            break;
        }
        case 1005: {                                    /* RM2K3 direct common call */
            int i, id = (int)p[0];
            for (i = 0; i < AST_NCOMMON; i++) {
                const u8 *ce = AST + AST_OFF_COMMON + i * 12;
                if (*(const u16 *)ce == (u16)id && cur->sp < CALL_DEPTH) {
                    u32 off = *(const u32 *)(ce + 8);
                    cur->stack[cur->sp].pc = CMD_NEXT(c);
                    cur->stack[cur->sp].event = IP.event;
                    cur->sp++;
                    IP.pc = (const cmd_hdr_t *)(CODE_PTR + off);
                    IP.event = 0xFF;
                    goto called2;
                }
            }
            IP.pc = CMD_NEXT(c);
        called2:
            break;
        }

        case 1006:                                      /* force flee */
            IP.pc = CMD_NEXT(c);
            BT_Terminate(1);
            break;
        case 1007: case 1008: case 1009:                /* combos/class/battle cmds */
            IP.pc = CMD_NEXT(c); break;

        case 12410: case 22410:                         /* comment */
            IP.pc = CMD_NEXT(c); break;
        case 12420:
            req_gameover = 1;
            IP.active = 0;
            return;
        case 12510:
            req_title = 1;
            IP.active = 0;
            return;

        /* ---- battle-scene script commands (troop pages) -------------- */
        case 13110: {                                   /* change monster HP */
            int delta = (p[2] == 0) ? (int)p[3] :
                        (p[2] == 1) ? G.vars[p[3] & (NVARS - 1)] :
                        (int)(BT_EnemyHPFrac((int)p[0] + 1) * p[3] / 100);
            BT_ChangeMonsterHP((int)p[0], (p[1] ? -delta : delta), (int)p[4]);
            IP.pc = CMD_NEXT(c); break;
        }
        case 13120:                                     /* change monster SP */
            IP.pc = CMD_NEXT(c); break;
        case 13130:                                     /* change monster condition */
            IP.pc = CMD_NEXT(c); break;
        case 13150:                                     /* show hidden monster */
            BT_ShowHidden((int)p[0], 1);
            IP.pc = CMD_NEXT(c); break;
        case 13210:                                     /* change battle bg */
            IP.pc = CMD_NEXT(c); break;
        case 13260:                                     /* battle anim (battler) */
            S_PlayName("Attack1");
            V_Flash(16, 24);
            if (c->nparams > 2 && p[2]) { IP.wait_frames = 40; IP.pc = CMD_NEXT(c); return; }
            IP.pc = CMD_NEXT(c); break;
        case 13310:                                     /* conditional (battle) */
            if (battle_cond(c)) IP.pc = CMD_NEXT(c);
            else IP.pc = skip_to(c, c->indent, 23310, 23311);
            break;
        case 23310:
            IP.pc = skip_to(c, c->indent, 23311, 23311); break;
        case 23311: IP.pc = CMD_NEXT(c); break;
        case 13410:                                     /* terminate battle */
            BT_Terminate(1);
            IP.pc = CMD_NEXT(c); break;

        default:
            IP.pc = CMD_NEXT(c);
            break;
        }
    }
}

/* per-frame: run both slots.  Slot 0 (main) keeps legacy sequencing;
   slot 1 serves RM2K3 parallel pages that must run under long autostarts
   (the Asgard title's slideshow never yields slot 0). */
#ifdef RT_DEBUG
/* diagnostic word stream: main.c rotates one word of this table per frame
 * through COMM14, the 68000 mirrors the stream into a ring in MD work RAM,
 * and the test harness reconstructs recent interpreter state from it.
 * ev_diag is the NEXT table; main.c swaps it into its live copy only at
 * rotation boundaries, so any 64-word ring window holds a full ATOMIC
 * snapshot rather than a mix of eras. */
u16 ev_diag[40];
static void diag_fill(void)
{
    extern u8 msg_active, msg_choice_active; extern s8 msg_choice_result;
    extern u8 menu_active;
    int k;
    for (k = 0; k < 4 && k <= NPAR; k++) {
        const slot_t *sl = &SL[k];
        int live = sl->ip->active && sl->ip->pc;
        u32 off = live ? (u32)((const u8 *)sl->ip->pc - (const u8 *)CODE_PTR)
                       : 0xFFFFFD00u;
        ev_diag[6*k+0] = (u16)(0xA000 | k);
        ev_diag[6*k+1] = (u16)((sl->ip->active   ? 0x8000 : 0) |
                               (sl->pending_choice ? 0x4000 : 0) |
                               (sl->keywait_var  ? 0x2000 : 0) |
                               (sl->pending_battle ? 0x1000 : 0) |
                               ((u16)sl->ip->wait_frames & 0x0FFF));
        ev_diag[6*k+2] = sl->bind;
        ev_diag[6*k+3] = (u16)((off >> 16) & 0xFF);
        ev_diag[6*k+4] = (u16)(off & 0xFFFF);   /* dead slots read 0xFFFD */
        ev_diag[6*k+5] = live ? sl->ip->pc->code : (u16)0xFFFF;
    }
    ev_diag[24] = dbg_mu;
    ev_diag[25] = (u16)(0x8000 | dbg_evu);
    { extern u16 pad_now, pad_hit, dbg_pad;
      ev_diag[27] = dbg_pad ? dbg_pad : (u16)((pad_now & 0xFF) | ((pad_hit & 0xFF) << 8)); }
    { extern u16 dbg_state(void);
      ev_diag[26] = (u16)(G.map | (dbg_state() << 14)); }
    { extern u16 msg_dbg_calls, msg_dbg_reveal, msg_dbg_total;
      extern u16 msg_dbg_choice_seen, dbg_choice_fire;
      ev_diag[30] = msg_dbg_calls;                          /* full precision */
      ev_diag[31] = (u16)((msg_dbg_reveal & 0xFF) | ((msg_dbg_total & 0xFF) << 8));
      ev_diag[32] = dbg_choice_fire;
      ev_diag[33] = dbg_choice_resolved;
      ev_diag[34] = dbg_msgbranch;    /* M_Update iterations that saw MSG_Busy */
      { extern u16 tile_miss; ev_diag[35] = tile_miss; }  /* tile cache misses */
      { extern u16 V_DbgTint(void);  ev_diag[36] = V_DbgTint();  }
      { extern u16 V_DbgTint2(void); ev_diag[37] = V_DbgTint2(); }
      { extern u16 dbg_auto; ev_diag[38] = dbg_auto; }  /* EV_CheckAuto calls */
      ev_diag[39] = MARS_SYS_COMM10;  /* vblank heartbeat at fill time */
      ev_diag[28] = (u16)((*swptr(73) ? 1 : 0) | (*swptr(74) ? 2 : 0) |
                          (*swptr(75) ? 4 : 0) | (*swptr(76) ? 8 : 0) |
                          (bt_active ? 0x10 : 0) | (menu_active ? 0x20 : 0) |
                          (msg_dbg_choice_seen ? 0x40 : 0) |
                          (dbg_prune_pc ? 0x80 : 0) |
                          ((dbg_prune_why & 0xFF) << 8)); }
    ev_diag[29] = (u16)((msg_active ? 1 : 0) | (msg_choice_active ? 2 : 0) |
                        ((u16)(msg_choice_result + 1) << 8));
}
#endif

void EV_Update(void)
{
    int k;
    slots_init();
#ifdef PROF_NOEV
    return;
#endif
#ifdef RT_DEBUG
    dbg_evu++;
#endif
    update_slot(&SL[0]);
    for (k = 1; k <= NPAR; k++)
        if (SL[k].ip->active && SL[k].bind != SLOT_FREE)
            update_slot(&SL[k]);
#ifdef RT_DEBUG
    diag_fill();
#endif
}

/* kill all parallel bindings on map changes (teleports leave the caller's own
 * slot alone — it is mid-command and must finish its remaining opcodes) */
void EV_OnMapLoaded(void)
{
    int k;
    slots_init();
    for (k = 1; k <= NPAR; k++)
        if (&SL[k] != cur) { SL[k].ip->active = 0; SL[k].bind = SLOT_FREE; }
}

int battle_cond(const cmd_hdr_t *c)
{
    const s16 *p = CMD_PARAMS(c);
    switch (p[0]) {
    case 0: return *swptr(p[1]) == (p[2] == 0);
    case 1: return compare(G.vars[p[1] & (NVARS - 1)], value_or_var((int)p[2], p[3]), (int)p[4]);
    case 2: {                               /* hero can act */
        int slot = P_Find((int)p[1]);
        return slot >= 0 && !G.party[slot].dead;
    }
    case 3: return BT_MonsterAlive((int)p[1]);
    case 4: case 5: default: return 0;
    }
}

/* --------------------------------------------------- automatic events */
#ifdef RT_DEBUG
u16 dbg_auto, dbg_t3, dbg_act;
#endif

void EV_CheckAuto(void)
{
    int i, k;
    slots_init();
#ifdef RT_DEBUG
    dbg_auto++;
#endif
    /* trigger 3 (autostart) pages own the main slot, trigger 4 (parallel)
       pages the parallel slot; each slot round-robins from its own cursor
       so a looping page of one kind never starves pages of the other. */
    if (!SLOT_BUSY(&SL[0])) {
        for (k = 0; k < nevents; k++) {
            i = (k + SL[0].rr) % nevents;
            if (!events[i].active || events[i].erased) continue;
#ifdef RT_DEBUG
            dbg_act++;
#endif
            if (events[i].trigger == 3) {
                SL[0].rr = (u8)(i + 1);
                start_on(&SL[0], i, events[i].code);
                break;
            }
        }
        if (!SL[0].ip->active) {
            for (i = 0; i < AST_NCOMMON; i++) {
                const u8 *ce = AST + AST_OFF_COMMON + i * 12;
                u16 trig = *(const u16 *)(ce + 2);
                u16 swf  = *(const u16 *)(ce + 4);
                u16 swid = *(const u16 *)(ce + 6);
                if (trig != 3) continue;
                if (swf && !*swptr(swid)) continue;
                EV_StartCommonOn(0, i);
                break;
            }
        }
    }
    /* --- parallel pool: every live trigger-4 page gets its own slot --- */
    {
        int m;
        /* prune dead bindings (page ended, switched off, event erased...) */
        for (m = 1; m <= NPAR; m++)
            if (SL[m].bind != SLOT_FREE &&
                (!par_binding_ok(&SL[m]) || !SL[m].ip->active)) {
#ifdef RT_DEBUG
                dbg_prune++; dbg_prune_off = (u16)(SL[m].base_off & 0xFFFF);
                dbg_prune_pc = SL[m].pending_choice;
                dbg_prune_why = par_why(&SL[m]);
#endif
                SL[m].ip->active = 0;
                SL[m].bind = SLOT_FREE;
            }
        /* bind free slots to unbound pages; a full pool retries next frame */
        for (i = 0; i < nevents; i++) {
            if (!events[i].active || events[i].erased ||
                events[i].trigger != 4) continue;
            for (m = 1; m <= NPAR; m++) if (SL[m].bind == (u16)i) break;
            if (m <= NPAR) continue;            /* already bound */
            for (m = 1; m <= NPAR; m++)
                if (SL[m].bind == SLOT_FREE) {
                    SL[m].bind = (u16)i;
                    start_on(&SL[m], i, events[i].code);
                    break;
                }
            if (m > NPAR) break;
        }
        for (i = 0; i < AST_NCOMMON; i++) {
            const u8 *ce = AST + AST_OFF_COMMON + i * 12;
            u16 trig = *(const u16 *)(ce + 2);
            u16 swf  = *(const u16 *)(ce + 4);
            u16 swid = *(const u16 *)(ce + 6);
            if (trig != 4 || (swf && !*swptr(swid))) continue;
            for (m = 1; m <= NPAR; m++) if (SL[m].bind == PAR_COMMON(i)) break;
            if (m <= NPAR) continue;
            for (m = 1; m <= NPAR; m++)
                if (SL[m].bind == SLOT_FREE) {
                    SL[m].bind = PAR_COMMON(i);
                    start_on(&SL[m], 0xFF, *(const u32 *)(ce + 8));
                    break;
                }
            if (m > NPAR) break;
        }
    }
}
