/*
 * Asgard Chapter 32X - battle: front-view turn combat with RM2K3 troop
 * event pages (the scripted god-warrior fights of Saint Seiya RPG).
 *
 * Flow: intro -> per-actor commands -> agility-ordered execution -> results.
 * After every action and every full turn the troop page conditions are
 * re-checked; a matching page hands the scene to the event interpreter
 * (IP.battle_ctx) until its script ends. Monster damage / hidden reveals /
 * forced terminations all come back through the BT_* hooks below.
 */
#include "rt.h"

u8 bt_active;
u8 bt_result;

#define MAX_ENEMY 8

typedef struct {
    u8  id;
    s16 hp, sp;
    s16 x, y;
    u8  dead, hidden;
    u8  flash;
    u8  defending;
} bt_enemy_t;

static bt_enemy_t foes[MAX_ENEMY];
static int nfoes;
static int troop;
static int allow_escape;
static int bg_sprite;
static int bturn;
static u32 pages_fired;         /* up to 32 pages per troop fire once each */

typedef enum {
    BS_INTRO, BS_PAGES, BS_COMMAND, BS_TARGET, BS_SKILL, BS_ITEM, BS_EXEC, BS_MSG, BS_END
} bstate_t;

static bstate_t bstate;
static int cur_actor;
static int menu_sel;
static int target_sel;
static int list_sel;
static u16 skill_list[32];
static int nskills;
static u16 item_list[32];
static int nitems;

typedef struct { u8 kind, actor, target, arg; } action_t;
static action_t actions[MAX_PARTY + MAX_ENEMY];
static int naction, exec_i;

static char bmsg[3][46];
static int  nbmsg;
static int  msg_timer;
static s32  total_exp, total_gold;

/* the page whose script the interpreter is currently running */
static int pg_running = -1;

static void bmsg_clear(void) { nbmsg = 0; }

static void bmsg_add(const char *a, const char *b, s32 num, int use_num)
{
    int i = 0, j;
    if (nbmsg >= 3) {
        for (j = 0; j < 2; j++)
            for (i = 0; i < 46; i++) bmsg[j][i] = bmsg[j + 1][i];
        nbmsg = 2;
    }
    i = 0;
    while (a && *a && i < 30) bmsg[nbmsg][i++] = *a++;
    while (b && *b && i < 40) bmsg[nbmsg][i++] = *b++;
    if (use_num) {
        char nb[12];
        char *q = V_Itoa(num, nb);
        while (*q && i < 45) bmsg[nbmsg][i++] = *q++;
    }
    bmsg[nbmsg][i] = 0;
    nbmsg++;
    msg_timer = 46;
}

/* --------------------------------------------------------------- setup */
int BT_Start(int troop_id, int escape, int first_strike)
{
    int i;
    if (troop_id <= 0 || troop_id >= NTROOPS) return 0;
    if (!troop_db[troop_id].n) return 0;

    troop = troop_id;
    allow_escape = escape;
    nfoes = troop_db[troop_id].n;
    if (nfoes > MAX_ENEMY) nfoes = MAX_ENEMY;
    for (i = 0; i < nfoes; i++) {
        const troop_member_t *m = &troop_db[troop_id].m[i];
        const enemy_def_t *d = &enemy_db[m->enemy];
        foes[i].id = m->enemy;
        foes[i].hp = d->hp;
        foes[i].sp = d->sp;
        foes[i].x = m->x;
        foes[i].y = (s16)(m->y - 16);
        foes[i].dead = 0;
        foes[i].hidden = m->hidden;
        foes[i].flash = 0;
        foes[i].defending = 0;
    }
    bg_sprite = -1;
    {
        int terrain = M_Terrain(G.px, G.py);
        if (terrain >= 0 && terrain < (int)(sizeof(terrain_bg) / sizeof(terrain_bg[0])))
            bg_sprite = terrain_bg[terrain];
    }
    bt_active = 1;
    bt_result = 0;
    bstate = BS_INTRO;
    bturn = 0;
    pages_fired = 0;
    pg_running = -1;
    msg_timer = 46;
    cur_actor = 0;
    naction = 0;
    total_exp = total_gold = 0;
    bmsg_clear();
    bmsg_add(troop_db[troop_id].name, " apareceu!", 0, 0);
    for (i = 0; i < G.nparty; i++) G.party[i].defending = 0;
    (void)first_strike;
    return 1;
}

/* -------------------------------------------------- troop page machine */
static const trooppg_rec_t *troop_pages(int *n)
{
    const u8 *d = TPDIR_PTR + troop * 8;
    u32 off = *(const u32 *)d;
    u16 np = *(const u16 *)(d + 4);
    if (!off || !np) { *n = 0; return 0; }
    *n = np;
    return (const trooppg_rec_t *)(TPAGES_PTR + off);
}

static int page_conditions(const trooppg_rec_t *pg)
{
    if (!pg->cflags) return bturn == 0;      /* unconditional: opening only */
    if ((pg->cflags & 1) && !G.switches[pg->sw_a_id]) return 0;
    if ((pg->cflags & 2) && !G.switches[pg->sw_b_id]) return 0;
    if ((pg->cflags & 4) && G.vars[pg->var_id & (NVARS - 1)] < pg->var_value) return 0;
    if (pg->cflags & 8) {   /* turns elapsed: turn_a + k * turn_b */
        int t = bturn;
        if (t < pg->turn_a) return 0;
        if (pg->turn_b) {
            if (((t - pg->turn_a) % pg->turn_b) != 0) return 0;
        } else if (t != pg->turn_a) return 0;
    }
    if (pg->cflags & 16) {  /* monster HP % */
        int f = BT_EnemyHPFrac(pg->enemy_idx);
        if (f < pg->ehp_min || f > pg->ehp_max) return 0;
    }
    if (pg->cflags & 32) {  /* actor HP % */
        int slot = P_Find(pg->actor_id);
        int f;
        if (slot < 0) return 0;
        f = P_MaxHP(slot) ? (int)G.party[slot].hp * 100 / P_MaxHP(slot) : 0;
        if (f < pg->ahp_min || f > pg->ahp_max) return 0;
    }
    return 1;
}

/* find the next page to run; starts its script through the interpreter */
static int pages_check(void)
{
    int n, i;
    const trooppg_rec_t *pgs = troop_pages(&n);
    if (!pgs) return 0;
    for (i = 0; i < n && i < 32; i++) {
        if (pages_fired & (1u << i)) continue;
        if (!page_conditions(&pgs[i])) continue;
        pages_fired |= (1u << i);
        pg_running = i;
        EV_StartBattlePage(pgs[i].code);
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------ helpers */
int BT_EnemyHPFrac(int member1based)
{
    int i = member1based - 1;
    const enemy_def_t *d;
    s32 mx;
    if (i < 0 || i >= nfoes) return 0;
    d = &enemy_db[foes[i].id];
    mx = d->hp;
    if (!mx) return 0;
    if (foes[i].dead) return 0;
    return (int)(foes[i].hp * 100 / mx);
}

void BT_ChangeMonsterHP(int member, s32 delta, int can_kill)
{
    if (member < 0 || member >= nfoes) return;
    if (foes[member].dead) return;
    foes[member].hp = (s16)(foes[member].hp + delta);
    foes[member].flash = 12;
    if (foes[member].hp <= 0) {
        if (!can_kill) foes[member].hp = 1;
        else {
            foes[member].hp = 0;
            foes[member].dead = 1;
            S_PlayName("Explosion2");
        }
    }
}

void BT_ShowHidden(int member, int show)
{
    if (member < 0 || member >= nfoes) return;
    foes[member].hidden = show ? 0 : 1;
}

int BT_MonsterAlive(int member)
{
    if (member < 0 || member >= nfoes) return 0;
    return !foes[member].dead && !foes[member].hidden;
}

void BT_Terminate(int victory)
{
    (void)victory;
    bt_result = 2;          /* abort == escape for continuation purposes */
    bt_active = 0;
}

static int alive_foes(void)
{
    int i, n = 0;
    for (i = 0; i < nfoes; i++)
        if (!foes[i].dead && !foes[i].hidden) n++;
    return n;
}

/* --------------------------------------------------------- combat math */
static int phys_damage(int atk, int def, int *crit)
{
    int d = atk / 2 - def / 4;
    if (d <= 0) d = RND(3);
    else {
        d += d * (RND(40) - 20) / 100;
        if (d < 1) d = 1;
    }
    *crit = 0;
    if (RND(100) < 8) { d *= 2; *crit = 1; }
    return d;
}

static int skill_damage(const skill_def_t *sk, int ea, int ed, int sa, int sd)
{
    s32 p = sk->power;
    s32 ph = p * sk->phys_rate / 100;
    s32 mg = p * sk->mag_rate / 100;
    s32 d = 0;
    d += ph * (sa * 2 - sd) / 50;
    d += mg * (ea * 2 - ed) / 100;
    d /= 2;
    if (d <= 0) d = RND(3);
    else {
        d += d * (RND(40) - 20) / 100;
        if (d < 1) d = 1;
    }
    return (int)d;
}

static int skill_cost(int slot, int skid)
{
    const skill_def_t *sk = &skill_db[skid];
    if (sk->sp_pct) return P_MaxSP(slot) * sk->sp_cost / 100;
    return sk->sp_cost;
}

static void queue_enemy_actions(void)
{
    int i;
    for (i = 0; i < nfoes && naction < MAX_PARTY + MAX_ENEMY; i++) {
        int t, guard = 16;
        if (foes[i].dead || foes[i].hidden) continue;
        t = G.nparty ? RND(G.nparty) : 0;
        while (guard-- > 0 && G.party[t].dead) t = (t + 1) % (G.nparty ? G.nparty : 1);
        actions[naction].kind = 5;
        actions[naction].actor = (u8)i;
        actions[naction].target = (u8)t;
        naction++;
    }
}

/* sort the queued actions by agility: enemy agility vs actor agility */
static int action_agi(const action_t *a)
{
    if (a->kind == 5) return enemy_db[foes[a->actor].id].agi;
    return P_Agi(a->actor);
}

static void sort_actions(void)
{
    int i, j;
    for (i = 1; i < naction; i++) {
        action_t t = actions[i];
        j = i - 1;
        while (j >= 0 && action_agi(&actions[j]) < action_agi(&t)) {
            actions[j + 1] = actions[j];
            j--;
        }
        actions[j + 1] = t;
    }
}

static void foe_hit(int t, int dmg, const char *whatname)
{
    foes[t].hp = (s16)(foes[t].hp - dmg);
    foes[t].flash = 14;
    if (foes[t].hp <= 0) {
        foes[t].hp = 0;
        foes[t].dead = 1;
        total_exp += enemy_db[foes[t].id].exp;
        total_gold += enemy_db[foes[t].id].gold;
        bmsg_add(whatname, 0, 0, 0);
        bmsg_add("", "foi derrotado!", 0, 0);
        S_PlayName("Explosion2");
    }
}

static void party_hit(int slot, int dmg)
{
    party_actor_t *a = &G.party[slot];
    if (a->defending) dmg /= 2;
    a->hp = (s16)(a->hp - dmg);
    if (a->hp <= 0) {
        a->hp = 0;
        a->dead = 1;
        bmsg_add(actor_db[a->id].name, " caiu!", 0, 0);
    }
}

static void exec_action(const action_t *a)
{
    int crit;
    switch (a->kind) {
    case 1: {                                   /* hero attacks */
        int t = a->target;
        int d;
        if (foes[t].dead) return;
        d = phys_damage(P_Atk(a->actor), enemy_db[foes[t].id].def, &crit);
        bmsg_add(actor_db[G.party[a->actor].id].name, " ataca!", d, 1);
        if (crit) bmsg_add("Golpe critico!", 0, 0, 0);
        S_PlayName("Attack1");
        foe_hit(t, d, enemy_db[foes[t].id].name);
        break;
    }
    case 3:                                     /* defend */
        G.party[a->actor].defending = 1;
        bmsg_add(actor_db[G.party[a->actor].id].name, " defende.", 0, 0);
        break;
    case 2: {                                   /* skill */
        const skill_def_t *sk = &skill_db[a->arg];
        int t = a->target;
        int d;
        if (foes[t].dead || foes[t].hidden) return;
        G.party[a->actor].sp = (s16)(G.party[a->actor].sp -
                                     skill_cost(a->actor, a->arg));
        S_PlayName("Magic1");
        if (sk->affect_hp && !sk->absorb) {
            if (sk->scope == 3 || sk->scope == 4) {
                int h, healed = 0;
                for (h = 0; h < G.nparty; h++) {
                    if (G.party[h].dead) continue;
                    d = sk->power > 0 ? sk->power * 3 : 0;
                    G.party[h].hp = (s16)(G.party[h].hp + d > P_MaxHP(h) ?
                                          P_MaxHP(h) : G.party[h].hp + d);
                    healed = 1;
                }
                if (healed) bmsg_add(sk->name, "!", 0, 0);
            } else {
                bmsg_add(sk->name, "!", 0, 0);
                d = skill_damage(sk, P_Spi(a->actor), enemy_db[foes[t].id].spi,
                                 P_Atk(a->actor), enemy_db[foes[t].id].def);
                bmsg_add("", "dano:", d, 1);
                foe_hit(t, d, enemy_db[foes[t].id].name);
            }
        } else {
            bmsg_add(sk->name, "!", 0, 0);
            d = skill_damage(sk, P_Spi(a->actor), enemy_db[foes[t].id].spi,
                             P_Atk(a->actor), enemy_db[foes[t].id].def);
            bmsg_add("", "dano:", d, 1);
            foe_hit(t, d, enemy_db[foes[t].id].name);
        }
        break;
    }
    case 4: {                                   /* item */
        const item_def_t *it = &item_db[a->arg];
        int t = a->target;
        int amt = it->rec_hp + P_MaxHP(t) * it->rec_hp_pct / 100;
        if (amt) {
            G.party[t].hp = (s16)(G.party[t].hp + amt > P_MaxHP(t) ?
                                  P_MaxHP(t) : G.party[t].hp + amt);
            if (G.party[t].hp > 0) G.party[t].dead = 0;
            S_PlayName("Recovery1");
        }
        if (G.items[a->arg]) G.items[a->arg]--;
        bmsg_add("Usou ", it->name, 0, 0);
        break;
    }
    case 5: {                                   /* enemy attacks */
        int t = a->target;
        int d;
        if (G.party[t].dead) return;
        d = phys_damage(enemy_db[foes[a->actor].id].atk, P_Def(t), &crit);
        bmsg_add(enemy_db[foes[a->actor].id].name, " ataca!", d, 1);
        S_PlayName("Damage1");
        party_hit(t, d);
        break;
    }
    }
}

static int party_wiped(void)
{
    int i;
    for (i = 0; i < G.nparty; i++)
        if (!G.party[i].dead) return 0;
    return 1;
}

static void victory(void)
{
    int i;
    bt_result = 1;
    bstate = BS_END;
    bmsg_add("Vitoria!", 0, 0, 0);
    if (total_exp) {
        bmsg_add("EXP:", "", total_exp, 1);
        for (i = 0; i < G.nparty; i++) {
            int ol = G.party[i].level;
            if (G.party[i].dead) continue;
            P_GainExp(i, (int)total_exp);
            if (G.party[i].level > ol)
                bmsg_add(actor_db[G.party[i].id].name, " subiu de nivel!", 0, 0);
        }
    }
    if (total_gold) {
        G.gold += total_gold;
        bmsg_add("Moedas:", "", total_gold, 1);
    }
    msg_timer = 90;
    S_PlayName("Chime1");
}

/* -------------------------------------------------------------- update */
void BT_Update(void)
{
    int i;

    V_TintStep();
    PIC_Update();

    /* scripted troop page owns the scene while the interpreter runs */
    if (IP.active && IP.battle_ctx) {
        EV_Update();
        if (MSG_Busy()) MSG_Update();
        return;
    }
    if (MSG_Busy()) { MSG_Update(); return; }
    pg_running = -1;

    for (i = 0; i < nfoes; i++)
        if (foes[i].flash) foes[i].flash--;

    switch (bstate) {
    case BS_INTRO:
        if (msg_timer > 0) msg_timer -= g_ticks;
        if (msg_timer <= 0 || (pad_hit & (PAD_A | PAD_C | PAD_START))) {
            if (!pages_check()) {
                bstate = BS_COMMAND;
                cur_actor = 0;
                menu_sel = 0;
                bmsg_clear();
            } else bstate = BS_PAGES;
        }
        break;

    case BS_PAGES:
        if (pages_check()) break;
        /* the last page finished; resume where the fight left off */
        if (!alive_foes()) { victory(); break; }
        if (party_wiped()) { bt_result = 3; bt_active = 0; break; }
        bstate = BS_COMMAND;
        break;

    case BS_COMMAND: {
        /* next living actor picks a command */
        if (!alive_foes()) { victory(); break; }
        if (party_wiped()) { bt_result = 3; bt_active = 0; break; }
        while (cur_actor < G.nparty && G.party[cur_actor].dead) cur_actor++;
        if (cur_actor >= G.nparty) {
            /* enemies queue, then everything executes in agility order */
            queue_enemy_actions();
            sort_actions();
            exec_i = 0;
            bstate = BS_EXEC;
            msg_timer = 10;
            break;
        }
        if (pad_hit & PAD_UP)   { menu_sel = (menu_sel + 4) % 5; S_Play(SFX_CURSOR1); }
        if (pad_hit & PAD_DOWN) { menu_sel = (menu_sel + 1) % 5; S_Play(SFX_CURSOR1); }
        if (pad_hit & PAD_B) {
            if (cur_actor > 0) { cur_actor--; naction--; }
            break;
        }
        if (pad_hit & (PAD_A | PAD_C | PAD_START)) {
            S_Play(SFX_DECISION1);
            switch (menu_sel) {
            case 0:                             /* attack */
                target_sel = 0;
                while (foes[target_sel].dead && target_sel < nfoes - 1) target_sel++;
                bstate = BS_TARGET;
                break;
            case 1: {                           /* skill */
                nskills = P_SkillList(cur_actor, skill_list, 32);
                if (nskills) { list_sel = 0; bstate = BS_SKILL; }
                else S_Play(SFX_BUZZER1);
                break;
            }
            case 2:                             /* defend */
                actions[naction].kind = 3;
                actions[naction].actor = (u8)cur_actor;
                naction++;
                cur_actor++;
                break;
            case 3: {                           /* item */
                nitems = 0;
                for (i = 1; i < NITEMS && nitems < 32; i++)
                    if (G.items[i] && item_db[i].type == 0)
                        item_list[nitems++] = (u16)i;
                if (nitems) { list_sel = 0; bstate = BS_ITEM; }
                else S_Play(SFX_BUZZER1);
                break;
            }
            case 4:                             /* escape */
                if (!allow_escape) { S_Play(SFX_BUZZER1); break; }
                if (RND(100) < 70) {
                    bt_result = 2;
                    bmsg_add("Fugiu!", 0, 0, 0);
                    bstate = BS_MSG;
                    msg_timer = 30;
                } else {
                    bmsg_add("Nao conseguiu fugir!", 0, 0, 0);
                    actions[naction].kind = 0; naction++;
                    cur_actor = G.nparty;   /* give up the round */
                }
                break;
            }
        }
        break;
    }

    case BS_TARGET:
        if (pad_hit & PAD_LEFT)  { target_sel = (target_sel + nfoes - 1) % nfoes; S_Play(SFX_CURSOR1); }
        if (pad_hit & PAD_RIGHT) { target_sel = (target_sel + 1) % nfoes; S_Play(SFX_CURSOR1); }
        while (foes[target_sel].dead) target_sel = (target_sel + 1) % nfoes;
        if (pad_hit & PAD_B) bstate = BS_COMMAND;
        if (pad_hit & (PAD_A | PAD_C | PAD_START)) {
            S_Play(SFX_DECISION1);
            actions[naction].kind = 1;
            actions[naction].actor = (u8)cur_actor;
            actions[naction].target = (u8)target_sel;
            naction++;
            cur_actor++;
            bstate = BS_COMMAND;
        }
        break;

    case BS_SKILL:
        if (pad_hit & PAD_UP)   { list_sel = (list_sel + nskills - 1) % nskills; S_Play(SFX_CURSOR1); }
        if (pad_hit & PAD_DOWN) { list_sel = (list_sel + 1) % nskills; S_Play(SFX_CURSOR1); }
        if (pad_hit & PAD_B) bstate = BS_COMMAND;
        if (pad_hit & (PAD_A | PAD_C | PAD_START)) {
            int sk = skill_list[list_sel];
            if (G.party[cur_actor].sp < skill_cost(cur_actor, sk)) {
                S_Play(SFX_BUZZER1);
                break;
            }
            S_Play(SFX_DECISION1);
            /* scope 2 = all enemies, otherwise first living foe */
            if (skill_db[sk].scope == 2) target_sel = -1;
            else {
                target_sel = 0;
                while (foes[target_sel].dead && target_sel < nfoes - 1) target_sel++;
            }
            if (!skill_db[sk].affect_hp && skill_db[sk].power <= 0) target_sel = cur_actor;
            actions[naction].kind = 2;
            actions[naction].actor = (u8)cur_actor;
            actions[naction].target = (u8)(target_sel < 0 ? 0 : target_sel);
            actions[naction].arg = (u8)sk;
            naction++;
            cur_actor++;
            bstate = BS_COMMAND;
        }
        break;

    case BS_ITEM:
        if (pad_hit & PAD_UP)   { list_sel = (list_sel + nitems - 1) % nitems; S_Play(SFX_CURSOR1); }
        if (pad_hit & PAD_DOWN) { list_sel = (list_sel + 1) % nitems; S_Play(SFX_CURSOR1); }
        if (pad_hit & PAD_B) bstate = BS_COMMAND;
        if (pad_hit & (PAD_A | PAD_C | PAD_START)) {
            S_Play(SFX_DECISION1);
            actions[naction].kind = 4;
            actions[naction].actor = (u8)cur_actor;
            actions[naction].target = (u8)cur_actor;
            actions[naction].arg = (u8)item_list[list_sel];
            naction++;
            cur_actor++;
            bstate = BS_COMMAND;
        }
        break;

    case BS_EXEC: {
        if (msg_timer > 0) { msg_timer -= g_ticks; break; }
        if (nbmsg) {
            /* drain the rolling log unless the player holds a button */
            if (pad_hit & (PAD_A | PAD_B | PAD_C | PAD_START)) { nbmsg = 0; bmsg_clear(); }
            else if (msg_timer <= 0) { nbmsg = 0; bmsg_clear(); }
            break;
        }
        if (exec_i < naction) {
            /* a troop page can interrupt between actions */
            if (pages_check()) { bstate = BS_PAGES; break; }
            exec_action(&actions[exec_i]);
            exec_i++;
            if (!alive_foes()) { victory(); return; }
            if (party_wiped()) { bt_result = 3; bt_active = 0; return; }
            msg_timer = nbmsg ? 26 : 6;
            return;
        }
        {
            bturn++;
            for (i = 0; i < G.nparty; i++) G.party[i].defending = 0;
            if (pages_check()) { bstate = BS_PAGES; break; }
            naction = 0;
            cur_actor = 0;
            bstate = BS_COMMAND;
        }
        break;
    }

    case BS_MSG:
        if (msg_timer > 0) msg_timer -= g_ticks;
        if (msg_timer <= 0 || (pad_hit & (PAD_A | PAD_C | PAD_START)))
            bt_active = 0;              /* escape confirmed */
        break;

    case BS_END:
        if (msg_timer > 0) msg_timer -= g_ticks;
        if (msg_timer <= 0 || (pad_hit & (PAD_A | PAD_C | PAD_START)))
            bt_active = 0;
        break;
    }
}



/* -------------------------------------------------------------- render */
/* band-safe scene phase: backdrop + enemy sprites (only band-clipped
 * blitters, no window/text fillers) - both SH2s run it concurrently */
static void bt_scene(void)
{
    int i;
    if (bg_sprite >= 0) {
        V_SpriteOpaque(bg_sprite, 0, 0);
    } else {
        V_Clear(C_WINDOW);
    }

    /* the enemies row */
    for (i = 0; i < nfoes; i++) {
        const enemy_def_t *d = &enemy_db[foes[i].id];
        const sprite_rec_t *sr;
        int ox, oy;
        if (foes[i].dead || foes[i].hidden) continue;
        sr = SPRDIR_PTR + d->spr;
        ox = foes[i].x * SCR_W / 320 - sr->w / 2;
        oy = foes[i].y * SCR_H / 240;
        if (foes[i].flash) {
            /* hit flash: redraw shifted + flashed */
            V_Sprite(d->spr, 0, 0, sr->w, sr->h, ox + 2, oy);
            foes[i].flash--;
        } else {
            V_Sprite(d->spr, 0, 0, sr->w, sr->h, ox, oy);
        }
    }
}

/* 1 when every scene sprite is safe to draw on the slave (no LZ sheet:
 * those decode into the single shared bigpic slot the master owns) */
static int bt_scene_slave_ok(void)
{
    int i;
    if (bg_sprite >= 0 &&
        *(const u32 *)(SPRPX_PTR + SPRDIR_PTR[bg_sprite].off) == 0xFFFFFFFFu)
        return 0;
    for (i = 0; i < nfoes; i++) {
        const enemy_def_t *d = &enemy_db[foes[i].id];
        if (foes[i].dead || foes[i].hidden) continue;
        if (*(const u32 *)(SPRPX_PTR + SPRDIR_PTR[d->spr].off) == 0xFFFFFFFFu)
            return 0;
    }
    return 1;
}

/* slave SH2 entry (sound.c dispatches 0xBxxx jobs here) */
void BT_RenderSlaveScene(void)
{
    bt_scene();
}

void BT_Render(void)
{
    int i;
    char buf[16];
    static u16 bt_job_seq;

#ifdef PROF_NOSLV
    V_SetBand(0, 0, SCR_H);
    bt_scene();
#else
    if (bt_scene_slave_ok()) {
        volatile u32 guard = 0;
        MARS_SYS_COMM0 = (u16)(0xB000 | (bt_job_seq++ & 0x0FFF));
        V_SetBand(0, 112, SCR_H);
        bt_scene();
        while (MARS_SYS_COMM0 != 0 && guard++ < 4000000u)
            ;
        V_SetBand(0, 0, SCR_H);
    } else {
        V_SetBand(0, 0, SCR_H);
        bt_scene();
    }
#endif

    /* target marker (text layer: master only) */
    if (bstate == BS_TARGET) {
        for (i = 0; i < nfoes; i++) {
            const enemy_def_t *d = &enemy_db[foes[i].id];
            const sprite_rec_t *sr = SPRDIR_PTR + d->spr;
            int ox, oy;
            if (foes[i].dead || foes[i].hidden || i != target_sel) continue;
            ox = foes[i].x * SCR_W / 320 - sr->w / 2;
            oy = foes[i].y * SCR_H / 240;
            V_Text(ox + sr->w / 2 - 4, oy - 12, "v", C_YELLOW);
        }
    }

    /* party status strip */
    for (i = 0; i < G.nparty; i++) {
        int x = 4 + i * 80;
        const actor_def_t *d = &actor_db[G.party[i].id];
        V_Window(x, SCR_H - 34, 76, 32);
        V_Text(x + 4, SCR_H - 30, d->name, G.party[i].dead ? C_GREY : C_WHITE);
        V_Text(x + 4, SCR_H - 18, V_Itoa(G.party[i].hp, buf), C_GREEN);
        V_Text(x + 34, SCR_H - 18, "/", C_GREY);
        V_Text(x + 42, SCR_H - 18, V_Itoa(P_MaxHP(i), buf), C_CYAN);
        if (bstate == BS_COMMAND && i == cur_actor)
            V_Text(x + 68, SCR_H - 30, "*", C_YELLOW);
    }

    /* command window / message line */
    if (bstate == BS_COMMAND && cur_actor < G.nparty) {
        static const char *opt[5];
        opt[0] = T_ATTACK; opt[1] = T_SKILL; opt[2] = T_DEFEND;
        opt[3] = T_ITEM;   opt[4] = T_ESCAPE;
        V_Window(SCR_W - 92, SCR_H - 130, 88, 94);
        for (i = 0; i < 5; i++) {
            V_Text(SCR_W - 78, SCR_H - 124 + i * 17, opt[i],
                   i == menu_sel ? C_YELLOW : C_WHITE);
        }
    }

    if (bstate == BS_SKILL || bstate == BS_ITEM) {
        V_Window(4, 4, 220, 120);
        if (bstate == BS_SKILL) {
            for (i = 0; i < nskills && i < 8; i++) {
                const skill_def_t *sk = &skill_db[skill_list[i]];
                V_Text(16, 14 + i * 14, sk->name, i == list_sel ? C_YELLOW : C_WHITE);
                V_Text(190, 14 + i * 14, V_Itoa(skill_cost(cur_actor, skill_list[i]), buf), C_CYAN);
            }
        } else {
            for (i = 0; i < nitems && i < 8; i++) {
                V_Text(16, 14 + i * 14, item_db[item_list[i]].name,
                       i == list_sel ? C_YELLOW : C_WHITE);
                V_Text(190, 14 + i * 14, V_Itoa(G.items[item_list[i]], buf), C_CYAN);
            }
        }
    }

    /* rolling message log */
    if (nbmsg) {
        V_Window(4, 4, SCR_W - 8, 46);
        for (i = 0; i < nbmsg; i++)
            V_Text(12, 12 + i * 13, bmsg[i], C_WHITE);
    }

    if (msg_active) MSG_Draw();
    if (numinput_active) {
        extern void MSG_NumInputDraw(void);
        MSG_NumInputDraw();
    }
    PIC_Draw();
}
