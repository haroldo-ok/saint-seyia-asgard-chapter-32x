/*
 * Raintown Slickers 32X - sound.
 *
 * The master publishes "play sound effect N" in COMM4; the slave SH2 runs a
 * two-voice 8-bit PCM mixer straight into the 32X PWM FIFOs. Sample data is
 * read from cartridge ROM, so the mixer touches no SDRAM the master owns.
 */
#include "rt.h"

/* 23.01 MHz NTSC SH2 clock / 1045 = ~22 kHz PWM; samples ship at 7.35 kHz
   (22050/3) and are played three times, keeping the stepping exact while
   taking the ROM cost down to 2/3 of the original 11 kHz set. */
#define PWM_CYCLE_REG   1045
#define PWM_CENTER      522
#define PWM_REPS        3
#define BATCH           48

#define MAGIC_VIDEO     0x3332

static u8 sfx_seq;

void S_Play(int idx)
{
    if (idx < 0 || idx >= AST_NSFX) return;
    sfx_seq = (u8)((sfx_seq + 1) & 0x7F);
    MARS_SYS_COMM4 = (u16)(0x8000 | ((u16)sfx_seq << 8) | (u16)idx);
}

/* look a sound up by the name the event script uses */
int S_Find(const char *name)
{
    int i;
    if (!name || !name[0]) return -1;
    for (i = 0; i < AST_NSFX; i++) {
        const char *a = sfx_tbl[i].name, *b = name;
        while (*a && *a == *b) { a++; b++; }
        if (*a == 0 && *b == 0) return i;
    }
    return -1;
}

void S_PlayName(const char *name)
{
    int i = S_Find(name);
    if (i >= 0) S_Play(i);
}

/* ---------------------------------------------------------- slave SH2 */
typedef struct { const u8 *p; u32 len, pos; } voice_t;

static voice_t sv[2];

/* push up to `quota` PWM words, returning early when the FIFOs are full.
 * The mixer became a state machine so the slave can interleave sample
 * pushes with render work: while the master waits for the band, the slave
 * calls this from its tile/sprite loops (d32xr's slave interleaves the
 * sound-DMA service with render phases the same way). */
static u8 sv_reps_left;
static u16 sv_mix = PWM_CENTER;

static void pwm_quota(int quota)
{
    while (quota-- > 0) {
        int i;
        if ((MARS_PWM_LCH & MARS_PWM_FULL) ||
            (MARS_PWM_RCH & MARS_PWM_FULL))
            return;                         /* no room: retry next call */
        if (!sv_reps_left) {
            int mix = 0;
            for (i = 0; i < 2; i++) {
                if (sv[i].pos < sv[i].len)
                    mix += (int)sv[i].p[sv[i].pos] - 128;
                else
                    sv[i].len = 0;
            }
            /* 8-bit signed mix -> PWM duty around the centre */
            mix = PWM_CENTER + ((mix * PWM_CENTER) >> 8);
            if (mix < 1) mix = 1;
            if (mix > PWM_CYCLE_REG - 2) mix = PWM_CYCLE_REG - 2;
            sv_mix = (u16)mix;
            sv_reps_left = PWM_REPS;
            for (i = 0; i < 2; i++)
                if (sv[i].len) sv[i].pos++;
        }
        MARS_PWM_LCH = sv_mix;
        MARS_PWM_RCH = sv_mix;
        sv_reps_left--;
    }
}

/* called from the slave's render loops (video.c/map.c) - never on master */
void S_PwmTick(int words)
{
    pwm_quota(words);
}

#define RENDER_JOB(v) (((v) & 0xE000) == 0xA000)

void slave_main(void)
{
    const u32 *dir;
    u8 last_seq;
    int i;

    for (i = 0; i < 2; i++) { sv[i].p = 0; sv[i].len = 0; sv[i].pos = 0; }

    /* wait for the master to bring video up so PWM init cannot race boot */
    while (MARS_SYS_COMM0 != MAGIC_VIDEO)
        ;

    dir = (const u32 *)(AST + AST_OFF_SFXDIR);
    last_seq = (u8)((MARS_SYS_COMM4 >> 8) & 0x7F);

    MARS_PWM_CYCLE = PWM_CYCLE_REG;
    MARS_PWM_CTRL  = 0x0005;                  /* both channels, normal */

    for (;;) {
        u16 c = MARS_SYS_COMM4;
        u16 job;

        MARS_SYS_COMM6 = (u16)(MARS_SYS_COMM6 + 1);   /* slave heartbeat */

        if (c & 0x8000) {
            u8 seq = (u8)((c >> 8) & 0x7F);
            u8 idx = (u8)(c & 0xFF);
            if (seq != last_seq && idx < AST_NSFX) {
                int slot = (sv[0].len == 0) ? 0 : ((sv[1].len == 0) ? 1 : 0);
                last_seq = seq;
                sv[slot].p = AST + AST_OFF_SFX + dir[idx * 2];
                sv[slot].len = dir[idx * 2 + 1];
                sv[slot].pos = 0;
            }
        }

        /* master->slave render job over COMM0 (d32xr's COMM4 protocol with
         * the roles moved to a register the 68k never touches): nonzero
         * 0xAxxx/0xBxxx = "render your band"; the slave acks by clearing
         * COMM0 */
        job = MARS_SYS_COMM0;
        if (RENDER_JOB(job)) {
            extern void M_RenderSlaveBand(void);
            extern void BT_RenderSlaveScene(void);
            V_SetBand(1, 0, 112);
            if ((job & 0xF000) == 0xA000)
                M_RenderSlaveBand();
            else
                BT_RenderSlaveScene();
            MARS_SYS_COMM0 = 0;             /* done ack */
        } else {
            pwm_quota(BATCH);
        }
    }
}
