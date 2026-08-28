/*
 * Raintown Slickers 32X - field menu (status / items / skills).
 */
#include "rt.h"

u8 menu_active;

typedef enum { MM_MAIN, MM_ITEM, MM_SKILL_WHO, MM_SKILL, MM_STATUS } mstate_t;
static mstate_t ms;
static int sel, sub, top, who;
static u16 list[64];
static int nlist;

static const char *main_opts[4] = { T_ITEMU, T_SKILLU, "Status", "Close" };

void MENU_Open(void)
{
    menu_active = 1;
    ms = MM_MAIN;
    sel = 0; sub = 0; top = 0; who = 0;
}

static void build_items(void)
{
    int i;
    nlist = 0;
    for (i = 1; i < NITEMS && nlist < 64; i++)
        if (G.items[i]) list[nlist++] = (u16)i;
}

static void build_skills(void)
{
    nlist = P_SkillList(who, list, 64);
}

void MENU_Update(void)
{
    switch (ms) {
    case MM_MAIN:
        if (pad_hit & (PAD_UP | PAD_DOWN)) S_Play(SFX_CURSOR1);
        if (pad_hit & PAD_UP)   sel = (sel + 3) % 4;
        if (pad_hit & PAD_DOWN) sel = (sel + 1) % 4;
        if (pad_hit & (PAD_A | PAD_C | PAD_START)) {
            S_Play(SFX_DECISION1);
            switch (sel) {
            case 0: build_items(); sub = top = 0; ms = MM_ITEM; break;
            case 1: who = 0; sub = 0; ms = MM_SKILL_WHO; break;
            case 2: ms = MM_STATUS; break;
            case 3: menu_active = 0; break;
            }
        }
        if (pad_hit & PAD_B) menu_active = 0;
        break;

    case MM_ITEM:
        if (nlist) {
            if (pad_hit & PAD_UP)   sub = (sub + nlist - 1) % nlist;
            if (pad_hit & PAD_DOWN) sub = (sub + 1) % nlist;
            if (pad_hit & (PAD_A | PAD_C)) {
                int id = list[sub];
                const item_def_t *it = &item_db[id];
                if (it->type == 0) {                 /* consumable */
                    int t, healed = 0;
                    for (t = 0; t < G.nparty; t++) {
                        int hp = it->rec_hp + P_MaxHP(t) * it->rec_hp_pct / 100;
                        int sp = it->rec_sp + P_MaxSP(t) * it->rec_sp_pct / 100;
                        if (!hp && !sp) continue;
                        G.party[t].hp = (s16)(G.party[t].hp + hp);
                        G.party[t].sp = (s16)(G.party[t].sp + sp);
                        if (G.party[t].hp > P_MaxHP(t)) G.party[t].hp = (s16)P_MaxHP(t);
                        if (G.party[t].sp > P_MaxSP(t)) G.party[t].sp = (s16)P_MaxSP(t);
                        if (hp > 0 && G.party[t].hp > 0) G.party[t].dead = 0;
                        healed = 1;
                        break;
                    }
                    if (healed) S_Play(SFX_RECOVERY1);
                    if (healed && G.items[id]) {
                        G.items[id]--;
                        build_items();
                        if (sub >= nlist) sub = nlist ? nlist - 1 : 0;
                    }
                }
            }
        }
        if (pad_hit & PAD_B) ms = MM_MAIN;
        break;

    case MM_SKILL_WHO:
        if (pad_hit & PAD_UP)   who = (who + G.nparty - 1) % G.nparty;
        if (pad_hit & PAD_DOWN) who = (who + 1) % G.nparty;
        if (pad_hit & (PAD_A | PAD_C)) { build_skills(); sub = 0; ms = MM_SKILL; }
        if (pad_hit & PAD_B) ms = MM_MAIN;
        break;

    case MM_SKILL:
        if (nlist) {
            if (pad_hit & PAD_UP)   sub = (sub + nlist - 1) % nlist;
            if (pad_hit & PAD_DOWN) sub = (sub + 1) % nlist;
        }
        if (pad_hit & PAD_B) ms = MM_SKILL_WHO;
        break;

    case MM_STATUS:
        if (pad_hit & (PAD_B | PAD_A | PAD_C)) ms = MM_MAIN;
        break;
    }
}

void MENU_Render(void)
{
    char buf[16];
    int i;

    /* left column: the party */
    V_Window(0, 0, 150, SCR_H - 30);
    for (i = 0; i < G.nparty; i++) {
        int y = 6 + i * 50;
        const actor_def_t *d = &actor_db[G.party[i].id];
        V_Text(8, y, d->name, (ms == MM_SKILL_WHO && i == who) ? C_YELLOW : C_WHITE);
        V_Text(8, y + 13, T_LEVEL, C_CYAN);
        V_Text(30, y + 13, V_Itoa(G.party[i].level, buf), C_WHITE);
        V_Text(8, y + 26, "HP", C_CYAN);
        V_Text(30, y + 26, V_Itoa(G.party[i].hp, buf), C_WHITE);
        V_Text(70, y + 26, "/", C_GREY);
        V_Text(80, y + 26, V_Itoa(P_MaxHP(i), buf), C_GREY);
        V_Text(8, y + 39, "MP", C_CYAN);
        V_Text(30, y + 39, V_Itoa(G.party[i].sp, buf), C_WHITE);
        V_Text(70, y + 39, "/", C_GREY);
        V_Text(80, y + 39, V_Itoa(P_MaxSP(i), buf), C_GREY);
    }

    /* gold */
    V_Window(0, SCR_H - 28, 150, 28);
    V_Text(8, SCR_H - 20, V_Itoa(G.gold, buf), C_YELLOW);
    V_Text(8 + V_TextWidth(buf) + 6, SCR_H - 20, T_GOLD, C_WHITE);

    /* right pane */
    V_Window(154, 0, SCR_W - 154, SCR_H);
    switch (ms) {
    case MM_MAIN:
        for (i = 0; i < 4; i++) {
            V_Text(174, 12 + i * 18, main_opts[i], i == sel ? C_YELLOW : C_WHITE);
            if (i == sel) V_Text(162, 12 + i * 18, ">", C_YELLOW);
        }
        break;
    case MM_ITEM:
        for (i = 0; i < nlist && i < 14; i++) {
            int idx = i;
            V_Text(174, 8 + i * 14, item_db[list[idx]].name,
                   idx == sub ? C_YELLOW : C_WHITE);
            V_Text(SCR_W - 30, 8 + i * 14, V_Itoa(G.items[list[idx]], buf), C_CYAN);
            if (idx == sub) V_Text(162, 8 + i * 14, ">", C_YELLOW);
        }
        if (!nlist) V_Text(174, 12, "- empty -", C_GREY);
        break;
    case MM_SKILL_WHO:
        V_Text(170, 12, "Whose skills?", C_WHITE);
        break;
    case MM_SKILL:
        for (i = 0; i < nlist && i < 14; i++) {
            const skill_def_t *sk = &skill_db[list[i]];
            V_Text(174, 8 + i * 14, sk->name, i == sub ? C_YELLOW : C_WHITE);
            V_Text(SCR_W - 30, 8 + i * 14, V_Itoa(sk->sp_cost, buf), C_CYAN);
            if (i == sub) V_Text(162, 8 + i * 14, ">", C_YELLOW);
        }
        if (!nlist) V_Text(174, 12, "- none -", C_GREY);
        break;
    case MM_STATUS: {
        int s = 0;
        for (s = 0; s < G.nparty && s < 2; s++) {
            int y = 8 + s * 100;
            const actor_def_t *d = &actor_db[G.party[s].id];
            V_Text(166, y, d->name, C_YELLOW);
            V_Text(166, y + 16, "ATK", C_CYAN); V_Text(206, y + 16, V_Itoa(P_Atk(s), buf), C_WHITE);
            V_Text(166, y + 30, "DEF", C_CYAN); V_Text(206, y + 30, V_Itoa(P_Def(s), buf), C_WHITE);
            V_Text(166, y + 44, "SPI", C_CYAN); V_Text(206, y + 44, V_Itoa(P_Spi(s), buf), C_WHITE);
            V_Text(166, y + 58, "AGI", C_CYAN); V_Text(206, y + 58, V_Itoa(P_Agi(s), buf), C_WHITE);
            V_Text(166, y + 72, "EXP", C_CYAN); V_Text(206, y + 72, V_Itoa(G.party[s].exp, buf), C_WHITE);
        }
        break;
    }
    }
}
