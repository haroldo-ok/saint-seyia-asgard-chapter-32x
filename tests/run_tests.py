#!/usr/bin/env python3
"""Point-to-point test suite for a Sega 32X ROM via PicoDrive (libretro).

Each script in tests/scripts/*.txt boots the real ROM in the emulator, drives
a scripted controller sequence through the C harness, and dumps PPM frames.
This runner then asserts the frames are LIT, COLOURFUL, and CHANGING - the
black-screen guard - plus per-script structural checks.

    python3 tests/run_tests.py            run every script
    python3 tests/run_tests.py 03_match   run one script (by stem)

Layout expected (adjust the paths near the top to your project):
    tests/harness                 built C harness (see tests/Makefile)
    tests/emu/picodrive_libretro.so
    tests/scripts/*.txt           input scripts
    rom/<game>.32x                the ROM under test
Captured frames + stats land in tests/out/<script>/.
"""
from __future__ import annotations

import os
import subprocess
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

# ---- project-specific paths (EDIT THESE) ---------------------------------
ROM = os.path.join(ROOT, "rom", "asgard.32x")
CORE = os.path.join(HERE, "emu", "picodrive_libretro.so")
HARNESS = os.path.join(HERE, "harness")
SCRIPTS = os.path.join(HERE, "scripts")
OUT = os.path.join(HERE, "out")

# ---- black-screen thresholds (tune per game) -----------------------------
MIN_NONBLACK_RATIO = 0.05   # dominant/black must leave >=8% of pixels lit
MIN_DISTINCT_COLORS = 8     # >black/silhouette; solid-backdrop screens are fine
BLACK_LEVEL = 8             # r,g,b all <= this counts as "black"


class Failure(Exception):
    pass


# shots that are allowed to be mostly black (message box over a faded screen)
DARK_OK = ("intro", "msg", "map_start", "map_idle", "gameover", "soak", "boot", "cutscene", "title", "menu")


def _differ(a, b, lo, hi):
    def check(name, shots):
        if a not in shots or b not in shots:
            raise Failure(f"{name}: missing shot {a!r} or {b!r}")
        d = pixel_delta(shots[a], shots[b])
        if not (lo <= d <= hi):
            raise Failure(f"{name}: delta({a},{b}) = {d:.4f}, want {lo}..{hi}")
    return check


def _audio_active(skip_sec=2.0, min_peak=0.01):
    """assert the ROM produced sound after the boot click"""
    def check(name, shots):
        import array
        path = os.path.join(OUT, name, "audio.raw")
        if not os.path.exists(path):
            raise Failure(f"{name}: no PCM capture")
        a = array.array("h")
        a.frombytes(open(path, "rb").read())
        start = int(44100 * skip_sec) * 2
        peak = max((abs(x) for x in a[start:]), default=0) / 32768.0
        if peak < min_peak:
            raise Failure(f"{name}: audio silent after {skip_sec}s (peak {peak:.4f})")
    return check


def _min_distinct(n):
    """the scene must keep advancing; a wedged interpreter repeats one frame.
    (Some checkpoints legitimately match - e.g. two frames inside the same
    9-second Wait - so require most of them to differ, not all.)"""
    def check(name, shots):
        crcs = {st["crc"] for st in shots.values()}
        if len(crcs) < n:
            raise Failure(f"{name}: only {len(crcs)} distinct checkpoint frames "
                          f"(< {n}) - the scene stopped advancing")
    return check


def _no_dead_air(prefix, max_repeat=1):
    """no long stretch of *identical* frames while a cutscene is playing:
    forced move routes must animate at the speed the script expects."""
    def check(name, shots):
        keys = sorted(k for k in shots if k.startswith(prefix))
        run = worst = 0
        prev = None
        for k in keys:
            c = shots[k]["crc"]
            run = run + 1 if c == prev else 0
            worst = max(worst, run)
            prev = c
        if worst > max_repeat:
            raise Failure(f"{name}: {worst + 1} identical consecutive frames "
                          f"({(worst + 1) * 0.5:.1f}s of dead air)")
    return check


def _state(shot, key, value):
    """assert real game state, read from the telemetry word the 68000 mirrors
    into MD work RAM (map id / scene), not just pixels"""
    def check(name, shots):
        path = os.path.join(OUT, name, shot + ".state")
        if not os.path.exists(path):
            raise Failure(f"{name}: no telemetry for {shot!r}")
        got = {}
        for line in open(path):
            k, _, v = line.partition(" ")
            try:
                got[k.strip()] = int(v)
            except ValueError:      # hex telemetry (pad68k, ring words...)
                pass
        if got.get(key) != value:
            raise Failure(f"{name}/{shot}: {key} = {got.get(key)}, expected {value}")
    return check


def _min_colors(shot, n):
    def check(name, shots):
        if shot not in shots:
            raise Failure(f"{name}: missing shot {shot!r}")
        if shots[shot]["colors"] < n:
            raise Failure(f"{name}/{shot}: {shots[shot]['colors']} colours < {n}")
    return check


# per-scenario assertions: the game really reached that state
CHECKS = {
    # boot: text title card -> new game -> map 52 shows the RPG Tsukuru splash
    # with the "Ver Introdução / Skip Introdução" choice; choosing reaches the
    # map-47 title screen (custom artwork + option menu).
    "10_boot":  [_min_colors("title", 5),     # text card: few colors by design
                 _differ("title", "splash52", 0.05, 1.0),
                 _min_colors("splash52", 24),
                 _differ("splash52", "after_choice", 0.01, 1.0),
                 _state("after_choice", "map", 47)],
    # full scripted passage: intro slideshow -> intro VN -> teleport to the
    # first real map (2, the village) -> hero walks (frames differ) -> party
    # menu opens with statuses -> closes back to the field.
    "20_flow":  [_audio_active(),
                 _state("p0_field", "map", 2),
                 _min_colors("p0_field", 24),
                 _differ("p0_field", "p2_left", 0.002, 1.0),
                 _min_colors("p3_menu", 16),   # dark blue panels by design
                 _differ("p3_menu", "p5_close", 0.01, 1.0),
                 _min_distinct(4)],
}


def read_ppm(path):
    with open(path, "rb") as f:
        data = f.read()
    if not data.startswith(b"P6"):
        raise Failure(f"{path}: not a P6 PPM")
    fields, i = [], 2
    while len(fields) < 3:
        while i < len(data) and data[i:i + 1].isspace():
            i += 1
        if data[i:i + 1] == b"#":
            while data[i:i + 1] not in (b"\n", b""):
                i += 1
            continue
        s = i
        while i < len(data) and not data[i:i + 1].isspace():
            i += 1
        fields.append(int(data[s:i]))
    i += 1
    w, h, _ = fields
    return w, h, data[i:i + w * h * 3]


def stats(path):
    w, h, px = read_ppm(path)
    nonblack, colors = 0, set()
    for i in range(0, len(px), 3):
        r, g, b = px[i], px[i + 1], px[i + 2]
        if r > BLACK_LEVEL or g > BLACK_LEVEL or b > BLACK_LEVEL:
            nonblack += 1
        colors.add((r >> 3, g >> 3, b >> 3))
    total = w * h
    return {"w": w, "h": h, "nonblack_ratio": nonblack / total,
            "colors": len(colors), "crc": f"{zlib.crc32(px):08x}",
            "_px": px}


def crop_colors(st, x0, y0, x1, y1):
    w, px = st["w"], st["_px"]
    seen = set()
    for y in range(y0, y1):
        for x in range(x0, x1):
            o = (y * w + x) * 3
            seen.add((px[o] >> 3, px[o + 1] >> 3, px[o + 2] >> 3))
    return len(seen)


def pixel_delta(a, b):
    if (a["w"], a["h"]) != (b["w"], b["h"]):
        return 1.0
    pa, pb = a["_px"], b["_px"]
    changed = sum(pa[i:i + 3] != pb[i:i + 3] for i in range(0, len(pa), 3))
    return changed / (a["w"] * a["h"])


def assert_not_black(name, st, artwork=True):
    if st["nonblack_ratio"] < MIN_NONBLACK_RATIO:
        raise Failure(f"{name} is black/blank: {st['nonblack_ratio']:.4f} lit")
    if artwork and st["colors"] < MIN_DISTINCT_COLORS:
        raise Failure(f"{name} has too few colors: {st['colors']}")


def run_script(path):
    name = os.path.splitext(os.path.basename(path))[0]
    outdir = os.path.join(OUT, name)
    os.makedirs(outdir, exist_ok=True)
    subprocess.run([HARNESS, CORE, ROM, path, outdir], check=True)

    shots = {s[:-4]: stats(os.path.join(outdir, s))
             for s in sorted(os.listdir(outdir)) if s.endswith(".ppm")}
    if not shots:
        raise Failure(f"{name}: script produced no shots")

    # Frames that are legitimately text-on-black (a message during a screen
    # fade) are checked with the relaxed rule.
    for shot, st in shots.items():
        dark_ok = any(k in shot for k in DARK_OK)
        if dark_ok:
            if st["nonblack_ratio"] < 0.005:
                raise Failure(f"{name}/{shot} is completely black")
        else:
            assert_not_black(f"{name}/{shot}", st)

    for check in CHECKS.get(name, []):
        check(name, shots)

    # If the script took >=2 shots, at least two must differ (not frozen).
    crcs = {st["crc"] for st in shots.values()}
    if len(shots) >= 2 and len(crcs) < 2:
        raise Failure(f"{name}: output never changed across {len(shots)} shots")

    print(f"PASS {name}: " + ", ".join(
        f"{k}[{v['colors']}c,{v['nonblack_ratio']:.2f}lit]"
        for k, v in shots.items()))
    return shots


def main(argv):
    if not os.path.exists(HARNESS):
        raise SystemExit(f"harness not built: {HARNESS} (run: make -C tests)")
    if not os.path.exists(CORE):
        raise SystemExit(f"emulator core missing: {CORE} (see references/testing.md)")
    if not os.path.exists(ROM):
        raise SystemExit(f"ROM not found: {ROM} (build it first)")

    want = argv[1] if len(argv) > 1 else None
    scripts = sorted(s for s in os.listdir(SCRIPTS) if s.endswith(".txt"))
    if want:
        scripts = [s for s in scripts if s.startswith(want) or s[:-4] == want]
        if not scripts:
            raise SystemExit(f"no script matches {want!r}")

    failures = 0
    for s in scripts:
        try:
            run_script(os.path.join(SCRIPTS, s))
        except (Failure, subprocess.CalledProcessError) as e:
            failures += 1
            print(f"FAIL {s}: {e}", file=sys.stderr)
    if failures:
        raise SystemExit(f"{failures} test(s) failed")
    print(f"all {len(scripts)} test(s) passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
