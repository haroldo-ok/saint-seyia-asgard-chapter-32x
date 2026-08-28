# Saint Seiya RPG — Asgard Chapter (Sega 32X conversion)

A native **Sega 32X** cartridge port of the Brazilian RPG Maker 2003 fan game
*Saint Seiya RPG — Asgard Chapter* (Portuguese, Latin-1 text). The deliverable
is a real 4 MiB `.32x` ROM that runs on 32X hardware and emulators.

The original is a 555 MB download (mostly intro movies and music). The 32X has
no room for EasyRPG Player (a C++/SDL engine that wants a filesystem and a real
OS) and no room for those assets, so this port instead does what the console
needs: a **build-time converter** (`tools/convert.py`) turns the game's data
(`RPG_RT.ldb/.lmt`, the 73 map `.lmu` files, charsets, facesets, pictures,
chipset, SFX) into a flat, big-endian, read-in-place cartridge blob, and a
small **C engine for the two SH-2s plus the 68000** interprets the game's own
event scripts, tables and maps straight out of ROM.

The game logic is not reimplemented — the original event bytecode drives it.

```
  RPG Maker 2003 game folder             32X cartridge (4 MiB, 0x02000000)
  ├── RPG_RT.ldb  (database)        ─┐   ┌────────────────────────────────┐
  ├── RPG_RT.lmt  (map tree)         │   │ SH-2 engine (master+slave)     │
  ├── Map0001..0073.lmu              ├──▶│ cmd stream  (6-byte records)   │
  ├── CharSet/FaceSet/Picture/...    │   │ tiles / RLE sprites / LZ stills│
  ├── ChipSet, Panorama, Monster     │   │ PT-BR Latin-1 text, SFX 7.35kHz│
  └── Sound **** (102 wav files)    ─┘   └────────────────────────────────┘
```

CPUs: master SH-2 runs game logic and video; slave SH-2 mixes 2-voice 8-bit
PCM into the 32X PWM; the MD 68000 reads the pad every vblank, edge-latches
presses (so taps are never missed when the frame rate dips) and mirrors the
SH-2 telemetry words into MD work RAM for the test harness.

## Controls

D-pad walk / move cursors · **A / C / START** talk, decide, advance text ·
**B** cancel / field menu · during the title and choices: same decision keys.

## Game flow implemented

text title card → map 52 boot event (RPGツクール2003 splash + *"Ver
Introdução / Skip Introdução"* choice) → map 47 intro slideshow and title menu
(*Começar o Jogo*, Intro/Skip Movie, animated option frames) → map 43 intro
VN (snow, faces, ~20 dialogue boxes, screen shake/flash) → map 1 → map 2
(ice village: walking, NPCs, party menu) — battles with troop event pages,
command menus, skills, victory/defeat/escape handling. **Random encounters
work**: the LMT per-map `encounter_steps` + encounter lists and the type-2
AREA nodes (rectangles that override troop tables on parts of a map) are
converted into a table parallel to the map directory; each completed tile-step
accumulates the terrain `encounter_rate` and rolls RPG_RT's progressive
probability ramp (0.0625× → 16×/`steps`), then picks a troop uniformly among
the map list + all covering areas (EasyRPG-measured compatible behaviour).
Victory/escape return to the field; a wiped party goes to game over.

## Build

```
# 1) toolchain: sega 32XDK (sh-elf + m68k-elf gcc) at the path in Makefile
# 2) original game extracted somewhere (RPG_RT.ldb etc.)
python3 tools/convert.py "/path/to/Saint Seiya RPG - Asgard Chapter" data-xml obj src
make -j2
python3 tests/verify_rom.py rom/asgard.32x obj/asgard.elf
```

Extra `EXTRA_CFLAGS`: `-DRT_DEBUG` (on-screen debug overlay, COMM14-ev_diag
ring, title warps: A+Up/A+Down to maps 2/32, B = straight into the Fenrir
troop-14 battle), `-DPROF_NORENDER/-DPROF_NOFLIP/-DPROF_NOWEA` and
`-DPROF_NOSLV` (single-CPU render) for profiling.

## Performance

Measured loop speed on the village map (emulated vblanks per main-loop
iteration; 60 vblanks = 1 s, so lower is faster; ~6.7 fps at f/i 9):

| scene | before | after |
|---|---|---|
| field idle (map 2) | 9.03 f/i (~7 fps) | **2.00 f/i (~30 fps)** |
| field walking | ~9.2 f/i | **4.00 f/i (~15 fps)** |
| battle (Fenrir) | 5.00 f/i | **3.00 f/i (~20 fps)** |

How it got there (details in VERIFICATION.md):

1. **Bisect, not guesswork**: compile-time gates proved the tiles/sprites
   were NOT the bottleneck — the 320x240 "snow" panorama re-drawn through
   the transparent per-byte path cost ~6.5 of 8.5 vblanks (76%).
2. **Loop hoisting / strength reduction** (user ask): visible cell spans
   computed once per frame, layer rows decoded once per row (~700
   per-cell decode-check calls/frame removed), pointer-induction row
   copies (u32/u16 with alignment chosen once per tile), and the three
   252-event scans plus the 15x252 Y-sort nest collapsed into one
   bucketing pass.
3. **Dual-SH2 rendering, Doom 32X Resurrection style** (d32xr review):
   the slave SH2 (previously just the PWM mixer) now renders the top
   half of the frame while the master renders the bottom half, using
   d32xr's exact COMM-register job/ack protocol (`MARS_SYS_COMM4` cmd →
   clear-on-done; here on the 68k-untouched COMM0) and screen-half
   split (d32xr `Mars_R_BeginDrawSprites`). Per-CPU line/layer-row/tile-
   cache partitions make it race-free; battle scenes are split the same
   way; LZ sheets and text/window fillers stay on the master.
4. **Correctness proof**: dual-SH2 vs single-SH2 builds render
   pixel-identical frames (0/71680 differences on field, walking and
   battle shots), and cache-through (`0x26000000`) framebuffer reads
   avoid stale lines after the slave's writes (d32xr's cache-clearing
   phase discipline applied to a shared back buffer).

## Tests

`tests/harness` (C, dlopens PicoDrive libretro) boots the ROM headless, runs
`tests/scripts/*.txt` (vblank-counted input scripts), and dumps PPM frames +
telemetry. `tests/run_tests.py` asserts colours, frame deltas, game state
(map/scene words mirrored by the 68000) and audio PCM. `tools/dump_code.py`
disassembles the compiled event stream; `tests/decode_ring.py` decodes the
RT_DEBUG slot/phase ring.

## Budget — what the diet cost (3.73 MB assets in a 4 MiB ROM)

* event **cmd records shrunk to 6-byte headers** (u16 code, u8 indent,
  u8 nparams, u16 strlen) + forced NUL + 2-byte alignment;
* CharSets per-row RLE (966 KB), pictures re-rendered at 160×120 lofi and
  drawn 2× (512 KB), FaceSets LZ (213 KB), Monsters/Backdrops/Panorama packed;
* SFX resampled 22050 → **7350 Hz**, played 3× (102 SFX, 272 KB, ~0.46 s cap);
* tiles kept raw (100 KB / 402 tiles) with a 192-slot direct-mapped cache.

## Known gaps vs. the PC original (honest)

* **No movies** (370 MB of AVIs): `11560` is a no-op; the intro still plays as
  the game's picture/VN scenes around it.
* **No BGM**: music commands are skipped (silent); SFX play.
* A handful of recorded-voice SFX are missing (18 of 120 referenced).
* Pictures are lofi (160×120 doubled), SFX are capped at ~0.46 s each, Battle2
  side-view art is unused (front-view battle renderer instead), RM2K3
  battle animations render as flash+SFX.
* ~15 fps worst case (walking on tile-heavy maps), ~20 fps in battles,
  ~30 fps idling on open field (2.0-4.0 emulated vblanks/loop, release).
* `EndBranch` (code 10) falls through (matches every script use found so far).

## Credits

* Original game: *Saint Seiya RPG — Asgard Chapter* (fan game, author per the
  game archive; user-supplied, **not redistributed**).
* Engine architecture and MD-side scaffolding adapted from the MIT-licensed
  *Raintown Slickers 32X* port by haroldo-ok (see SOURCE_PROVENANCE.md).
* PicoDrive (libretro core) used for headless verification.
* sega 32XDK toolchain by viciious.
