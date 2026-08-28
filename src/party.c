/*
 * Asgard Chapter 32X - party state, stats, levelling, runtime skill learning.
 */
#include "rt.h"

static int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

/* skills learnt/forgetten by events: small per-slot runtime lists */
#define XSKILL_MAX 12
static u16 xskills[MAX_PARTY][XSKILL_MAX];

void P_ClearSkills(void)
{
    int i, j;
    for (i = 0; i < MAX_PARTY; i++)
        for (j = 0; j < XSKILL_MAX; j++)
            xskills[i][j] = 0;
}

void P_LearnSkill(int slot, int skill)
{
    int j;
    if (slot < 0 || slot >= G.nparty || P_HasSkill(slot, skill)) return;
    for (j = 0; j < XSKILL_MAX; j++)
        if (!xskills[slot][j]) { xskills[slot][j] = (u16)skill; return; }
}

void P_ForgetSkill(int slot, int skill)
{
    int j;
    if (slot < 0 || slot >= G.nparty) return;
    for (j = 0; j < XSKILL_MAX; j++)
        if (xskills[slot][j] == skill) xskills[slot][j] = 0;
}

static const actor_def_t *adef(int slot)
{
    return &actor_db[G.party[slot].id];
}

static int equip_bonus(int slot, int which)
{
    const party_actor_t *a = &G.party[slot];
    int total = 0, i;
    u8 eq[5];
    eq[0] = a->weapon; eq[1] = a->shield; eq[2] = a->armor;
    eq[3] = a->helmet; eq[4] = a->accessory;
    for (i = 0; i < 5; i++) {
        const item_def_t *it;
        if (!eq[i] || eq[i] >= NITEMS) continue;
        it = &item_db[eq[i]];
        switch (which) {
        case 0: total += it->atk; break;
        case 1: total += it->def; break;
        case 2: total += it->spi; break;
        case 3: total += it->agi; break;
        }
    }
    return total;
}

int P_MaxHP(int slot) { int l = clampi(G.party[slot].level, 1, 60); return adef(slot)->hp[l - 1]; }
int P_MaxSP(int slot) { int l = clampi(G.party[slot].level, 1, 60); return adef(slot)->sp[l - 1]; }
int P_Atk(int slot)   { int l = clampi(G.party[slot].level, 1, 60); return adef(slot)->atk[l - 1] + equip_bonus(slot, 0); }
int P_Def(int slot)   { int l = clampi(G.party[slot].level, 1, 60); return adef(slot)->def[l - 1] + equip_bonus(slot, 1); }
int P_Spi(int slot)   { int l = clampi(G.party[slot].level, 1, 60); return adef(slot)->spi[l - 1] + equip_bonus(slot, 2); }
int P_Agi(int slot)   { int l = clampi(G.party[slot].level, 1, 60); return adef(slot)->agi[l - 1] + equip_bonus(slot, 3); }

int P_Find(int id)
{
    int i;
    for (i = 0; i < G.nparty; i++)
        if (G.party[i].id == id) return i;
    return -1;
}

int P_HasSkill(int slot, int skill)
{
    const actor_def_t *d = adef(slot);
    int i;
    for (i = 0; i < d->nskill; i++)
        if (d->skill_id[i] == skill && d->skill_lvl[i] <= G.party[slot].level) return 1;
    for (i = 0; i < XSKILL_MAX; i++)
        if (xskills[slot][i] == skill) return 1;
    return 0;
}

int P_SkillList(int slot, u16 *out, int max)
{
    const actor_def_t *d = adef(slot);
    int i, n = 0;
    for (i = 0; i < d->nskill && n < max; i++)
        if (d->skill_lvl[i] <= G.party[slot].level) {
            int j, dup = 0;
            for (j = 0; j < n; j++) if (out[j] == d->skill_id[i]) dup = 1;
            if (!dup) out[n++] = d->skill_id[i];
        }
    for (i = 0; i < XSKILL_MAX && n < max; i++)
        if (xskills[slot][i]) {
            int j, dup = 0;
            for (j = 0; j < n; j++) if (out[j] == xskills[slot][i]) dup = 1;
            if (!dup) out[n++] = xskills[slot][i];
        }
    return n;
}

static void init_slot(int slot, int id)
{
    party_actor_t *a = &G.party[slot];
    const actor_def_t *d = &actor_db[id];
    int j;
    a->id = (u8)id;
    a->level = d->lvl ? d->lvl : 1;
    a->exp = d->exp[a->level > 0 ? a->level - 1 : 0];
    a->weapon = d->weapon; a->shield = d->shield; a->armor = d->armor;
    a->helmet = d->helmet; a->accessory = d->accessory;
    a->hp = (s16)P_MaxHP(slot);
    a->sp = (s16)P_MaxSP(slot);
    a->dead = 0; a->defending = 0;
    for (j = 0; j < XSKILL_MAX; j++) xskills[slot][j] = 0;
}

void P_AddActor(int id)
{
    if (id <= 0 || id >= NACTORS) return;
    if (P_Find(id) >= 0) return;
    if (G.nparty >= MAX_PARTY) return;
    init_slot(G.nparty, id);
    G.nparty++;
}

void P_RemoveActor(int id)
{
    int i = P_Find(id), j;
    if (i < 0) return;
    for (j = i; j < G.nparty - 1; j++) G.party[j] = G.party[j + 1];
    G.nparty--;
    G.party[G.nparty].id = 0;
}

void P_FullHeal(void)
{
    int i;
    for (i = 0; i < G.nparty; i++) {
        G.party[i].hp = (s16)P_MaxHP(i);
        G.party[i].sp = (s16)P_MaxSP(i);
        G.party[i].dead = 0;
    }
}

void P_GainExp(int slot, int exp)
{
    party_actor_t *a = &G.party[slot];
    const actor_def_t *d = adef(slot);
    a->exp += exp;
    if (a->exp < 0) a->exp = 0;
    while (a->level < 60 && a->exp >= d->exp[a->level]) {
        int ohp = P_MaxHP(slot), osp = P_MaxSP(slot);
        a->level++;
        a->hp = (s16)(a->hp + (P_MaxHP(slot) - ohp));
        a->sp = (s16)(a->sp + (P_MaxSP(slot) - osp));
    }
    if (a->hp > P_MaxHP(slot)) a->hp = (s16)P_MaxHP(slot);
    if (a->sp > P_MaxSP(slot)) a->sp = (s16)P_MaxSP(slot);
}

void P_Init(void)
{
    int i;
    for (i = 0; i < NSWITCHES; i++) G.switches[i] = 0;
    for (i = 0; i < NVARS; i++) G.vars[i] = 0;
    for (i = 0; i < MAX_ITEMS; i++) G.items[i] = 0;
    for (i = 0; i < MAX_PARTY; i++) G.party[i].id = 0;
    P_ClearSkills();
    G.nparty = 0;
    G.gold = 0;
    G.menu_disabled = 0;
    G.save_disabled = 0;
    for (i = 0; i < PARTY0_N; i++)
        P_AddActor(party0[i]);
    if (!G.nparty) P_AddActor(1);
    G.pdir = 2; G.ppat = 1; G.pspeed = 4;
    G.hero_hidden = 0;
    G.hero_spr = 0;
    PIC_Reset();
}
