/*
 * Saint Seiya RPG - Asgard Chapter 32X - shared engine types.
 */
#ifndef RT_H
#define RT_H

#include <stdint.h>
#include "mars.h"
#include "assets_gen.h"

typedef uint8_t  u8;
typedef int8_t   s8;
typedef uint16_t u16;
typedef int16_t  s16;
typedef uint32_t u32;
typedef int32_t  s32;

#define SCR_W 320
#define SCR_H 224
#define TILE  16

/* ---- the converted asset bank (ROM) ---------------------------------- */
extern const u8 assets_bin[];
extern u8 bigpic[];   /* decoded LZ sheet slot (video.c) */
#define AST assets_bin

/* records inside the bank; the SH2 is big-endian so they map directly */
typedef struct {
    u16 w, h, nev, csid;
    u32 lo, up, pa, te, ev, pg;
    s16 pan_id; u8 pan_flags, pad;
    char name[12];
} map_rec_t;        /* 48 bytes */

typedef struct {
    u16 x, y;
    u16 first_page, npages;
} event_rec_t;      /* 8 bytes */

typedef struct {
    u32 code;
    s32 var_value;
    u16 spr;
    u16 sw_a, sw_b, var_id, item_id, actor_id;
    u8  cflags, cidx, dir, pattern, trigger, layer, move_type, move_speed,
        move_freq, anim_type, translucent, pad0;
    u8  pad1[4];
} page_rec_t;       /* 36 bytes */

/* troop battle-event page (32 bytes) */
typedef struct {
    u32 code;
    u16 cflags, sw_a_id, sw_b_id, var_id;
    s32 var_value;
    u16 turn_a, turn_b;
    u8  enemy_idx, ehp_min, ehp_max, pad0;
    u8  actor_id, ahp_min, ahp_max, pad1;
    u8  pad2[4];
} trooppg_rec_t;

/* command record: 6-byte header + s16 params + latin-1 string + forced NUL,
 * padded to 2 bytes (SH2 needs no more than u16 alignment).  The record size
 * is derived, not stored: 6 + 2*np + slen + 1(NUL) rounded up to even.  The
 * terminator (code 0xFFFF, slen 0) is exactly 6 bytes. */
typedef struct { u16 code; u8 indent, nparams; u16 slen; } cmd_hdr_t;
typedef struct { u32 off; u16 w, h; } sprite_rec_t;

#define CMD_PARAMS(c) ((const s16 *)((const u8 *)(c) + sizeof(cmd_hdr_t)))
#define CMD_STR(c)    ((const char *)((const u8 *)(c) + sizeof(cmd_hdr_t) + 2 * (c)->nparams))
#define CMD_SZ(c)     ((sizeof(cmd_hdr_t) + 2 * (c)->nparams + (c)->slen + 2) & ~1u)
#define CMD_NEXT(c)   ((const cmd_hdr_t *)((const u8 *)(c) + CMD_SZ(c)))

#define TILES_PTR   (AST + AST_OFF_TILES)
#define SPRPX_PTR   (AST + AST_OFF_SPRPX)
#define SPRDIR_PTR  ((const sprite_rec_t *)(AST + AST_OFF_SPRDIR))
#define CODE_PTR    (AST + AST_OFF_CODE)
#define MAPDIR_PTR  ((const u32 *)(AST + AST_OFF_MAPDIR))
#define TPDIR_PTR   (AST + AST_OFF_TPDIR)
#define TPAGES_PTR  (AST + AST_OFF_TPAGES)
#define ENCDIR_PTR  (AST + AST_OFF_ENCDIR)
#define ENCTAB_PTR  (AST + AST_OFF_ENCTAB)

/* ---- video ------------------------------------------------------------ */
extern u8 backbuf[SCR_W * SCR_H];

/* which SH2 is running this code: the slave stack starts at 0x06040000 and
 * never grows below 0x0603F000; the master stack tops at 0x0603F000.  Used
 * to pick per-CPU buffers (both CPUs render the same frame concurrently -
 * the dual-SH2 band split borrowed from Doom 32X Resurrection). */
static inline int V_Cpu(void)
{
    u32 sp;
    __asm__("mov r15,%0" : "=r"(sp));
    return sp >= 0x0603F000u ? 1 : 0;
}

void V_Init(void);
void V_LoadPalette(void);
void V_Flip(void);
void V_Clear(u8 color);
void V_FillRect(int x, int y, int w, int h, u8 color);
void V_SetBand(int cpu, int lo, int hi);    /* per-CPU backbuf row ownership */
void V_Tile(int x, int y, u16 tile, int transparent);
void V_Sprite(int sprid, int sx, int sy, int sw, int sh, int dx, int dy);
void V_SpriteOpaque(int sprid, int dx, int dy);
void V_BlitOpaque(int sprid, int dx, int dy);      /* opaque word-copy blit */
void V_BlitZoom2Opaque(int sprid, int dx, int dy); /* 200% nearest, opaque */
int  V_SpriteIsOpaque(int spr);
const u8 *V_SprRow(const sprite_rec_t *sr, int y);
void V_GetBand(int cpu, int *lo, int *hi);
void V_BlitRow(u8 *d, const u8 *s, int n);
void V_SpriteScaled(int sprid, int dx, int dy, int zoom);
void V_Text(int x, int y, const char *s, u8 color);
void V_TextShadow(int x, int y, const char *s, u8 color);
int  V_TextWidth(const char *s);
void V_Window(int x, int y, int w, int h);
void V_Num(int x, int y, s32 v, u8 color);
char *V_Itoa(s32 v, char *buf);
void V_Darken(void);

/* palette slots the UI uses (see tools/convert.py) */
#define C_BLACK   240
#define C_WHITE   241
#define C_WINDOW  242
#define C_WINDOW2 243
#define C_BORDER  244
#define C_YELLOW  245
#define C_RED     246
#define C_GREEN   247
#define C_CYAN    248
#define C_GREY    249
#define C_LGREY   250
#define C_ORANGE  251
#define C_PURPLE  252
#define C_SHADOW  253

/* screen composition effects written into CRAM before each flip */
void V_SetTint(int radd, int rs, int gs, int bs, int frames);   /* tint strength 0..100 per channel */
void V_TintStep(void);
void V_Flash(u8 power, u8 frames);
void V_SetShake(int amp, int frames);
extern s16 shake_x, shake_y;

/* ---- input ------------------------------------------------------------ */
extern u16 pad_now, pad_hit;
void I_Poll(void);

/* ---- pictures (RM2K3 Show/Move/ErasePicture) -------------------------- */
#define PIC_SLOTS 48
void PIC_Reset(void);
void PIC_Update(void);
void PIC_Show(int id, int spr, int x, int y, int zoom);
void PIC_Move(int id, int x, int y, int zoom, int dur_tenths);
void PIC_Erase(int id);
void PIC_Draw(void);            /* under the message window, above the map */
int  PIC_CoverTop(void);        /* topmost full-viewport opaque pic slot, 0=none */

/* ---- weather (RM2K3 WeatherEffects) ----------------------------------- */
#define WEATHER_NONE  0
#define WEATHER_RAIN  1
#define WEATHER_STORM 3
#define WEATHER_SNOW  2
void WTH_Set(int type, int strength);
void WTH_Draw(void);
extern u8 wea_type, wea_str;

/* ---- game state ------------------------------------------------------- */
#define MAX_PARTY 4
#define MAX_EVENTS 256
#define MAX_ITEMS  NITEMS

typedef struct {
    u8  id;
    u8  level;
    s32 exp;
    s16 hp, sp;
    u8  weapon, shield, armor, helmet, accessory;
    u8  defending;
    u8  dead;
} party_actor_t;

typedef struct {
    u8  active, erased;
    u8  page;
    u16 x, y;
    s8  ox, oy;
    u16 remain;
    s8  sdx, sdy;
    u8  dir, pattern, anim;
    u8  moving;
    u16 spr; u8 cidx, layer, trigger, move_type, move_speed, move_freq;
    u8  animate;
    u16 movetick;
    u32 code;
    u8  through;
} event_state_t;

typedef struct {
    u8  map;
    u8  pad0;
    u16 px, py;
    s8  pox, poy;
    u16 premain;
    s8  psdx, psdy;
    u8  pdir, ppat, pmoving;
    u8  pspeed;
    u8  panim;
    u8  hero_hidden;
    u16 hero_spr;               /* override sprite, 0 = default */
    u8  hero_cidx;
    u16 panim_count;
    s32 camx, camy;
    u8  switches[NSWITCHES];
    s32 vars[NVARS];
    s32 gold;
    u16 items[MAX_ITEMS];
    party_actor_t party[MAX_PARTY];
    u8  nparty;
    u8  menu_disabled, save_disabled;
    u16 steps;
} game_t;

extern game_t G;

/* map runtime */
extern const map_rec_t *cur_map;
extern const u8 *map_base;
extern event_state_t events[MAX_EVENTS];
extern int nevents;

void M_LoadMap(int map_index, int x, int y);
void M_RefreshEvents(void);
int  M_Terrain(int x, int y);
void M_SetTicks(int ticks);
extern int g_ticks;
void M_Render(void);
void M_Update(void);
int  M_Passable(int x, int y, int dir);
int  M_EventAt(int x, int y);

/* interpreter */
typedef struct {
    const cmd_hdr_t *pc;
    const cmd_hdr_t *base;   /* page start, for JumpToLabel scans */
    u8   active;
    u8   event;            /* event index, 0xFF = common/none */
    u8   waiting;
    u16  wait_frames;
    u8   choice_indent;
    s8   choice_result;
    u8   branch_indent;
    u8   battle_ctx;       /* running troop-page code inside battle */
} interp_t;

extern interp_t IP;
void EV_Start(int event_index, u32 code_off);
void EV_StartCommon(int common_index);
void EV_StartBattlePage(u32 code_off);
void EV_OnMapLoaded(void);
int  battle_cond(const cmd_hdr_t *c);
void EV_Update(void);
void EV_CheckAuto(void);
void EV_RouteUpdate(int ticks);
int  EV_RoutesActive(void);
void EV_ClearRoutes(void);
int  EV_Busy(void);
extern u8 req_title, req_gameover;
extern u16 last_sound;

/* message window */
extern u8  msg_active;
void MSG_Show(const char *text);
void MSG_Begin(void);
void MSG_AddLine(const char *text);
void MSG_Ready(void);
void MSG_SetPosition(int pos);
void MSG_Update(void);
void MSG_Draw(void);
void MSG_SetFace(const char *name, int index);
int  MSG_Busy(void);
void MSG_Choices(const char *opts[], int n, int cancel);
extern s8  msg_choice_result;
extern u8  msg_choice_active;

/* input number (RM2K3 InputNumber) */
void MSG_NumInput(int digits);
extern u8 numinput_active;
extern s32 ni_value;

/* battle */
int  BT_Start(int troop_id, int allow_escape, int first_strike);
void BT_Update(void);
void BT_Render(void);
extern u8 bt_active;
extern u8 bt_result;        /* 0 running, 1 victory, 2 escape, 3 defeat */
int  BT_EnemyHPFrac(int member1based);   /* 0..100 */
void BT_ChangeMonsterHP(int member, s32 delta, int can_kill);
void BT_ShowHidden(int member, int show);
int  BT_MonsterAlive(int member);
void BT_Terminate(int victory);

/* menu */
extern u8 menu_active;
void MENU_Open(void);
void MENU_Update(void);
void MENU_Render(void);

/* party helpers */
void P_Init(void);
void P_AddActor(int id);
void P_RemoveActor(int id);
int  P_Find(int id);
int  P_MaxHP(int slot);
int  P_MaxSP(int slot);
int  P_Atk(int slot);
int  P_Def(int slot);
int  P_Spi(int slot);
int  P_Agi(int slot);
void P_GainExp(int slot, int exp);
void P_FullHeal(void);
int  P_HasSkill(int slot, int skill);
int  P_SkillList(int slot, u16 *out, int max);
void P_LearnSkill(int slot, int skill);
void P_ForgetSkill(int slot, int skill);
void P_ClearSkills(void);

/* sound */
void S_Play(int idx);
void S_PlayName(const char *name);
int  S_Find(const char *name);
void S_PwmTick(int words);      /* slave-only: quota PWM service mid-render */

/* rng */
u32 R_Rand(void);
#define RND(n) ((int)(R_Rand() % (u32)(n)))

/* screen fade / tint */
extern u8 screen_erased;

#endif
