/*
 * Asgard Chapter 32X - master SH2 entry point, scene dispatcher.
 *
 * The original ships no title artwork (its Title folder is empty): RPG_RT
 * goes straight to the start map. We do the same after one text card.
 */
#include "rt.h"

game_t G;
u16 pad_now, pad_hit;
#ifdef RT_DEBUG
u16 dbg_pad;
#endif
static u16 pad_prev;

#define MAGIC_BOOT  0x5341     /* 'SA' - C code reached          */
#define MAGIC_VIDEO 0x3332     /* '32' - video up                */

typedef enum { ST_TITLE, ST_MAP, ST_GAMEOVER } state_t;
static state_t state;
static u16 frame;
static u8  title_blink;
#ifdef RT_DEBUG
u16 dbg_state(void) { return (u16)state; }
#endif

#define PAD_MASK (PAD_UP | PAD_DOWN | PAD_LEFT | PAD_RIGHT | \
                  PAD_A | PAD_B | PAD_C | PAD_START)

void I_Poll(void)
{
    u16 level = (u16)(MARS_SYS_COMM8 & PAD_MASK);
    u16 latched = (u16)(MARS_SYS_COMM12 & PAD_MASK);
    MARS_SYS_COMM12 = 0;

    pad_hit = (u16)(latched | (level & ~pad_prev));
    pad_prev = level;
    pad_now = (u16)(level | latched);
#ifdef RT_DEBUG
    { extern u16 dbg_pad; dbg_pad = (u16)(dbg_pad | pad_hit); }  /* accumulate: every edge ever seen */
#endif
}

static u32 rng_state = 0x9D2C7Au;
u32 R_Rand(void)
{
    rng_state = rng_state * 1103515245u + 12345u;
    return (rng_state >> 8) & 0x7FFFFFu;
}

static void title_render(void)
{
    const char *s1 = "SAINT SEIYA RPG";
    const char *s2 = "ASGARD CHAPTER";
    const char *s3 = "32X CONVERSION";
    V_Clear(C_WINDOW);
    V_FillRect(0, 84, SCR_W, 2, (u8)(C_YELLOW - 2));
    V_TextShadow(SCR_W / 2 - V_TextWidth(s1) / 2, 70, s1, C_YELLOW);
    V_TextShadow(SCR_W / 2 - V_TextWidth(s2) / 2, 84, s2, C_WHITE);
    V_TextShadow(SCR_W / 2 - V_TextWidth(s3) / 2, 104, s3, C_CYAN);

    if (title_blink < 30) {
        const char *s = "PRESS START";
        V_Window(SCR_W / 2 - 66, SCR_H - 42, 132, 22);
        V_TextShadow(SCR_W / 2 - V_TextWidth(s) / 2, SCR_H - 36, s, C_WHITE);
    }
}

static void gameover_render(void)
{
    if (SPR_GAMEOVER >= 0)
        V_SpriteOpaque(SPR_GAMEOVER, 0, -8);
    else {
        V_Clear(C_BLACK);
        V_TextShadow(120, 100, "GAME OVER", C_RED);
    }
}

static void new_game(void)
{
    P_Init();
    M_LoadMap(START_MAP, START_X, START_Y);
    state = ST_MAP;
}

int main(void)
{
    u32 timeout;
    u16 lastvb;

    for (timeout = 0; timeout < 2000000; timeout++)
        if (MARS_SYS_COMM4 == 0x535F)
            break;

    MARS_SYS_COMM0 = MAGIC_BOOT;

    V_Init();
    V_LoadPalette();

    MARS_SYS_COMM0 = MAGIC_VIDEO;

    state = ST_TITLE;
    lastvb = MARS_SYS_COMM10;

    for (;;) {
        u16 nowvb = MARS_SYS_COMM10;
        u16 elapsed = (u16)(nowvb - lastvb);
        lastvb = nowvb;
        if (elapsed < 1) elapsed = 1;
        if (elapsed > 4) elapsed = 4;

        I_Poll();

        switch (state) {
        case ST_TITLE:
            title_blink = (u8)((title_blink + elapsed) % 60);
            if (pad_hit & (PAD_START | PAD_A | PAD_C)) {
                if (pad_now & PAD_UP) {
                    /* debug warp: first real map, mid-village */
                    P_Init(); M_LoadMap(2, 50, 100);
                    state = ST_MAP;
                } else if (pad_now & PAD_DOWN) {
                    /* debug warp: the god warrior troph map */
                    P_Init(); M_LoadMap(32, 10, 10);
                    state = ST_MAP;
                } else new_game();
            } else if (pad_hit & PAD_B) {
                /* verification hook: straight into the Fenrir boss troop */
                new_game();
                BT_Start(14, 1, 0);
            }
            break;
        case ST_MAP:
            M_SetTicks(elapsed);
            M_Update();
            if (req_gameover) { req_gameover = 0; state = ST_GAMEOVER; }
            if (req_title) { req_title = 0; state = ST_TITLE; }
            break;
        case ST_GAMEOVER:
            if (pad_hit & (PAD_START | PAD_A | PAD_B | PAD_C)) {
                state = ST_TITLE;
            }
            break;
        }

        switch (state) {
        case ST_TITLE:    title_render(); break;
        case ST_MAP:
            if (bt_active) BT_Render();
            else M_Render();
            break;
        case ST_GAMEOVER: gameover_render(); break;
        }

#ifdef RT_DEBUG
        {
            char b[16];
            extern interp_t IP;
            V_FillRect(0, 0, 320, 12, C_BLACK);
            V_FillRect(0, 24, 320, 12, C_BLACK);
            V_FillRect(0, 38, 320, 12, C_BLACK);
            V_FillRect(0, 50, 320, 14, C_BLACK);
            int code = (IP.active && IP.pc) ? IP.pc->code : -1;
            V_FillRect(2, 2, 8, 8, (u8)(240 + (frame & 7)));
            V_Text(14, 2, "ip", C_WHITE);
            V_Text(30, 2, V_Itoa(IP.active, b), C_YELLOW);
            V_Text(40, 2, "ev", C_WHITE);
            V_Text(56, 2, V_Itoa((s8)IP.event, b), C_YELLOW);
            V_Text(76, 2, "cd", C_WHITE);
            V_Text(92, 2, V_Itoa(code, b), C_CYAN);
            V_Text(140, 2, "rt", C_WHITE);
            V_Text(156, 2, V_Itoa(EV_RoutesActive(), b), C_YELLOW);
            V_Text(170, 2, "ms", C_WHITE);
            V_Text(186, 2, V_Itoa(MSG_Busy(), b), C_YELLOW);
            V_Text(200, 2, "mv", C_WHITE);
            V_Text(216, 2, V_Itoa(G.pmoving, b), C_YELLOW);
            V_Text(2, 26, "pc", C_WHITE);
            V_Text(18, 26, V_Itoa(IP.pc ? (s32)((const u8 *)IP.pc - (AST + AST_OFF_CODE)) : -1, b), C_ORANGE);
            V_Text(96, 26, "map", C_WHITE);
            V_Text(120, 26, V_Itoa(G.map, b), C_GREEN);
            V_Text(150, 26, "xy", C_WHITE);
            V_Text(166, 26, V_Itoa(G.px, b), C_GREEN);
            V_Text(180, 26, ",", C_WHITE);
            V_Text(186, 26, V_Itoa(G.py, b), C_GREEN);
            V_Text(230, 26, "wf", C_WHITE);
            V_Text(246, 26, V_Itoa(IP.wait_frames, b), C_YELLOW);
            {
                extern u16 dbg_starts, dbg_ends, dbg_auto, dbg_t3, dbg_act;
                extern void EV_DbgSlot(int k, int *a, int *e, s32 *pc, s32 *cd,
                                       int *wf, int *bind, int *kw);
                extern u8 nevents_dbg;
                int k;
                V_Text(2, 40, "st", C_WHITE);
                V_Text(18, 40, V_Itoa(dbg_starts, b), C_ORANGE);
                V_Text(48, 40, "en", C_WHITE);
                V_Text(64, 40, V_Itoa(dbg_ends, b), C_ORANGE);
                V_Text(90, 40, "au", C_WHITE);
                V_Text(106, 40, V_Itoa(dbg_auto, b), C_GREEN);
                V_Text(140, 40, "nv", C_WHITE);
                V_Text(156, 40, V_Itoa(nevents, b), C_GREEN);
                V_FillRect(0, 50, 320, 58, C_BLACK);
                {
                    extern void PIC_Dbg(int id, int *spr, int *x, int *y, int *z);
                    int id;
                    for (id = 1; id <= 21; id++) {
                        int spr, px, py, zm;
                        int row = (id - 1) / 7, col = (id - 1) % 7;
                        int x = 2 + col * 45, y = 52 + row * 16;
                        PIC_Dbg(id, &spr, &px, &py, &zm);
                        V_Text(x, y, V_Itoa(id, b), C_WHITE);
                        V_Text(x, y + 7, spr >= 0 ? V_Itoa(spr, b) : ".",
                               spr >= 0 ? C_GREEN : C_WHITE);
                        if (spr >= 0) {
                            V_Text(x + 24, y + 7, V_Itoa(px, b), C_CYAN);
                        }
                    }
                    V_Text(290, 52, "cv", C_WHITE);
                    V_Text(306, 52, V_Itoa(PIC_CoverTop(), b), C_CYAN);
                }
                for (k = 0; k < 4; k++) {
                    int a = 0, e = 0, wf = 0, bn = 0, kw = 0;
                    s32 pc = -1, cd = -1; int y = 100 + k * 7;
                    EV_DbgSlot(k, &a, &e, &pc, &cd, &wf, &bn, &kw);
                    V_Text(2, y, V_Itoa(k, b), C_WHITE);
                    V_Text(12, y, a ? "A" : ".", a ? C_GREEN : C_WHITE);
                    V_Text(20, y, V_Itoa(bn == 0xFFFF ? -1 : bn, b), C_YELLOW);
                    V_Text(52, y, V_Itoa(e, b), C_CYAN);
                    V_Text(72, y, V_Itoa(pc, b), C_ORANGE);
                    V_Text(140, y, V_Itoa(cd, b), C_CYAN);
                    V_Text(200, y, V_Itoa(wf, b), C_YELLOW);
                    V_Text(240, y, V_Itoa(kw, b), C_GREEN);
                }
                /* switches 73..76 (title menu state) + key var 83 */
                V_FillRect(0, 130, 320, 10, C_BLACK);
                {
                    int x = 2;
                    V_Text(x, 132, "s", C_WHITE); x += 9;
                    for (k = 73; k <= 76; k++) {
                        V_Text(x, 132, V_Itoa(G.switches[k], b),
                               G.switches[k] ? C_GREEN : C_WHITE);
                        x += 8;
                    }
                    V_Text(x, 132, "v83", C_WHITE); x += 22;
                    V_Text(x, 132, V_Itoa((int)G.vars[83], b), C_CYAN); x += 24;
                    V_Text(x, 132, "em", C_WHITE); x += 14;
                    V_Text(x, 132, V_Itoa(events[0].code, b), C_YELLOW); x += 42;
                    V_Text(x, 132, V_Itoa(events[1].code, b), C_YELLOW); x += 42;
                }
                V_FillRect(0, 140, 320, 10, C_BLACK);
                {
                    extern u16 dbg_evu, dbg_wt0, dbg_mu;
                    extern u32 dbg_laststart, dbg_lastend;
                    int x = 2;
                    V_Text(x, 142, "mu", C_WHITE); x += 14;
                    V_Text(x, 142, V_Itoa(dbg_mu, b), C_GREEN); x += 36;
                    V_Text(x, 142, "eu", C_WHITE); x += 14;
                    V_Text(x, 142, V_Itoa(dbg_evu, b), C_GREEN); x += 36;
                    V_Text(x, 142, "wt", C_WHITE); x += 14;
                    V_Text(x, 142, V_Itoa(dbg_wt0, b), C_YELLOW); x += 36;
                    V_Text(x, 142, "ls", C_WHITE); x += 14;
                    V_Text(x, 142, V_Itoa((int)(dbg_laststart & 0x0FFFFFFF), b), C_ORANGE); x += 48;
                    V_Text(x, 142, V_Itoa((int)(dbg_laststart >> 28), b), C_ORANGE); x += 10;
                    V_Text(x, 142, "le", C_WHITE); x += 14;
                    V_Text(x, 142, V_Itoa((int)(dbg_lastend & 0x0FFFFFFF), b), C_ORANGE); x += 48;
                    V_Text(x, 142, V_Itoa((int)(dbg_lastend >> 28), b), C_ORANGE);
                }
            }
        }
#endif
        V_Flip();

        frame++;
        MARS_SYS_COMM2 = frame;
#ifdef RT_DEBUG
        { extern u16 ev_diag[40]; static u16 rot; static u16 live[40];
          MARS_SYS_COMM14 = live[rot];
          rot = (u16)((rot + 1) % 40);
          if (rot == 0) { int i; for (i = 0; i < 40; i++) live[i] = ev_diag[i]; } }
#else
        MARS_SYS_COMM14 = (u16)((G.map << 8) | (u8)state);
#endif
    }
    return 0;
}
