#!/usr/bin/env python3
"""Decode the RT_DEBUG COMM14 ring from a harness .state file.

The SH2 rotates one word of ev_diag[32] per frame; the 68k mirrors every
*changed* word into a 64-entry ring in MD work RAM.  Given one shot's ring,
rebuild the most recent full table: find the newest run
0xA000,0xA001,0xA002,0xA003 and take the 32 words from there (wrapping).

    python3 tests/decode_ring.py tests/out/<run>/<shot>.state
"""
import sys, re

def load(path):
    kv = {}
    for line in open(path):
        k, _, v = line.partition(' ')
        kv[k.strip()] = v.strip()
    ridx = int(kv.get('ridx', '0'))
    ring = [int(kv.get(f'r{i:02d}', '0'), 16) for i in range(256)]
    return ridx, ring

def decode(path):
    ridx, ring = load(path)
    kv = {}
    for line in open(path):
        k, _, v = line.partition(' ')
        kv[k.strip()] = v.strip()
    frames = int(kv.get('frames', '0'))
    pad68k = kv.get('pad68k', '??')
    # stream ordered oldest -> newest (dedup changed words)
    stream = [ring[(ridx + i) & 255] for i in range(256)]
    tags = [i for i, w in enumerate(stream) if (w & 0xFFF0) == 0xA000]
    # v2: 40-word tables; tags at 0,6,12,18 and sentinel 0x8000 at [25]
    cands = []
    for t in tags:
        if stream[t] != 0xA000:
            continue
        if all(t + 6*k < 256 and stream[t + 6*k] == 0xA000 + k for k in range(4)) and t + 40 <= 256:
            cands.append(t)
    good = [t for t in cands if stream[t + 25] & 0x8000]
    best = good[-1] if good else (cands[-1] if cands else None)
    if best is not None and not good:
        print(f'  (warn: sentinel mismatch - unaligned or pre-atomic build)')
    if best is None:
        print(f'{path}: no complete slot table in ring '
              f'(tags at {[(i, hex(stream[i])) for i in tags[-8:]]})')
        return
    tab = stream[best:best + 40]
    print(f'== {path}  (ridx={ridx} frames={frames} pad68k={pad68k})')
    for k in range(4):
        w = tab[6*k:6*k+6]
        flags, bind, hi, lo, code = w[1], w[2], w[3], w[4], w[5]
        off = (hi << 16) | lo
        st = ('ACT ' if flags & 0x8000 else '    ')
        st += ('CHOICE ' if flags & 0x4000 else '       ')
        st += ('KEYW ' if flags & 0x2000 else '     ')
        st += ('BTL ' if flags & 0x1000 else '    ')
        wt = flags & 0x0FFF
        bindtxt = 'FREE' if bind == 0xFFFF else (f'common{bind & 0x7fff}' if bind & 0x8000 else f'ev{bind}')
        codetxt = 'TERM' if code == 0xFFFF else str(code)
        print(f'  slot{k}: {st} wf={wt:<4} bind={bindtxt:<8} ip=+{off if off < 0xFFFFFF00 else -1} code={codetxt}')
    mu = tab[24]
    fpi = (frames / mu) if mu else 0
    print(f'  mu={mu} evu={tab[25] & 0x7fff} map={tab[26] & 0x3fff} st={tab[26] >> 14} '
          f'sw73-76={tab[28] & 15:04b} bt={bool(tab[28] & 0x10)} menu={bool(tab[28] & 0x20)} '
          f'pad_seen={tab[27]:#06x}  (~{fpi:.1f} frames/iter)')
    print(f'  msg_active={tab[29] & 1} choice_active={tab[29] & 2} choice_result={(tab[29] >> 8) - 1}'
          f' reveal={tab[31] & 0xff} total={tab[31] >> 8} msgcalls={tab[30]} msgbranch={tab[34]}')
    fire, res = tab[32], tab[33]
    print(f'  choice: seen={bool(tab[28] & 0x40)} fire={fire:#06x} resolved={res:#06x} '
          f'prune_pc={bool(tab[28] & 0x80)} prune_why={tab[28] >> 8:#04x}')
    tr, tg, tb = (tab[37] >> 11) & 31, (tab[37] >> 6) & 31, (tab[37] >> 1) & 31
    print(f'  phases: tilemiss={tab[35]} tint(flash={(tab[36] >> 11) & 31}'
          f' r={tr * 8} g={tg * 8} b={tb * 8} moving={tab[37] & 1})'
          f' auto={tab[38]} vblank={tab[39]}')

def timeline(path, lastn=24):
    """print the distinct slot-block stream (recent execution history)"""
    ridx, ring = load(path)
    stream = [ring[(ridx + i) & 255] for i in range(256)]
    print(f'-- timeline {path} (ridx={ridx})')
    prev = None
    shown = 0
    for i in range(256 - 6):
        w = stream[i]
        if (w & 0xFFF0) != 0xA000:
            continue
        k = w & 15
        flags, bind, hi, lo, code = stream[i+1], stream[i+2], stream[i+3], stream[i+4], stream[i+5]
        off = (hi << 16) | lo
        key = (k, flags, bind, off, code)
        if key == prev:
            continue
        prev = key
        if shown >= lastn:
            continue
        shown += 1
        st = ('ACT' if flags & 0x8000 else '   ') + (' CHOICE' if flags & 0x4000 else '')
        bindtxt = 'FREE' if bind == 0xFFFF else (f'cmn{bind & 0x7fff}' if bind & 0x8000 else f'ev{bind}')
        codetxt = 'TERM' if code == 0xFFFF else str(code)
        print(f'  [{i:02d}] slot{k} {st:<11} bind={bindtxt:<6} ip=+{off if off < 0xFFFFFF00 else -1:<7} code={codetxt} wf={flags & 0xFFF}')

if __name__ == '__main__':
    tl = '--timeline' in sys.argv
    for p in [a for a in sys.argv[1:] if not a.startswith('--')]:
        decode(p)
        if tl:
            timeline(p)
