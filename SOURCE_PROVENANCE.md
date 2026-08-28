# Source provenance

| Component | Origin | Revision / note |
|---|---|---|
| Game data (maps, database, art, SFX, text) | *Saint Seiya RPG — Asgard Chapter* (RPG Maker 2003 fan game, PT-BR) | User-supplied MediaFire archive `Saint Seiya RPG - Asgard Chapter.zip` (555 MB). Converted at build time by `tools/convert.py`; **not redistributed in this repo.** |
| 32X engine architecture, MD 68000 scaffolding, build system, test harness approach | *Raintown Slickers 32X* by haroldo-ok | MIT license; adapted for this game (RM2K3 dialect, different data, different bugs). |
| RPG Maker 2003 format knowledge | EasyRPG Player sources (5 files mirrored under `references/easyrpg/`), cppptp/obake LCF docs | Reference only; no runtime code. |
| Emulator for verification | PicoDrive (libretro core build) | `tests/emu/picodrive_libretro.so`, used headless by `tests/harness`. PicoDrive is non-commercial-use licensed; used locally for tests only, not distributed with the ROM. |
| Toolchain | viciious sega 32XDK 2022-04-18 (sh-elf, m68k-elf gcc 12.1) | External; expected at `$(HOME)/toolchains/opt/toolchains/sega`. |
| Workflow skill | haroldo-ok *sega-32x-skill-for-claude* (v1 + v2) | Methodology: milestone harness tests, verify_rom, "definition of done". |
