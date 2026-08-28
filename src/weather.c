/*
 * Asgard Chapter 32X - RM2K3 weather effects (as seen through a 32X lens).
 *
 * Snow is the Asgard signature. Particles run on the master SH-2 inside the
 * back buffer: fixed-point drift plus a sideways sway. Rain/storm are thin
 * slanted streaks.
 *
 * RM2K3 WeatherEffects params: type 0=none 1=rain 2=snow 3=storm,
 * power 1=weak 2=medium 3=strong.
 */
#include "rt.h"

u8 wea_type, wea_str;

#define MAX_PART 96

typedef struct { s16 x, y, vx, vy; s8 ph; } flake_t;
static flake_t fl[MAX_PART];
static u8   wth_init;

void WTH_Set(int type, int strength)
{
    wea_type = (u8)type;
    wea_str = (u8)strength;
    if (type == WEATHER_NONE) wea_str = 0;
}

static void spawn(int i, int random_y)
{
    flake_t *f = &fl[i];
    f->x = (s16)RND(SCR_W * 16);
    f->y = (s16)(random_y ? RND(SCR_H * 16) : -RND(32));
    if (wea_type == WEATHER_SNOW) {
        f->vx = (s16)(RND(32) - 16);
        f->vy = (s16)(16 + RND(24 + wea_str * 8));
        f->ph = (s8)RND(64);
    } else {
        f->vx = -18;
        f->vy = (s16)(96 + wea_str * 32);
        f->ph = 0;
    }
}

void WTH_Draw(void)
{
#ifdef PROF_NOWEA
    return;
#endif
    int i, n;
    if (!wea_type || !wea_str) { wth_init = 0; return; }
    n = 24 + wea_str * 24;
    if (n > MAX_PART) n = MAX_PART;
    if (!wth_init) {
        wth_init = 1;
        for (i = 0; i < MAX_PART; i++) spawn(i, 1);
    }
    for (i = 0; i < n; i++) {
        flake_t *f = &fl[i];
        int px, py, k;
        int t = g_ticks ? g_ticks : 1;
        f->x = (s16)(f->x + f->vx * t * 2);
        f->y = (s16)(f->y + f->vy * t * 2);
        f->ph = (s8)(f->ph + t);
        if (wea_type == WEATHER_SNOW)
            f->x = (s16)(f->x + (f->ph & 8 ? 2 : -2));
        px = f->x >> 4; py = f->y >> 4;
        if (py >= SCR_H || px < 0 || px >= SCR_W) { spawn(i, 0); continue; }
        if (wea_type == WEATHER_SNOW) {
            u8 *d = backbuf + py * SCR_W + px;
            d[0] = C_WHITE;
            if (px + 1 < SCR_W) d[1] = C_LGREY;
            if (py + 1 < SCR_H) {
                d[SCR_W] = C_LGREY;
                if (px + 1 < SCR_W) d[SCR_W + 1] = C_WHITE;
            }
        } else {
            for (k = 0; k < 4; k++) {
                u8 *d;
                if (py + k >= SCR_H) break;
                d = backbuf + (py + k) * SCR_W + px - k / 2;
                *d = (k & 1) ? C_CYAN : C_LGREY;
            }
        }
    }
}
