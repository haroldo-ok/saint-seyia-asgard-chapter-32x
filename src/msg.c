/*
 * Asgard Chapter 32X - message window, choices, RM2K escape codes, number
 * input. Text is Latin-1 (the game's Portuguese retains its accents).
 */
#include "rt.h"

#define MSG_LINES 4
#define MSG_COLS  60

u8 msg_active;
u8 msg_choice_active;
s8 msg_choice_result = -1;

static char lines[MSG_LINES][MSG_COLS + 1];
static u8   nlines;
static u16  reveal;
static u16  total_chars;
static u8   waiting_key;
static int  face_spr = -1;
static int  face_idx;
static u8   msg_pos = 2;

static const char *choices[4];
static char choice_buf[4][40];
static u8   nchoices;
static s8   choice_cancel;
static u8   choice_sel;

int MSG_Busy(void) { return msg_active || msg_choice_active; }

void MSG_SetFace(const char *name, int index)
{
    int i;
    face_spr = -1;
    face_idx = index & 15;
    if (!name || !name[0]) return;
    for (i = 0; i < NFACES; i++) {
        const char *a = face_tbl[i].name, *b = name;
        while (*a && *a == *b) { a++; b++; }
        if (*a == 0 && *b == 0) { face_spr = face_tbl[i].spr; return; }
    }
}

void MSG_SetPosition(int p) { msg_pos = (u8)p; }

/* expand \v[n] \n[n] \$ and strip the codes we do not honour */
static void expand(const char *src, char *dst, int max)
{
    int o = 0;
    while (*src && o < max - 1) {
        if (*src == '\\') {
            char c = src[1];
            if (c == 'v' || c == 'V' || c == 'n' || c == 'N' || c == 'c' || c == 'C' ||
                c == 's' || c == 'S') {
                int idx = 0;
                const char *p = src + 2;
                if (*p == '[') {
                    p++;
                    while (*p >= '0' && *p <= '9') idx = idx * 10 + (*p++ - '0');
                    if (*p == ']') p++;
                }
                src = p;
                if (c == 'v' || c == 'V') {
                    char buf[16];
                    char *q = V_Itoa(G.vars[idx & (NVARS - 1)], buf);
                    while (*q && o < max - 1) dst[o++] = *q++;
                } else if (c == 'n' || c == 'N') {
                    const char *q = (idx > 0 && idx < NACTORS) ? actor_db[idx].name : "";
                    if (idx == 0 && G.nparty) q = actor_db[G.party[0].id].name;
                    while (q && *q && o < max - 1) dst[o++] = *q++;
                }
                continue;
            }
            if (c == '$') {
                char buf[16];
                char *q = V_Itoa(G.gold, buf);
                src += 2;
                while (*q && o < max - 1) dst[o++] = *q++;
                continue;
            }
            if (c == '!' || c == '.' || c == '|' || c == '>' || c == '<' ||
                c == '^' || c == '_') { src += 2; continue; }
            if (c == '\\') { dst[o++] = '\\'; src += 2; continue; }
            src++;
            continue;
        }
        dst[o++] = *src++;
    }
    dst[o] = 0;
}

void MSG_AddLine(const char *text)
{
    if (nlines >= MSG_LINES) return;
    expand(text, lines[nlines], MSG_COLS + 1);
    nlines++;
}

void MSG_Begin(void)
{
    nlines = 0; reveal = 0; total_chars = 0; waiting_key = 0;
    msg_active = 1;
}

void MSG_Ready(void)
{
    int i;
    total_chars = 0;
    for (i = 0; i < nlines; i++) {
        const char *p = lines[i];
        while (*p++) total_chars++;
    }
    reveal = 0;
    waiting_key = 0;
    msg_active = 1;
}

void MSG_Show(const char *text)
{
    MSG_Begin();
    MSG_AddLine(text);
    MSG_Ready();
}

void MSG_Choices(const char *opts[], int n, int cancel)
{
    int i, j;
    if (n > 4) n = 4;
    for (i = 0; i < n; i++) {
        expand(opts[i], choice_buf[i], 40);
        choices[i] = choice_buf[i];
    }
    for (j = n; j < 4; j++) choices[j] = 0;
    nchoices = (u8)n;
    choice_cancel = (s8)cancel;
    choice_sel = 0;
    msg_choice_result = -1;
    msg_choice_active = 1;
    msg_active = 1;
    reveal = total_chars;
}

#ifdef RT_DEBUG
u16 msg_dbg_calls, msg_dbg_reveal, msg_dbg_total;
u16 msg_dbg_choice_seen, msg_dbg_hit_seen;
u16 dbg_choice_fire;    /* 0x8000|sel<<8|pad when the choice decision fires */
#endif

void MSG_Update(void)
{
    if (!msg_active) return;
#ifdef RT_DEBUG
    msg_dbg_calls++;
    msg_dbg_reveal = reveal;
    msg_dbg_total = total_chars;
    if (msg_choice_active) msg_dbg_choice_seen++;
    if (pad_hit) msg_dbg_hit_seen = pad_hit;
#endif

    if (reveal < total_chars) {
        reveal = (u16)(reveal + 2 * g_ticks);
        if (pad_now & (PAD_A | PAD_B | PAD_C | PAD_START))
            reveal = total_chars;
        if (reveal >= total_chars) reveal = total_chars;
        return;
    }

    if (msg_choice_active) {
        if (pad_hit & (PAD_UP | PAD_DOWN)) S_Play(SFX_CURSOR1);
        if (pad_hit & PAD_UP)   choice_sel = (u8)((choice_sel + nchoices - 1) % nchoices);
        if (pad_hit & PAD_DOWN) choice_sel = (u8)((choice_sel + 1) % nchoices);
        if (pad_hit & (PAD_A | PAD_C | PAD_START)) {
            S_Play(SFX_DECISION1);
#ifdef RT_DEBUG
            dbg_choice_fire = (u16)(0x8000 | ((u16)choice_sel << 8) | (pad_hit & 0xFF));
#endif
            msg_choice_result = (s8)choice_sel;
            msg_choice_active = 0;
            msg_active = 0;
            nlines = 0;
        } else if ((pad_hit & PAD_B) && choice_cancel > 0) {
#ifdef RT_DEBUG
            dbg_choice_fire = (u16)(0xC000 | ((u16)(choice_cancel - 1) << 8) | (pad_hit & 0xFF));
#endif
            msg_choice_result = (s8)(choice_cancel - 1);
            msg_choice_active = 0;
            msg_active = 0;
            nlines = 0;
        }
        return;
    }

    if (pad_hit & (PAD_A | PAD_B | PAD_C | PAD_START)) {
        S_Play(SFX_DECISION1);
        msg_active = 0;
        nlines = 0;
        face_spr = -1;
    }
}

void MSG_Draw(void)
{
    int wx = 4, wy, ww = SCR_W - 8, wh = 68;
    int tx, ty, i, shown = 0;

    if (!msg_active) return;
    wy = (msg_pos == 0) ? 4 : (msg_pos == 1) ? (SCR_H / 2 - wh / 2) : (SCR_H - wh - 4);

    V_Window(wx, wy, ww, wh);

    tx = wx + 8; ty = wy + 8;
    if (face_spr >= 0) {
        V_Sprite(face_spr, (face_idx & 3) * 48, ((face_idx >> 2) & 3) * 48,
                 48, 48, wx + 6, wy + 8);
        tx = wx + 60;
    }

    for (i = 0; i < nlines; i++) {
        char tmp[MSG_COLS + 1];
        int n = 0;
        const char *p = lines[i];
        while (*p) {
            if (shown >= reveal) break;
            tmp[n++] = *p++;
            shown++;
        }
        tmp[n] = 0;
        while (n > 0 && tx + V_TextWidth(tmp) > wx + ww - 6) tmp[--n] = 0;
        V_Text(tx, ty + i * 14, tmp, C_WHITE);
        while (*p) { p++; }
    }

    if (msg_choice_active) {
        int cy = wy + wh - 6 - nchoices * 14;
        for (i = 0; i < nchoices; i++) {
            V_Text(tx + 12, cy + i * 14, choices[i],
                   i == choice_sel ? C_YELLOW : C_WHITE);
            if (i == choice_sel)
                V_Text(tx, cy + i * 14, ">", C_YELLOW);
        }
    } else if (reveal >= total_chars) {
        static u8 blink;
        blink++;
        if ((blink >> 4) & 1)
            V_FillRect(wx + ww - 16, wy + wh - 12, 6, 4, C_YELLOW);
    }
}

/* ------------------------------------------------- input number ------- */
u8 numinput_active;
s32 ni_value;
static u8 ni_digits;
static u8 ni_place;         /* which digit is being edited (0 = most sign.) */
static u8 waits;

void MSG_NumInput(int digits)
{
    if (digits < 1) digits = 1;
    if (digits > 6) digits = 6;
    ni_digits = (u8)digits;
    ni_place = 0;
    ni_value = 0;
    waits = 0;
    numinput_active = 1;
}

void MSG_NumInputUpdate(void)
{
    int pos, dig;
    if (!numinput_active) return;
    if (pad_hit & PAD_UP)   { ni_value += 1; S_Play(SFX_CURSOR1); }
    if (pad_hit & PAD_DOWN) { ni_value -= 1; S_Play(SFX_CURSOR1); }
    if (pad_hit & PAD_LEFT)  { ni_place = (u8)((ni_place + ni_digits - 1) % ni_digits); S_Play(SFX_CURSOR1); }
    if (pad_hit & PAD_RIGHT) { ni_place = (u8)((ni_place + 1) % ni_digits); S_Play(SFX_CURSOR1); }
    /* clamp to the available digits */
    pos = 1;
    for (dig = 1; dig < ni_digits; dig++) pos *= 10;
    if (ni_value > pos * 10 - 1) ni_value = 0;
    if (ni_value < 0) ni_value = pos * 10 - 1;
    if (pad_hit & (PAD_A | PAD_C | PAD_START)) {
        S_Play(SFX_DECISION1);
        numinput_active = 0;
        if (++waits > 200) waits = 0;
    }
    if (pad_hit & PAD_B) {
        numinput_active = 0;
    }
}

void MSG_NumInputDraw(void)
{
    char buf[8];
    int i, x, y, w;
    if (!numinput_active) return;
    w = ni_digits * 14 + 24;
    x = SCR_W / 2 - w / 2;
    y = 8;
    if (msg_pos == 0) y = SCR_H - 8 - 30;
    V_Window(x, y, w, 30);
    for (i = 0; i < ni_digits; i++) {
        int div = 1, d, k;
        for (k = i + 1; k < ni_digits; k++) div *= 10;
        d = (ni_value / div) % 10;
        buf[0] = (char)('0' + d); buf[1] = 0;
        V_Text(x + 12 + i * 14, y + 9, buf, i == ni_place ? C_YELLOW : C_WHITE);
    }
    V_FillRect(x + 12 + ni_place * 14, y + 22, 8, 2, C_YELLOW);
}
