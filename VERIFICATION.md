# Verification report — Saint Seiya RPG: Asgard Chapter (Sega 32X)

Recorded 2026-08-27 from a clean `make clean && make -j2` (release, no
RT_DEBUG). Emulator: PicoDrive libretro core via `tests/harness` (headless,
scripted input, PPM capture, MD-RAM telemetry).

## Build & ROM

```
fixrom: 4194304 bytes, checksum 0xED95
ROM verify OK: 4,194,304 bytes, checksum ED95, .text 4,161,920, .bss end 0x6039d40
md5: 8210941b8b0d70b33935ed5243dbdc94  rom/asgard.32x
```

* ROM is exactly 4 MiB (the 32X's mapped-window cap), .text fits with ~32 KB
  headroom, bss ends at 0x6039d40 — safely below the SH-2 stacks (0x603C000).

## Automated suite — `python3 tests/run_tests.py`

```
PASS 10_boot: after_choice[178c,0.98lit], splash52[116c,1.00lit], title[6c,0.99lit]
PASS 20_flow: p0_field[80c,0.73lit], p1_down[46c,1.00lit], p2_left[46c,1.00lit], p3_menu[23c,0.99lit], p5_close[81c,0.76lit]
all 2 test(s) passed
```

* **10_boot**: text title card → new game → map 52 splash + intro choice →
  decision → **map 47** (asserted via the 68000-mirrored map word).
* **20_flow**: slideshow → intro VN → teleport → **map 2** (asserted), walk
  (frames differ), party menu opens/closes (frames differ), PCM audio active
  (peak 0.873), ≥4 advancing scenes (no interpreter wedge).

Checks: non-black/colour thresholds per frame; frame-delta between shots;
`map`/`scene` state words (COMM14 → MD RAM); PCM peak after boot.

## Coverage by area (this session, RT_DEBUG + release builds)

| Area | How verified | Result |
|---|---|---|
| Boot/title card | 10_boot, screenshots | SAINT SEIYA RPG / ASGARD CHAPTER / 32X CONVERSION |
| Map 52 splash + choice | 10_boot, shot t0 (artwork + "Ver/Skip Introdução") | resolves on A/C/START (`fire=0x8020`, `resolved=0x8000`) |
| Map 47 slideshow+menu | soak shots (Saint Seiya title art, "Começar o Jogo", Intro/Skip Movie) | renders, navigates, teleports |
| Map 43 intro VN | soak shots (snow, faces, PT-BR dialogue) | ~20 message boxes complete, shake+flash fire once |
| Map 1 → 2 redirect | soak endpoint | hero on village map, slots idle |
| Field walk + camera | 20_flow p0→p2 (px moved, frames differ) | OK |
| Party menu | 20_flow p3 (Seiya/Hyoga/Shun HP/MP, Item/Skill/Status/Close, "0 H$") | opens/navigates/closes |
| Battle | RT_DEBUG title warp B → troop 14 (Fenrir): intro page, "…appeared!", command menu, attack rounds, victory → return | OK (intro-page deadlock fixed first) |
| Audio | PCM capture peak 0.8733; cursor/decision SFX audible events counted | OK |
| Latin-1 text | shots (ç, ã, é, í render in PT-BR strings) | OK |

## The two freezes fixed this round

1. **Flash-screen command (11040) re-executing forever.** With the "wait"
   flag set it armed `wait_frames` and returned *without* advancing the pc;
   when the wait expired the same flash executed again. Soft-locked the map-43
   intro VN (loop parked on the first 11040). Fix: arm the wait and advance;
   the guard-loop gate already pauses before the next command. (Also the
   user-reported boot wedge: reproduced on a stale/mixed-ABI object build —
   `make clean` rebuilds whenever flags change; suite now guards the flow.)
2. **Battle event-page deadlock.** The interpreter's "battle active" gate
   blocked battle pages themselves (they run inside `BT_Update`), wedging at
   their first command. Fix: exempt `battle_ctx` slots from the gate.

## Performance (emulated vblanks per main-loop iteration, field on map 2)

| build | frames/iter |
|---|---|
| RT_DEBUG, session start | ~12.4 |
| release + tile-cache/tag + upper-alpha-word + Y-band + upper-merge | ~9.1 |
| + loop hoisting (row decode once/row, span computed once, bucket pass) | ~8.5 |
| + fast panoramas / opaque word blits / 2x lofi blit | ~4.0 |
| + dual-SH2 band rendering (map world + battle scene) | **~2.0** |

### Second-round optimization (this session's numbers)

Method: `iter` (COMM2 loop counter mirrored by the 68000) deltas between
`.state` snapshots on a scripted route; compile-time gates for attribution;
all release builds unless noted.

* Baseline (map 2 idle): **9.03 f/i**. PROF_NORENDER => 1.0 (render ≈ all).
* Gate matrix: lower 0.5, upper 0.35, sprites 0.5, M_Update 0.5, flip 0.5,
  weather ~0 — leaving ~6 vblanks unattributed.
* **PROF_NOPAN => 2.00**: the 16x16 looping "snow" panorama, wrapped ~280x
  per frame through the transparent byte-test path, cost ~6.5 vblanks (76%).

Fixes shipped (map.c, video.c, pic.c, battle.c, sound.c):

1. *Hoisting / strength reduction (explicit request)*: visible cell span
   computed once per frame (was per cell, both sweeps); layer rows decode
   once per row via `lay_row()` (was a function-call + cache-check per
   cell, ~700/frame); screen X walks `+= TILE`; `lay_pa` pre-indexed per
   row; `V_Tile` decides transparency/alignment once per tile and strides
   rows by pointer; the three 252-event scans + 15x252 Y-sort nest became
   one bucketing pass preserving draw order; `V_FillRect` widened to u32.
2. *Opaque paths*: `V_BlitOpaque` (full clip + band + `blit_row` u32/u16
   alignment splitter, LZ rows read straight from the decode slot) for
   panoramas/backdrops/game-over; small wrapping panoramas decode once into
   a per-CPU 32x32 cache; lofi opaque story stills use `V_BlitZoom2Opaque`
   (row expanded to a scratch line once, blit to two rows); panoramas are
   skipped entirely when the map fills the viewport under the engine's
   opaque lower layer (provably pixel-identical); the panorama is also
   band-split between the CPUs (LZ sheets stay master-only because of the
   single decode slot).
3. *Dual-SH2 (Doom 32X Resurrection idioms, src review)*: COMM job/ack
   protocol (d32xr `Mars_Secondary` polls `MARS_SYS_COMM4`, acks by
   clearing it; identical here on COMM0, which the 68k never touches);
   screen-half split (d32xr `Mars_R_BeginDrawSprites(sprscreenhalf)`) —
   slave renders rows [0,112), master [112,224); per-CPU buffers
   (`linebuf`, layer rows, 96/96 tile-cache slot partition, scratch lines,
   band clip from the stack pointer via `V_Cpu()`); cache-through
   (`0x26000000`) framebuffer source reads during the flip (analogue of
   d32xr clearing the cache at phase boundaries — no snooping on the SH2);
   the slave interleaves quota-based PWM FIFO service (`S_PwmTick`) inside
   its render loops the way d32xr interleaves its sound DMA service, so
   audio does not starve during the band. The battle scene (backdrop +
   enemies, then master-only UI) splits the same way, with an LZ guard
   falling back to single-CPU.
4. *Correctness proof*: `PROF_NOSLV` (single-CPU) vs dual builds on the
   same scripted route produce **0/71680 differing pixels** on idle/walk
   shots and 0/71680 on four battle shots.

Dual-SH2 safety rules enforced in code: the slave never writes game state,
never touches LZ sheets / text / window fillers (master-only phases); the
master never updates game state while a job is outstanding (it renders its
own band then waits with a 4M-iteration guard); job tags 0xAxxx (map) /
0xBxxx (battle) never alias the BOOT/VIDEO magic values.

One diagnostic note: scripted-flow screenshots can land on either of two
switch-gated village looks (skip-intro = dark cave tiles, watch-intro =
snow-covered). That is input-timing, not a renderer artifact; the
deterministic title-warp probe (`tests/probes/perf_warp.txt`) is used for
like-for-like comparisons.

## Telemetry stack (for future debugging)

* 68000 mirrors COMM14 (map<<8|state), COMM2 (loop counter) and its own
  vblank counter into MD work RAM; harness dumps them per shot (`.state`).
* RT_DEBUG: 40-word `ev_diag` (slots, flags, counters) rotated 1 word/loop
  into a 256-entry change ring; `tests/decode_ring.py` reconstructs tables.
* `tools/dump_code.py` walks the compiled event stream from assets.bin.

## Known gaps (shipped consciously)

Movies no-op · no BGM · 18/120 referenced SFX missing · pictures 160×120 lofi
doubled · SFX ≤0.46 s · Battle2 art unused (front-view battles) · battle
animations = flash+SFX · ~15 fps worst case (walking), ~20 fps battles,
~30 fps idle field · `EndBranch` falls through.

## Bugfix round — random encounters + picture striping (2026-08-27)

Two user-reported bugs, both diagnosed, fixed and emulator-verified.

### 1. Vertical dark stripes on full-screen images

Observation: period-4 destination pattern (3 lit columns, 1 dark) on every
200%-zoom opaque story still = every 2nd source pixel dark. Cause: the u32
word-expansion inside `V_BlitZoom2Opaque` (added in the performance round)
used `p & 0xFF00` for the *second* pixel's byte lane — on the 32X's
big-endian SH2 that mask still hits the FIRST pixel (the u16 low byte is
pixel two), so odd pixels collapsed to near-black in one of the two
destinations. Fixed expansion `(hi<<16)|(hi<<8)|(lo<<8)|lo` with
`hi = p & 0xFF00`, `lo = p & 0xFF`; bit-exact simulation verified against a
1..7 ramp, then the emulator (probe `tests/probes/stripes.txt`): the map47
slideshow still now renders with zero striped columns.

### 2. Random encounters (never implemented)

The LMT data existed all along: per-map `encounter_steps` + encounter lists,
plus RM2K3 type-2 AREA tree nodes (e.g. 18 area rects on map 2 *Asgard *,
3 on map 27, 4 on map 60) carrying troop tables for map sub-rectangles.
`tools/convert.py` now emits them as a record table parallel to the map
directory (`AST_OFF_ENCDIR`/`AST_OFF_ENCTAB`), adds encounter-only troops to
`used_troops` (36 of 51 troops in ROM now), and emits `terrain_rate[]`
(the .edb per-terrain encounter percentages 0-250).

Engine (`src/map.c`): at each completed hero tile-step (gated on
no battle/menu/event/message busy) the terrain `encounter_rate` accumulates;
`total/steps` ratio walks a sticky row through RPG_RT's progressive
probability table {20,40,60,100,140,160,180 → ×0.0625..×16, fixed-point
1/65536, values from EasyRPG's RPG_RT measurements}; on a hit the counter
resets and a troop is picked uniformly among the map's own list + every AREA
rect containing the hero (`l <= x < r`, `t <= y < b`). `BT_Start` runs the
stock battle machine (escape allowed); a `wild_enc` flag marks it so a wiped
party raises `req_gameover` (random encounters have no interpreter handlers).

Verification (release ROM, PicoDrive harness, scripted route through the
intro into free-roam Asgard): `tests/probes/enc5.txt` walks the southern
rects with periodic A taps — battles triggered twice on the route; shots
show intro ("... apareceu!"), command menu turns, monster hit-flash, HP
loss, and the return to the field afterwards. Both runs (debug + release)
reduced to `.state` map==2 throughout (telemetry sanity).

Regression: `tests/run_tests.py` (regenerated `scripts/10_boot.txt` /
`20_flow.txt`, checksum ROM BBB2): **PASS**. `tests/verify_rom.py` OK,
.bss end 0x603b200. Perf unchanged (encounter roll runs once per completed
tile-step; walk soak iters show no drift).
