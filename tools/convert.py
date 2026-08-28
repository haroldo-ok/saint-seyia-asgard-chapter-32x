#!/usr/bin/env python3
"""
Saint Seiya RPG - Asgard Chapter (RPG Maker 2003) -> Sega 32X asset converter.

Derived from the Raintown Slickers 32X converter (haroldo-ok), retargeted at a
much larger RM2K3 game: wide switch/variable ids, troop battle pages, pictures,
parallax panoramas, weather, Latin-1 text (Portuguese), and RLE-packed sprites
so 100+ large images fit a 4 MiB cartridge window.

usage: convert.py <game_dir> <xml_dir> <out_obj_dir> <out_src_dir>
"""
import os, sys, struct, glob, math, re
import xml.etree.ElementTree as ET
from PIL import Image, ImageFont, ImageDraw

GAME, XML, OBJ, SRC = sys.argv[1:5]

TILE = 16
SCREEN_W, SCREEN_H = 320, 224

# ----------------------------------------------------------------- helpers
def be16(v): return struct.pack('>H', v & 0xFFFF)
def be32(v): return struct.pack('>I', v & 0xFFFFFFFF)
def s16(v):  return struct.pack('>h', max(-32768, min(32767, v)))
def s32(v):  return struct.pack('>i', max(-2**31, min(2**31 - 1, v)))

def txt(node, tag, default=''):
    if node is None: return default
    v = node.findtext(tag)
    return default if v is None else v

def num(node, tag, default=0):
    v = txt(node, tag, None)
    if v is None or v.strip() == '': return default
    try: return int(v.strip())
    except ValueError: return default

def flag(node, tag):
    return 1 if txt(node, tag, 'F').strip() == 'T' else 0

def ints(node, tag):
    v = txt(node, tag, '')
    return [int(x) for x in v.split()] if v.strip() else []

def latin1(s):
    """UTF-8 XML text -> Latin-1 bytes for the ROM text (keeps Portuguese)."""
    if s is None: return b''
    rep = {'\u2018': "'", '\u2019': "'", '\u201c': '"', '\u201d': '"',
           '\u2013': '-', '\u2014': '-', '\u2026': '...', '\u00a0': ' ',
           '\u2022': '*', '\u00b0': 'deg'}
    out = []
    for ch in s:
        if ch in '\r\n': continue
        out.append(rep.get(ch, ch))
    return ''.join(out).encode('latin-1', 'replace')

# ------------------------------------------------------------ image loading
class Img:
    def __init__(self, path, transparent):
        im = Image.open(path)
        self.w, self.h = im.size
        if im.mode != 'P':
            im = im.convert('RGB').quantize(colors=256)
        pal = im.getpalette() or []
        pal += [0] * (768 - len(pal))
        self.pal = [tuple(pal[i * 3:i * 3 + 3]) for i in range(256)]
        self.idx = bytearray(im.tobytes())
        self.trans = transparent

def rm_escape(name):
    """RPG Maker 2009 escapes non-ASCII filename chars as #U00xx."""
    out = []
    for ch in name:
        if ord(ch) > 127:
            out.append('#U%04x' % ord(ch))
        else:
            out.append(ch)
    return ''.join(out)

def find_asset(folder, name, exts=('.png', '.bmp', '.PNG', '.BMP')):
    for cand in (name, rm_escape(name)):
        for ext in exts:
            path = os.path.join(GAME, folder, cand + ext)
            if os.path.exists(path): return path
    base = name.lower()
    base2 = rm_escape(name).lower()
    for cand in glob.glob(os.path.join(GAME, folder, '*')):
        stem = os.path.splitext(os.path.basename(cand))[0].lower()
        if stem == base or stem == base2:
            return cand
    return None

IMG_CACHE = {}
def load(folder, name, transparent=True):
    if not name: return None
    key = (folder, name.lower())
    if key in IMG_CACHE: return IMG_CACHE[key]
    path = find_asset(folder, name)
    if not path:
        print('  !! missing %s/%s' % (folder, name)); IMG_CACHE[key] = None; return None
    img = Img(path, transparent)
    IMG_CACHE[key] = img
    return img

# ------------------------------------------------------------------- data
print('* reading database')
DB   = ET.parse(os.path.join(XML, 'RPG_RT.edb')).getroot().find('Database')
MT   = ET.parse(os.path.join(XML, 'RPG_RT.emt')).getroot()
MAPS = sorted(glob.glob(os.path.join(XML, 'Map*.emu')))

chipsets = {int(c.get('id')): c for c in DB.find('chipsets')}
actors   = {int(c.get('id')): c for c in DB.find('actors')}
items    = {int(c.get('id')): c for c in DB.find('items')}
skills   = {int(c.get('id')): c for c in DB.find('skills')}
enemies  = {int(c.get('id')): c for c in DB.find('enemies')}
troops   = {int(c.get('id')): c for c in DB.find('troops')}
terrains = {int(c.get('id')): c for c in DB.find('terrains')}
commons  = {int(c.get('id')): c for c in DB.find('commonevents')}
system   = DB.find('system')[0] if len(DB.find('system')) else None
terms    = DB.find('terms')[0] if len(DB.find('terms')) else None
switches_e = list(DB.find('switches'))
vars_e     = list(DB.find('variables'))
NSW_MAX = max(300, len(switches_e))
NVAR_MAX = max(4096 if len(vars_e) > 4096 else 1024, 1 << (len(vars_e) - 1).bit_length())
print('  switches %d vars %d -> NSD=%d NVAR=%d' % (len(switches_e), len(vars_e), NSW_MAX, NVAR_MAX))

mapinfo = {}
for mi in MT.iter('MapInfo'):
    mapinfo[int(mi.get('id'))] = mi

# ---- random encounters (RM2K3): per-map troop lists + steps, and the
# type-2 AREA nodes in the map tree that override rectangles of parent maps
enc_own   = {}      # mid        -> [troop ids]
enc_steps = {}      # mid        -> encounter_steps
enc_areas = {}      # parent mid -> [(l, t, r, b, [troop ids])]  (r/b exclusive)
for mi in MT.iter('MapInfo'):
    imid = int(mi.get('id'))
    trs = [int(e.findtext('troop_id') or 0) for e in mi.iter('Encounter')]
    stp = int(mi.findtext('encounter_steps') or 0)
    if int(mi.findtext('type') or 0) == 2:
        rc = mi.find('area_rect/Rect')
        if rc is not None and trs:
            pmid = int(mi.findtext('parent_map') or 0)
            enc_areas.setdefault(pmid, []).append(
                (int(rc.findtext('l') or 0), int(rc.findtext('t') or 0),
                 int(rc.findtext('r') or 0), int(rc.findtext('b') or 0), trs))
    else:
        enc_own[imid] = trs
        enc_steps[imid] = stp

map_ids = []
for f in MAPS:
    mid = int(os.path.basename(f)[3:7])
    map_ids.append((mid, f))
map_ids.sort()

map_roots = {}
for mid, f in map_ids:
    map_roots[mid] = ET.parse(f).getroot().find('Map')

def each_command():
    for mid, r in map_roots.items():
        for c in r.iter('EventCommand'): yield c
    for ce in commons.values():
        for c in ce.iter('EventCommand'): yield c
    for t in troops.values():
        for c in t.iter('EventCommand'): yield c

# ------------------------------------------------------- usage collection
print('* collecting graphics (RM2K3)')
used_chipsets, used_charsets, used_faces = {}, set(), set()
used_backdrops, used_monsters = set(), set()
used_pictures = {}          # name -> True (referenced by ShowPicture)
used_pans = set()
used_troops = set()
movie_names = set()
bgm_names = set()

for mid, r in map_roots.items():
    cs = num(r, 'chipset_id')
    if cs in chipsets:
        used_chipsets[cs] = txt(chipsets[cs], 'chipset_name')
    if flag(r, 'parallax_flag') and txt(r, 'parallax_name'):
        used_pans.add(txt(r, 'parallax_name'))
    for p in r.iter('EventPage'):
        n = txt(p, 'character_name')
        if n: used_charsets.add(n)

for a in actors.values():
    if txt(a, 'character_name'): used_charsets.add(txt(a, 'character_name'))
    if txt(a, 'face_name'):      used_faces.add(txt(a, 'face_name'))

for c in each_command():
    code = num(c, 'code')
    if code == 10130 and txt(c, 'string'): used_faces.add(txt(c, 'string'))
    elif code == 10640 and txt(c, 'string'): used_faces.add(txt(c, 'string'))
    elif code == 10630 and txt(c, 'string'): used_charsets.add(txt(c, 'string'))
    elif code == 10710:
        p = ints(c, 'parameters')
        if len(p) > 1 and p[0] == 0: used_troops.add(p[1])
        elif len(p) > 1:
            for t in troops: used_troops.add(t)     # variable troop id -> take all
    elif code == 11110 and txt(c, 'string'): used_pictures[txt(c, 'string')] = True
    elif code == 11510 and txt(c, 'string'): bgm_names.add(txt(c, 'string'))
    elif code == 11560 and txt(c, 'string'): movie_names.add(txt(c, 'string'))

# battles can also summon troop pages without an encounter; keep every troop
# that has scripted pages (boss cinema fights) plus all encountered ones
for tid, t in troops.items():
    if list(t.iter('TroopPage')) and [c for pg in t.iter('TroopPage') for c in pg.iter('EventCommand')]:
        used_troops.add(tid)

# random-encounter troops appear via walking (map/area encounter lists)
for trs in enc_own.values():
    for t in trs:
        if t in troops: used_troops.add(t)
for alst in enc_areas.values():
    for a in alst:
        for t in a[4]:
            if t in troops: used_troops.add(t)

for t in used_troops:
    if t in troops:
        for m in troops[t].iter('TroopMember'):
            e = enemies.get(num(m, 'enemy_id'))
            if e is not None and txt(e, 'battler_name'):
                used_monsters.add(txt(e, 'battler_name'))

for cs in used_chipsets:
    for tid in set(ints(chipsets.get(cs), 'terrain_data')) if cs in chipsets else []:
        tg = terrains.get(tid)
        if tg is not None and txt(tg, 'background_name'):
            used_backdrops.add(txt(tg, 'background_name'))

title_name    = txt(system, 'title_name') if system is not None else ''
gameover_name = txt(system, 'gameover_name') if system is not None else ''
system_name   = txt(system, 'system_name') if system is not None else ''

print('  chipsets %s' % sorted(used_chipsets.values()))
print('  charsets %d  faces %d  monsters %d  backdrops %d  pictures %d  panoramas %d'
      % (len(used_charsets), len(used_faces), len(used_monsters),
         len(used_backdrops), len(used_pictures), len(used_pans)))
print('  troops used: %d of %d   movies skipped: %d   bgm skipped: %d'
      % (len(used_troops), len(troops), len(movie_names), len(bgm_names)))
print('  title=%s gameover=%s system=%s' % (title_name, gameover_name, system_name))

# ---- palette -------------------------------------------------------------
from collections import Counter
hist = Counter()

def account(img):
    if img is None: return
    used = Counter(img.idx)
    for i, n in used.items():
        if img.trans and i == 0: continue
        r, g, b = img.pal[i]
        hist[(r >> 3, g >> 3, b >> 3)] += n

graphics = []
for n in sorted(used_chipsets.values()):  graphics.append(load('ChipSet', n))
for n in sorted(used_charsets):           graphics.append(load('CharSet', n))
for n in sorted(used_faces):              graphics.append(load('FaceSet', n))
for n in sorted(used_monsters):           graphics.append(load('Monster', n))
for n in sorted(used_backdrops):          graphics.append(load('Backdrop', n, transparent=False))
for n in sorted(used_pictures):           graphics.append(load('Picture', n, transparent=True))
for n in sorted(used_pans):               graphics.append(load('Panorama', n, transparent=False))
title_img    = load('Title', title_name, transparent=False)
gameover_img = load('GameOver', gameover_name, transparent=False)
system_img   = load('System', system_name)
for g in graphics + [title_img, gameover_img, system_img]: account(g)
print('  %d distinct RGB555 colours' % len(hist))

def median_cut(hist, n):
    boxes = [list(hist.items())]
    while len(boxes) < n:
        best, bi = -1, -1
        for i, box in enumerate(boxes):
            if len(box) < 2: continue
            w = sum(c for _, c in box)
            ext = 0
            for ch in range(3):
                vs = [k[ch] for k, _ in box]
                ext = max(ext, max(vs) - min(vs))
            score = ext * math.log(w + 1)
            if score > best: best, bi = score, i
        if bi < 0: break
        box = boxes.pop(bi)
        ch = max(range(3), key=lambda c: max(k[c] for k, _ in box) - min(k[c] for k, _ in box))
        box.sort(key=lambda kv: kv[0][ch])
        total = sum(c for _, c in box); acc = 0; cut = 1
        for i, (_, c) in enumerate(box):
            acc += c
            if acc * 2 >= total: cut = max(1, min(len(box) - 1, i + 1)); break
        boxes.append(box[:cut]); boxes.append(box[cut:])
    out = []
    for box in boxes:
        w = sum(c for _, c in box) or 1
        r = sum(k[0] * c for k, c in box) / w
        g = sum(k[1] * c for k, c in box) / w
        b = sum(k[2] * c for k, c in box) / w
        out.append((int(round(r)), int(round(g)), int(round(b))))
    return out

PALSIZE = 240
pal555 = median_cut(hist, PALSIZE - 1)
pal555 = [(0, 0, 0)] + pal555
while len(pal555) < PALSIZE: pal555.append((0, 0, 0))

UI = {
    240: (0, 0, 0), 241: (31, 31, 31), 242: (4, 6, 12), 243: (8, 11, 20),
    244: (20, 22, 28), 245: (31, 27, 8), 246: (31, 8, 8), 247: (8, 31, 12),
    248: (8, 20, 31), 249: (16, 16, 18), 250: (24, 24, 26), 251: (31, 16, 4),
    252: (20, 4, 24), 253: (12, 12, 14), 254: (2, 2, 3), 255: (31, 0, 31),
}
pal = pal555 + [UI[i] for i in range(240, 256)]

def nearest(rgb555, start=1):
    r, g, b = rgb555
    best, bi = 1 << 30, start
    for i in range(start, PALSIZE):
        pr, pg, pb = pal[i]
        d = (pr - r) ** 2 * 3 + (pg - g) ** 2 * 6 + (pb - b) ** 2 * 2
        if d < best: best, bi = d, i
    return bi

REMAP_CACHE = {}
def remap(img):
    key = id(img)
    if key in REMAP_CACHE: return REMAP_CACHE[key]
    m = bytearray(256)
    for i in range(256):
        if img.trans and i == 0: m[i] = 0; continue
        r, g, b = img.pal[i]
        m[i] = nearest((r >> 3, g >> 3, b >> 3))
    REMAP_CACHE[key] = m
    return m

def pixels(img, x0, y0, w, h):
    m = remap(img)
    out = bytearray(w * h)
    for y in range(h):
        sy = y0 + y
        if sy < 0 or sy >= img.h: continue
        row = img.idx[sy * img.w:(sy + 1) * img.w]
        o = y * w
        for x in range(w):
            sx = x0 + x
            if 0 <= sx < img.w: out[o + x] = m[row[sx]]
    return out

# ------------------------------------------------------------- tile atlas
print('* building tile atlas')
tiles = bytearray()
tile_index = {}

def add_tile(data):
    key = bytes(data)
    i = tile_index.get(key)
    if i is None:
        i = len(tile_index)
        tile_index[key] = i
        tiles.extend(key)
    return i

add_tile(bytes(256))

BlockA_Subtiles_IDS = [
 [[-1,-1],[-1,-1]],[[3,-1],[-1,-1]],[[-1,3],[-1,-1]],[[3,3],[-1,-1]],
 [[-1,-1],[-1,3]],[[3,-1],[-1,3]],[[-1,3],[-1,3]],[[3,3],[-1,3]],
 [[-1,-1],[3,-1]],[[3,-1],[3,-1]],[[-1,3],[3,-1]],[[3,3],[3,-1]],
 [[-1,-1],[3,3]],[[3,-1],[3,3]],[[-1,3],[3,3]],[[3,3],[3,3]],
 [[1,-1],[1,-1]],[[1,3],[1,-1]],[[1,-1],[1,3]],[[1,3],[1,3]],
 [[2,2],[-1,-1]],[[2,2],[-1,3]],[[2,2],[3,-1]],[[2,2],[3,3]],
 [[-1,1],[-1,1]],[[-1,1],[3,1]],[[3,1],[-1,1]],[[3,1],[3,1]],
 [[-1,-1],[2,2]],[[3,-1],[2,2]],[[-1,3],[2,2]],[[3,3],[2,2]],
 [[1,1],[1,1]],[[2,2],[2,2]],[[0,2],[1,-1]],[[0,2],[1,3]],
 [[2,0],[-1,1]],[[2,0],[3,1]],[[-1,1],[2,0]],[[3,1],[2,0]],
 [[1,-1],[0,2]],[[1,3],[0,2]],[[0,0],[1,1]],[[0,2],[0,2]],
 [[1,1],[0,0]],[[2,0],[2,0]],[[0,0],[0,0]]]

BlockD_Subtiles_IDS = [
 [[[1,2],[1,2]],[[1,2],[1,2]]],[[[2,0],[1,2]],[[1,2],[1,2]]],[[[1,2],[2,0]],[[1,2],[1,2]]],
 [[[2,0],[2,0]],[[1,2],[1,2]]],[[[1,2],[1,2]],[[1,2],[2,0]]],[[[2,0],[1,2]],[[1,2],[2,0]]],
 [[[1,2],[2,0]],[[1,2],[2,0]]],[[[2,0],[2,0]],[[1,2],[1,2]]],[[[1,2],[1,2]],[[2,0],[1,2]]],
 [[[2,0],[1,2]],[[1,2],[2,0]]],[[[2,0],[1,2]],[[2,0],[2,0]]],[[[1,2],[2,0]],[[2,0],[1,2]]],
 [[[1,2],[1,2]],[[2,0],[2,0]]],[[[2,0],[1,2]],[[2,0],[2,0]]],[[[1,2],[2,0]],[[2,0],[1,2]]],
 [[[1,2],[2,0]],[[2,0],[2,0]]],[[[1,2],[1,2]],[[2,0],[2,0]]],[[[2,0],[1,2]],[[1,2],[2,0]]],
 [[[2,0],[2,0]],[[1,2],[1,2]]],[[[0,2],[0,2]],[[0,2],[0,2]]],[[[0,2],[2,0]],[[0,2],[0,2]]],
 [[[0,2],[0,2]],[[0,2],[2,0]]],[[[0,2],[2,0]],[[0,2],[2,0]]],[[[1,1],[1,1]],[[1,1],[1,1]]],
 [[[1,1],[1,1]],[[1,1],[2,0]]],[[[1,1],[1,1]],[[2,0],[1,1]]],[[[1,1],[1,1]],[[2,0],[2,0]]],
 [[[2,2],[2,2]],[[2,2],[2,2]]],[[[2,2],[2,2]],[[2,0],[2,2]]],[[[2,0],[2,2]],[[2,2],[2,2]]],
 [[[2,0],[2,2]],[[2,0],[2,2]]],[[[1,3],[1,3]],[[1,3],[1,3]]],[[[2,0],[1,3]],[[1,3],[1,3]]],
 [[[1,3],[2,0]],[[1,3],[1,3]]],[[[2,0],[2,0]],[[1,3],[1,3]]],[[[0,2],[2,2]],[[0,2],[2,2]]],
 [[[1,1],[2,2]],[[1,2],[2,2]]],[[[0,1],[0,1]],[[0,1],[2,0]]],[[[0,1],[0,1]],[[0,1],[2,0]]],
 [[[2,1],[2,1]],[[2,1],[2,1]]],[[[2,1],[2,1]],[[2,0],[2,1]]],[[[2,3],[2,3]],[[2,3],[2,3]]],
 [[[2,0],[2,3]],[[2,3],[2,3]]],[[[0,3],[0,3]],[[0,3],[0,3]]],[[[0,3],[2,0]],[[0,3],[0,3]]],
 [[[0,1],[2,1]],[[0,1],[2,1]]],[[[0,1],[0,1]],[[0,3],[0,3]]],[[[0,3],[2,3]],[[0,3],[2,3]]],
 [[[2,1],[2,1]],[[2,1],[2,1]]],[[[2,1],[2,3]],[[2,1],[2,3]]],[[[1,2],[1,2]],[[1,2],[1,2]]],
 [[[0,0],[0,0]],[[0,0],[0,0]]]]

BLOCK_C, BLOCK_D, BLOCK_E, BLOCK_F = 3000, 4000, 5000, 10000

def chip_tile16(img, col, row):
    return pixels(img, col * 16, row * 16, 16, 16)

def chip_quarters(img, q):
    out = bytearray(256)
    for j in range(2):
        for i in range(2):
            qx, qy = q[j][i]
            sx = (qx * 2 + i) * 8
            sy = (qy * 2 + j) * 8
            sub = pixels(img, sx, sy, 8, 8)
            for y in range(8):
                o = (j * 8 + y) * 16 + i * 8
                out[o:o + 8] = sub[y * 8:y * 8 + 8]
    return out

def resolve_tile(img, tid, upper, anim_ab=0, anim_c=0):
    if upper:
        if tid < BLOCK_F: return None
        i = tid - BLOCK_F
        if i >= 144: return None
        if i < 48: col, row = 18 + i % 6, 8 + i // 6
        else:      col, row = 24 + (i - 48) % 6, (i - 48) // 6
        return chip_tile16(img, col, row)
    if tid >= BLOCK_E:
        i = tid - BLOCK_E
        if i >= 144: return None
        if i < 96: col, row = 12 + i % 6, i // 6
        else:      col, row = 18 + (i - 96) % 6, (i - 96) // 6
        return chip_tile16(img, col, row)
    if tid >= BLOCK_D:
        block = (tid - BLOCK_D) // 50
        sub   = (tid - BLOCK_D) - block * 50
        if block >= 12 or sub >= 50: return None
        if block < 4: bx, by = (block % 2) * 3, 8 + (block // 2) * 4
        else:         bx, by = 6 + (block % 2) * 3, ((block - 4) // 2) * 4
        q = [[(bx + BlockD_Subtiles_IDS[sub][j][i][0],
               by + BlockD_Subtiles_IDS[sub][j][i][1]) for i in range(2)] for j in range(2)]
        return chip_quarters(img, q)
    if tid >= BLOCK_C:
        col = 3 + (tid - BLOCK_C) // 50
        row = 4 + anim_c
        return chip_tile16(img, col, row)
    block = tid // 1000
    b_sub = (tid - block * 1000) // 50
    a_sub = tid - block * 1000 - b_sub * 50
    if b_sub >= 16 or a_sub >= 47: return None
    q = [[None, None], [None, None]]
    for j in range(2):
        for i in range(2):
            if BlockA_Subtiles_IDS[a_sub][j][i] != -1: continue
            t = (b_sub >> (j * 2 + i)) & 1
            if block == 2: t ^= 3
            q[j][i] = (anim_ab, 4 + t)
    for j in range(2):
        for i in range(2):
            if BlockA_Subtiles_IDS[a_sub][j][i] == -1: continue
            q[j][i] = (anim_ab + (3 if block == 1 else 0), BlockA_Subtiles_IDS[a_sub][j][i])
    if b_sub != 0 and a_sub != 0:
        for j in range(2):
            for i in range(2):
                t = (b_sub >> (j * 2 + i)) & 1
                if block == 2: t *= 2
                if t == 0: continue
                q[j][i] = (anim_ab, 4 + t)
    for j in range(2):
        for i in range(2):
            if q[j][i] is None: q[j][i] = (anim_ab, 4)
    return chip_quarters(img, q)

def chip_index(tid, upper, subs):
    if upper: return subs[tid - BLOCK_F] if 0 <= tid - BLOCK_F < len(subs) else 0
    if tid >= BLOCK_E: return (subs[tid - BLOCK_E] if 0 <= tid - BLOCK_E < len(subs) else 0) + 18
    if tid >= BLOCK_D: return (tid - BLOCK_D) // 50 + 6
    if tid >= BLOCK_C: return (tid - BLOCK_C) // 50 + 3
    return tid // 1000

# ---------------------------------------------------- RLE sprite packing
print('* packing sprites (row RLE)')
sprites = bytearray()
sprite_dir = []
sprite_names = {}

def rle_row(row):
    """one row of pixels -> rle stream. ctrl>=0x80: repeat (ctrl&0x7F)+2 of next byte;
       else ctrl+1 literal bytes follow. value 0 covers transparent pixels."""
    out = bytearray()
    n = len(row); i = 0
    while i < n:
        # equal-byte run (zero runs are the transparent majority)
        j = i + 1
        while j < n and row[j] == row[i]:
            j += 1
        run = j - i
        if run >= 3 or (row[i] == 0 and run >= 2):
            while run > 0:
                c = min(run, 129)
                out += bytes([0x80 + (c - 2), row[i]])
                run -= c
                i += c
            continue
        # literal: extend until a >=3 run starts (max 128 bytes)
        start = i
        i = j
        while i < n and (i - start) < 128:
            k = i + 1
            while k < n and row[k] == row[i]:
                k += 1
            if k - i >= 3:
                break
            i = k
        if i - start > 128:
            i = start + 128
        out.append(i - start - 1)
        out += row[start:i]
    return out

# ------------------------------------------------- LZ77 for large stills
def lz_encode(data):
    """Greedy LZSS: flag bits LSB-first; 1 = literal byte, 0 = match
       [off>>4][(off&15)<<4 | (len-3)], len 3..18, offset 1..4095."""
    n = len(data)
    head = {}
    out = bytearray()
    flagpos = 0
    flags = 0
    nbits = 0
    def push_flag(bit):
        nonlocal flags, nbits, flagpos
        if nbits == 0:
            # reserve this group's flag byte lazily, BEFORE any of the
            # group's data bytes are appended
            flagpos = len(out); out.append(0)
            flags = 0
        if bit: flags |= (1 << nbits)
        nbits += 1
        if nbits == 8:
            out[flagpos] = flags
            nbits = 0
    flagpos = -1
    i = 0
    while i < n:
        best_len = 0; best_off = 0
        if i >= 3 and n - i >= 3:
            key = data[i:i+3]
            for j in head.get(key, ()):
                off = i - j
                if off > 4095: continue
                l = 3
                mx = min(18, n - i)
                while l < mx and data[j + l] == data[i + l]:
                    l += 1
                if l > best_len:
                    best_len = l; best_off = off
        head[data[i:i+3] if i + 3 <= n else b'\xff\xff'] = \
            (head.get(data[i:i+3], ())[-7:] + (i,)) if i + 3 <= n else ()
        if best_len >= 3:
            push_flag(0)
            out += bytes([best_off >> 4, ((best_off & 15) << 4) | (best_len - 3)])
            for k in range(1, best_len):
                if i + k + 3 <= n:
                    key = data[i+k:i+k+3]
                    head[key] = head.get(key, ())[-7:] + (i + k,)
            i += best_len
        else:
            push_flag(1)
            out += data[i:i+1]
            i += 1
    if nbits:
        out[flagpos] = flags
    return bytes(out)

LZ_MAGIC = 0xFFFFFFFF
lz_sprites = set()
lzbuf_max = [0]
lofi_pending = set()
lofi_sprites = set()
opaque_sprites = set()          # >=95% non-transparent pixels: safe to cull beneath
folder_bytes = {}               # per-folder packed byte accounting (ROM budget)

def add_sheet(folder, name, transparent=True, maxw=1024, maxh=1024):
    key = (folder, name.lower())
    if key in sprite_names: return sprite_names[key]
    img = load(folder, name, transparent)
    if img is None:
        sprite_names[key] = -1; return -1
    w = min(img.w, maxw); h = min(img.h, maxh)
    cx0 = cy0 = 0
    if folder in ('Picture', 'Monster') and (w > 320 or h > 240):
        # battle skill stills ship at up to 1024x1024; RM anchors pictures by
        # their centre, so a centre crop to the 320x240 viewport keeps framing
        w = min(w, 320); h = min(h, 240)
        cx0 = (img.w - w) // 2; cy0 = (img.h - h) // 2
        print('  crop %s/%s %dx%d -> %dx%d' % (folder, name, img.w, img.h, w, h))
    m = remap(img)
    raw = bytearray(w * h)
    for y in range(h):
        base = img.idx[(cy0 + y) * img.w + cx0:(cy0 + y) * img.w + cx0 + w]
        for x in range(w):
            raw[y * w + x] = m[base[x]]
    # big sheet -> LZ whole-image (decoded to one RAM slot at show time)
    if folder == 'Picture':
        # story stills ship at double the resolution we keep: the 32X
        # upscales them 2x at draw time.  period-appropriate chunky look,
        # and 101 stills would never fit the 4 MiB cart window otherwise.
        nw, nh = w // 2, h // 2
        lr = bytearray(nw * nh)
        for y in range(nh):
            for x in range(nw):
                q = [raw[(2 * y + dy) * w + 2 * x + dx] for dy in (0, 1) for dx in (0, 1)]
                vis = [c for c in q if c]
                if len(vis) <= 1:
                    continue
                r = sum(pal555[c][0] for c in vis) // len(vis)
                g = sum(pal555[c][1] for c in vis) // len(vis)
                b = sum(pal555[c][2] for c in vis) // len(vis)
                lr[y * nw + x] = nearest((r, g, b))
        raw = lr; w, h = nw, nh
        lofi_pending.add((folder, name.lower()))
    if w * h >= 24 * 1024 and folder != 'CharSet':
        packed = lz_encode(bytes(raw))
        rle_try = bytearray()
        rows = [rle_row(bytes(raw[y * w:(y + 1) * w])) for y in range(h)]
        rle_sz = sum(len(r) for r in rows) + 4 * h
        # FaceSet: only one face window exists per frame (message box), so an
        # LZ sheet can never thrash the decode cache -> take any LZ win.
        # Everything else keeps the 25% margin: alternating sheets pay a full
        # decode per frame.
        lz_ok = len(packed) < rle_sz if folder == 'FaceSet' else len(packed) < rle_sz * 3 // 4
        if lz_ok:
            blob = bytearray(be32(LZ_MAGIC) + be32(len(raw)) + packed)
            off = len(sprites)
            sprites.extend(blob)
            while len(sprites) & 3: sprites.append(0)
            lz_sprites.add(len(sprite_dir))
            if raw.count(0) * 20 <= len(raw): opaque_sprites.add(len(sprite_dir))
            lzbuf_max[0] = max(lzbuf_max[0], len(raw))
            print('  LZ %s/%s: %d -> %d (%dx%d)' % (folder, name, len(raw), len(packed), w, h))
            folder_bytes[folder] = folder_bytes.get(folder, 0) + len(sprites) - off
            sprite_names[key] = len(sprite_dir)
            sprite_dir.append((off, w, h))
            return sprite_names[key]
    blob = bytearray()
    rows = [rle_row(bytes(raw[y * w:(y + 1) * w])) for y in range(h)]
    cur = 4 * h
    body = bytearray()
    for r in rows:
        body += r
    blob = bytearray()
    cur = 4 * h
    for r in rows:
        blob += be32(cur)
        cur += len(r)
    blob += body
    off = len(sprites)
    sprites.extend(blob)
    while len(sprites) & 3: sprites.append(0)
    folder_bytes[folder] = folder_bytes.get(folder, 0) + len(sprites) - off
    sprite_names[key] = len(sprite_dir)
    if raw.count(0) * 20 <= len(raw): opaque_sprites.add(len(sprite_dir))
    sprite_dir.append((off, w, h))
    return sprite_names[key]

charset_ids = {n: add_sheet('CharSet', n) for n in sorted(used_charsets)}
face_ids    = {n: add_sheet('FaceSet', n) for n in sorted(used_faces)}
monster_ids = {n: add_sheet('Monster', n) for n in sorted(used_monsters)}
backdrop_ids= {}
for n in sorted(used_backdrops):
    img = load('Backdrop', n, transparent=False)
    sid = add_sheet('Backdrop', n, transparent=False)
    backdrop_ids[n] = sid
pic_ids     = {n: add_sheet('Picture', n) for n in sorted(used_pictures)}
pan_ids     = {n: add_sheet('Panorama', n, transparent=False) for n in sorted(used_pans)}
for fk in lofi_pending:
    if fk in sprite_names and sprite_names[fk] >= 0: lofi_sprites.add(sprite_names[fk])
title_id    = add_sheet('Title', title_name, transparent=False) if title_img else -1
gameover_id = add_sheet('GameOver', gameover_name, transparent=False) if gameover_img else -1
system_id   = add_sheet('System', system_name) if system_img else -1

print('  %d sheets, %.2f MB packed' % (len(sprite_dir), len(sprites) / 1048576.0))
for fk, fv in sorted(folder_bytes.items(), key=lambda kv: -kv[1]):
    print('    %-10s %8.1f KB' % (fk, fv / 1024.0))

# -------------------------------------------------------------------- sfx
print('* converting sound effects')
import wave, audioop

SFX_NAMES = ['Cursor1', 'Decision1', 'Cancel1', 'Buzzer1',
             'Attack1', 'Damage1', 'Evade1', 'Explosion2', 'Escape', 'Recovery1',
             'Magic1', 'Chime1']
for _c in each_command():
    if num(_c, 'code') == 11550:
        n = txt(_c, 'string')
        if n and n not in SFX_NAMES: SFX_NAMES.append(n)

SFX_RATE = 7350	 # 22050/3: mixer repeats each sample 3x, no fractional step
sfx_blob = bytearray()
sfx_dir = []
sfx_used = []
missing_sfx = 0

# synthesized stand-ins for the stock RPG Maker UI sounds (they live in the
# PC's RTP, not in the game folder)
def synth_pcm(kind):
    import math, random
    rate = SFX_RATE
    out = []

    def tone(f0, f1, ms, vol=0.6, shape='sine'):
        for i in range(int(rate * ms / 1000)):
            t = i / rate
            f = f0 + (f1 - f0) * (i / max(1, int(rate * ms / 1000)))
            ph = 2 * math.pi * f * t
            s = math.sin(ph) if shape == 'sine' else (1 if math.sin(ph) > 0 else -1)
            env = min(1.0, 8 * i / rate) * max(0.0, 1.0 - i / (rate * ms / 1000))
            out.append(s * vol * env)
    def noise(ms, vol=0.5, decay=1.0):
        for i in range(int(rate * ms / 1000)):
            s = random.uniform(-1, 1)
            env = (1 - i / (rate * ms / 1000)) ** decay
            out.append(s * vol * env)

    if kind == 'Cursor1':    tone(900, 900, 25, 0.5)
    elif kind == 'Decision1': tone(660, 990, 60, 0.6)
    elif kind == 'Cancel1':  tone(520, 260, 70, 0.55)
    elif kind == 'Buzzer1':  tone(140, 110, 130, 0.4, 'square')
    elif kind == 'Attack1':  noise(90, 0.7, 2.0)
    elif kind == 'Damage1':  noise(160, 0.7, 1.5)
    elif kind == 'Evade1':   noise(50, 0.35, 2.0)
    elif kind == 'Explosion2': noise(520, 0.9, 0.9)
    elif kind == 'Escape':   tone(400, 900, 180, 0.5)
    elif kind == 'Recovery1':
        tone(523, 523, 70, 0.5)
        n0 = len(out)
        tone(659, 784, 120, 0.5)
    elif kind == 'Magic1':   tone(880, 1760, 160, 0.45)
    elif kind == 'Chime1':   tone(1318, 1318, 260, 0.55)
    else:                    tone(700, 500, 80, 0.5)
    return bytes((max(-128, min(127, int(s * 120))) & 0xFF) ^ 0x80 for s in out)

SFX_MAX = 3413    # ~0.46 s at 7.35 kHz: same span as before, 2/3 the bytes

def add_sfx(name):
    global missing_sfx, sfx_blob
    if ' talk ' in name:
        # dialogue voiceovers: ROM room is spent on story stills instead
        # (a PlaySound of a skipped clip degrades to silence, not a crash)
        off = len(sfx_blob); sfx_dir.append((off, 0)); sfx_used.append(name)
        print('  skip voiceover Sound/%s' % name)
        return
    path = find_asset('Sound', name, ('.wav', '.WAV'))
    if not path:
        if name in ('Cursor1', 'Decision1', 'Cancel1', 'Buzzer1', 'Attack1', 'Damage1',
                    'Evade1', 'Explosion2', 'Escape', 'Recovery1', 'Magic1', 'Chime1'):
            pcm = synth_pcm(name)
            off = len(sfx_blob)
            sfx_blob += pcm
            while len(sfx_blob) & 3: sfx_blob.append(128)
            sfx_dir.append((off, len(pcm)))
            sfx_used.append(name)
            return
        missing_sfx += 1
        print('  !! missing Sound/%s' % name); return
    w = wave.open(path)
    ch, sw, rate, n = w.getnchannels(), w.getsampwidth(), w.getframerate(), w.getnframes()
    data = w.readframes(n); w.close()
    if sw != 2: data = audioop.lin2lin(data, sw, 2); sw = 2
    if ch == 2: data = audioop.tomono(data, 2, 0.5, 0.5)
    if rate != SFX_RATE:
        data, _ = audioop.ratecv(data, 2, 1, rate, SFX_RATE, None)
    peak = audioop.max(data, 2) or 1
    data = audioop.mul(data, 2, min(4.0, 22000.0 / peak))
    pcm = bytearray(audioop.lin2lin(data, 2, 1))
    for i in range(len(pcm)): pcm[i] = (pcm[i] ^ 0x80) & 0xFF
    if len(pcm) > SFX_MAX:
        pcm = pcm[:SFX_MAX]
        fade = min(2048, len(pcm))          # ~185 ms fade-out before the cut
        for i in range(fade):
            j = len(pcm) - fade + i
            pcm[j] = 128 + ((pcm[j] - 128) * (fade - i) // fade)
    end = len(pcm)
    while end > 1 and abs(pcm[end - 1] - 128) < 3: end -= 1
    pcm = pcm[:end]
    off = len(sfx_blob)
    sfx_blob += pcm
    while len(sfx_blob) & 3: sfx_blob.append(128)
    sfx_dir.append((off, len(pcm)))
    sfx_used.append(name)

for name in SFX_NAMES: add_sfx(name)
print('  %d sound effects, %.1f KB (%d missing)' % (len(sfx_used), len(sfx_blob) / 1024.0, missing_sfx))

# ------------------------------------------------------------------- font
print('* generating Latin-1 font')
font = ImageFont.load_default(10)
FONT_H = 10
glyphs = bytearray()
adv = []
empty_probe = Image.new('L', (16, 20), 0)
missing_accents = 0
for c in range(32, 256):
    im = Image.new('L', (16, 20), 0)
    d = ImageDraw.Draw(im)
    try:
        d.text((1, -3), chr(c), font=font, fill=255)
    except Exception:
        pass
    a = im.load()
    if c >= 128 and not any(a[x, y] for y in range(20) for x in range(16)):
        missing_accents += 1
    for y in range(FONT_H):
        bits = 0
        for x in range(8):
            if a[x, y] > 110: bits |= 0x80 >> x
        glyphs.append(bits)
    w = int(round(font.getlength(chr(c))))
    adv.append(max(2, min(6, w)) if c != 32 else 3)
print('  %d latin-1 glyphs without pixels (fallbacks needed: %s)'
      % (missing_accents, 'yes - will strip accents' if missing_accents > 20 else 'no'))

# --------------------------------------------------------------- bytecode
print('* compiling event bytecode')
code_blob = bytearray()

def flatten_move_route(params):
    if len(params) < 4: return params
    head = params[:4]
    i = 4
    moves = []
    try:
        while i < len(params):
            m = params[i]; i += 1
            a = b = 0
            if m in (32, 33):                    # switch on/off: 1 int arg
                a = params[i]; i += 1
            elif m == 34:                        # change graphic: len,bytes,idx
                ln = params[i]; i += 1
                name = ''.join(chr(params[i + k] & 0xFF) for k in range(ln)); i += ln
                a = params[i]; i += 1
                sid = charset_ids.get(name)
                if sid is None:
                    sid = add_sheet('CharSet', name); charset_ids[name] = sid
                b = sid if sid is not None and sid >= 0 else -1
                m, a, b = 34, a, b
            elif m == 35:                        # play sound: len,bytes + 3
                ln = params[i]; i += 1
                name = ''.join(chr(params[i + k] & 0xFF) for k in range(ln)); i += ln
                i += 3                           # volume/tempo/balance
                if name not in sfx_used:
                    SFX_NAMES.append(name)
                    add_sfx(name)
                b = sfx_used.index(name) if name in sfx_used else -1
                m, a, b = 35, 0, b
            moves.append((m, a, b))
    except IndexError:
        pass   # truncated route in source data: keep what we parsed
    out = list(head) + [len(moves)]
    for (m, a, b) in moves: out += [m, a, b]
    return out

SHOWPIC_SPR_PARAM = 16   # appended param slot carrying the packed sprite index

def expand_command(code, indent, params, s):
    """Return a list of (code, indent, params, string) after value-range
    rewrites; all final params must fit s16."""
    out = []
    big = [abs(p) > 32767 for p in params]
    if any(big):
        if code in (11110, 11120):
            # params[13] and [15] hold uninitialized garbage in these files;
            # the engine reads only 0..5, 14 and 16 -> zero the junk
            params = [0 if abs(p) > 32767 else p for p in params]
        elif code == 10310 and params[0] == 0 and abs(params[2]) > 32767:
            # change gold const: split into multiple <=32767 steps
            v = params[2]; params[2] = 0
            sign = 1 if v >= 0 else -1
            v = abs(v)
            while v > 0:
                step = min(v, 32767)
                out.append((code, indent, [params[0], params[1], sign * step] + params[3:], s))
                v -= step
            return out
        elif code == 10220 and params[4] == 0 and abs(params[5]) > 32767:
            # ControlVars const: v = a*10240 + b, all <=32767
            v = params[5]
            sign = 1 if v >= 0 else -1
            va = abs(v)
            a = va // 10240; b = va - a * 10240
            assert a <= 32767, "controlvar too big to decompose: %d" % v
            p1, p2 = params[1], params[2]
            mk = lambda op, val: (code, indent, [params[0], p1, p2, op, 0, sign * val], s)
            out.append(mk(0, a))                    # set a
            out.append(mk(3, 10240))                # mul 10240
            if b: out.append(mk(1 if sign > 0 else 2, b))
            return out
        else:
            raise ValueError("param out of s16 range: code %d params %s" % (code, params))
    out.append((code, indent, params, s))
    return out

STRIP_STR_CODES = {11510, 11520, 11530, 11540, 11560, 11110, 11210}

def compile_commands(node):
    cmds = list(node.iter('EventCommand')) if node is not None else []
    off = len(code_blob)
    n = 0
    for c in cmds:
        code = num(c, 'code')
        indent = num(c, 'indent')
        params = ints(c, 'parameters')
        if code == 11330:
            params = flatten_move_route(params)
        elif code == 11110:
            nm = txt(c, 'string')
            params = list(params)
            while len(params) < 17: params.append(0)
            params[16] = pic_ids.get(nm, -1)
            # picture id re-use across names is fine: the sprite rides along
        elif code == 11120:
            params = list(params)
        s = latin1(txt(c, 'string'))[:250]
        if code in STRIP_STR_CODES: s = b''
        for (code2, indent2, params2, s2) in expand_command(code, indent, params, s):
            rec = bytearray()
            rec += be16(code2)
            rec.append(min(indent2, 255))
            rec.append(min(len(params2), 255))
            rec += be16(len(s2))
            for p in params2[:255]: rec += s16(p)
            rec += s2
            rec.append(0)                # forced NUL: CMD_STR is read as a C string
            while len(rec) & 1: rec.append(0)   # u16 loads need 2-byte alignment only
            code_blob.extend(rec)
            n += 1
    term = bytearray(be16(0xFFFF) + bytes([0, 0]) + be16(0))
    code_blob.extend(term)
    return off, n


def rle_layer(u16arr, w, h):
    """per-row RLE over u16 cells; blob = row-dir (h x be32) + RLE data.
    ctrl>=0x80: repeat next u16 (ctrl&0x7F)+2 times; else ctrl+1 literal u16s."""
    data = bytearray()
    offs = []
    for y in range(h):
        row = u16arr[y * w:(y + 1) * w]
        r = bytearray()
        i = 0
        while i < w:
            run = 1
            while i + run < w and row[i + run] == row[i] and run < 129:
                run += 1
            if run >= 3:
                r.append(0x80 | (run - 2)); r += be16(row[i]); i += run
            else:
                lit = i
                i += run
                while i < w:
                    run = 1
                    while i + run < w and row[i + run] == row[i] and run < 129:
                        run += 1
                    if run >= 3: break
                    i += run
                n = i - lit
                while n > 128:
                    r.append(127)
                    for k in range(128): r += be16(row[lit + k])
                    lit += 128; n -= 128
                r.append(n - 1)
                for k in range(n): r += be16(row[lit + k])
        offs.append(h * 4 + len(data))   # blob-relative, like the sprite tables
        data += r
    blob = bytearray()
    for o in offs: blob += be32(o)
    blob += data
    return blob

# ------------------------------------------------------------------- maps
print('* converting maps')
map_blob = bytearray()
map_records = []

def page_sprite(name):
    if not name: return 0xFFFF
    i = charset_ids.get(name)
    if i is None:
        i = add_sheet('CharSet', name)
        charset_ids[name] = i
    return i if i >= 0 else 0xFFFF

total_cells = 0
for mid, r in sorted(map_roots.items()):
    w, h = num(r, 'width'), num(r, 'height')
    cs_id = num(r, 'chipset_id')
    cs = chipsets.get(cs_id)
    img = load('ChipSet', txt(cs, 'chipset_name') if cs is not None else '')
    subs = list(range(162))
    pass_lo = ints(cs, 'passable_data_lower') if cs is not None else []
    pass_up = ints(cs, 'passable_data_upper') if cs is not None else []
    terr    = ints(cs, 'terrain_data') if cs is not None else []
    lower = ints(r, 'lower_layer')
    upper = ints(r, 'upper_layer')
    if len(lower) < w * h: lower += [0] * (w * h - len(lower))
    if len(upper) < w * h: upper += [0] * (w * h - len(upper))

    lo_idx = []; up_idx = []
    passb  = bytearray(); terrb = bytearray()
    for i in range(w * h):
        t = resolve_tile(img, lower[i], False) if img else None
        lo_idx.append(add_tile(t) if t else 0)
        t2 = resolve_tile(img, upper[i], True) if img else None
        up_idx.append(add_tile(t2) if t2 else 0)

        ci = chip_index(lower[i], False, subs)
        pl = pass_lo[ci] if ci < len(pass_lo) else 15
        pv = pl & 0x0F
        if pl & 0x20: pv = 0
        if pl & 0x40: pv |= 0x40
        ui = upper[i] - BLOCK_F
        if 0 <= ui < len(pass_up):
            pu = pass_up[ui]
            if pu & 0x10:
                pv |= 0x80
            else:
                pv &= ~0x0F & 0xFF
                pv |= (pu & 0x0F)
                if pu & 0x20: pv &= 0xF0
            if pu & 0x40: pv |= 0x40
        passb.append(pv)
        terrb.append(terr[ci] if ci < len(terr) else 1)
    total_cells += w * h

    ev_recs = bytearray(); pdata = bytearray()
    events = list(r.iter('Event'))
    PAGE_SZ = 36
    for ev in events:
        pages = list(ev.iter('EventPage'))
        for p in pages:
            cond = p.find('condition')[0] if len(p.find('condition')) else None
            fl = cond.find('flags')[0] if cond is not None and len(cond.find('flags')) else None
            cflags = 0
            if fl is not None:
                cflags |= flag(fl, 'switch_a') << 0
                cflags |= flag(fl, 'switch_b') << 1
                cflags |= flag(fl, 'variable') << 2
                cflags |= flag(fl, 'item')     << 3
                cflags |= flag(fl, 'actor')    << 4
            coff, cnt = compile_commands(p.find('event_commands'))
            rec = bytearray()
            rec += be32(coff)
            rec += s32(num(cond, 'variable_value') if cond is not None else 0)
            rec += be16(page_sprite(txt(p, 'character_name')))
            rec += be16(num(cond, 'switch_a_id') if cond is not None else 0)
            rec += be16(num(cond, 'switch_b_id') if cond is not None else 0)
            rec += be16(num(cond, 'variable_id') if cond is not None else 0)
            rec += be16(num(cond, 'item_id') if cond is not None else 0)
            rec += be16(num(cond, 'actor_id') if cond is not None else 0)
            rec.append(cflags)
            rec.append(num(p, 'character_index'))
            rec.append(num(p, 'character_direction'))
            rec.append(num(p, 'character_pattern'))
            rec.append(num(p, 'trigger'))
            rec.append(num(p, 'layer'))
            rec.append(num(p, 'move_type'))
            rec.append(num(p, 'move_speed'))
            rec.append(num(p, 'move_frequency'))
            rec.append(num(p, 'animation_type'))
            rec.append(flag(p, 'translucent'))
            rec += bytes(5)   # pad0 + pad1[4]
            assert len(rec) == PAGE_SZ, len(rec)
            pdata += rec

    # event headers
    pi = 0
    for ev in events:
        pages = list(ev.iter('EventPage'))
        ev_recs += be16(num(ev, 'x')); ev_recs += be16(num(ev, 'y'))
        ev_recs += be16(pi); ev_recs += be16(len(pages))
        pi += len(pages)

    base = len(map_blob)
    def put(b):
        global map_blob
        o = len(map_blob); map_blob.extend(b)
        while len(map_blob) & 3: map_blob.append(0)
        return o
    o_lo = put(rle_layer(lo_idx, w, h)); o_up = put(rle_layer(up_idx, w, h)); o_pa = put(passb); o_te = put(terrb)
    o_pg = put(pdata);  o_ev = put(ev_recs)

    pan_id = -1
    pan_flags = 0
    if flag(r, 'parallax_flag') and txt(r, 'parallax_name'):
        pan_id = pan_ids.get(txt(r, 'parallax_name'), -1)
        pan_flags = (1 if flag(r, 'parallax_loop_x') else 0) | (2 if flag(r, 'parallax_loop_y') else 0)

    rec = bytearray()
    rec += be16(w); rec += be16(h)
    rec += be16(len(events)); rec += be16(cs_id)
    rec += be32(o_lo); rec += be32(o_up); rec += be32(o_pa); rec += be32(o_te)
    rec += be32(o_ev); rec += be32(o_pg)
    rec += s16(pan_id) + bytes([pan_flags, 0])
    nm = latin1(txt(mapinfo.get(mid), 'name'))[:11]
    rec += nm + bytes(12 - len(nm))
    assert len(rec) == 48, len(rec)
    map_records.append((mid, rec))

print('  %d maps, %d cells, %d unique tiles' % (len(map_records), total_cells, len(tile_index)))

# --------------------------------------------------------- common events
common_recs = []
for cid in sorted(commons):
    ce = commons[cid]
    coff, cnt = compile_commands(ce.find('event_commands'))
    common_recs.append((cid, num(ce, 'trigger'), flag(ce, 'switch_flag'),
                        num(ce, 'switch_id'), coff))

# -------------------------------------------------------- troop battle pages
troop_pages_blob = bytearray()
troop_page_dir = []      # per troop id -> (blob_off, npages) or None
TROOPPG_SZ = 32
for tid in range(max(troops) + 1 if troops else 1):
    t = troops.get(tid)
    pages = list(t.iter('TroopPage')) if t is not None else []
    if not pages:
        troop_page_dir.append(None)
        continue
    off = len(troop_pages_blob)
    for pg in pages:
        cond = pg.find('condition')[0] if len(pg.find('condition')) else None
        fl = cond.find('flags')[0] if cond is not None and len(cond.find('flags')) else None
        cflags = 0
        if fl is not None:
            cflags |= flag(fl, 'switch_a') << 0
            cflags |= flag(fl, 'switch_b') << 1
            cflags |= flag(fl, 'variable') << 2
            cflags |= flag(fl, 'turn')     << 3
            cflags |= flag(fl, 'enemy_hp') << 4
            cflags |= flag(fl, 'actor_hp') << 5
            cflags |= flag(fl, 'turn_actor') << 6
            cflags |= flag(fl, 'fatigue')  << 7
            cflags |= flag(fl, 'turn_enemy') << 8
            cflags |= flag(fl, 'command_actor') << 9
        coff, cnt = compile_commands(pg.find('event_commands'))
        rec = bytearray()
        rec += be32(coff)
        rec += be16(cflags)
        rec += be16(num(cond, 'switch_a_id') if cond is not None else 0)
        rec += be16(num(cond, 'switch_b_id') if cond is not None else 0)
        rec += be16(num(cond, 'variable_id') if cond is not None else 0)
        rec += s32(num(cond, 'variable_value') if cond is not None else 0)
        rec += be16(num(cond, 'turn_a') if cond is not None else 0)
        rec += be16(num(cond, 'turn_b') if cond is not None else 0)
        rec.append(num(cond, 'enemy_id') if cond is not None else 0)     # 1-based member
        rec.append(num(cond, 'enemy_hp_min') if cond is not None else 0)
        rec.append(num(cond, 'enemy_hp_max') if cond is not None else 100)
        rec.append(0)
        rec.append(num(cond, 'actor_id') if cond is not None else 0)
        rec.append(num(cond, 'actor_hp_min') if cond is not None else 0)
        rec.append(num(cond, 'actor_hp_max') if cond is not None else 100)
        rec.append(0)
        rec += bytes(4)
        assert len(rec) == TROOPPG_SZ, len(rec)
        troop_pages_blob += rec
        while len(troop_pages_blob) & 3: troop_pages_blob.append(0)
    troop_page_dir.append((off, len(pages)))

# ------------------------------------------------------------- assemble
print('* writing assets.bin')
blob = bytearray()
def section(data):
    while len(blob) & 3: blob.append(0)
    off = len(blob)
    blob.extend(data)
    return off

blob.extend(b'RT32' + be32(2) + bytes(8 * 28))     # header: magic, version, 28 u32s

off_pal = section(b''.join(be16(((b & 31) << 10) | ((g & 31) << 5) | (r & 31))
                          for (r, g, b) in pal))
off_tiles = section(tiles)
off_spr_px = section(sprites)
off_spr_dir = section(b''.join(be32(o) + be16(w) + be16(h) for (o, w, h) in sprite_dir))
off_font = section(glyphs)
off_adv  = section(bytes(adv))
off_sfx = section(sfx_blob)
off_sfxdir = section(b''.join(be32(o) + be32(l) for (o, l) in sfx_dir))
off_code = section(code_blob)
map_base = section(map_blob)
off_mapdir = section(b''.join(be32(map_base) + be32(0) for _ in map_records))
map_rec_offs = []
for mid, rec in map_records:
    map_rec_offs.append((mid, section(rec)))
for i, (mid, o) in enumerate(map_rec_offs):
    struct.pack_into('>II', blob, off_mapdir + i * 8, map_base, o)
off_common = section(b''.join(be16(cid) + be16(tr) + be16(sw) + be16(swid) + be32(co)
                              for (cid, tr, sw, swid, co) in common_recs))
off_tpages = section(troop_pages_blob)
off_tpdir = section(b''.join((be32(o) + be16(n) + be16(0)) if x is not None else (be32(0) + be16(0) + be16(0))
                             for x in troop_page_dir
                             for (o, n) in (x if x else (0, 0),)))

# ---- random encounter table, parallel to the map directory (same slots) ----
# enc dir entry (16 bytes): {u16 steps; u16 n_own; u32 off_own;
#                            u16 n_area; u16 0; u32 off_area}
# area rec     (16 bytes): {s16 l,t,r,b; u16 n; u16 0; u32 off_troops}
enc_blob = bytearray()
enc_dir  = bytearray()
def _enc_u16s(lst):
    while len(enc_blob) & 1: enc_blob.append(0)
    o = len(enc_blob)
    for t in lst: enc_blob.extend(be16(t))
    return o

for emid, _rec in map_records:
    own   = [t for t in (enc_own.get(emid) or []) if t in troops]
    alst  = [(l, t, r, b, [x for x in trs if x in troops])
             for (l, t, r, b, trs) in (enc_areas.get(emid) or [])]
    alst  = [a for a in alst if a[4]]
    steps = enc_steps.get(emid, 0)
    off_own = _enc_u16s(own) if own else 0
    if alst:
        while len(enc_blob) & 3: enc_blob.append(0)
        off_area = len(enc_blob)
        for (l, t, r, b, trs) in alst:
            enc_blob += s16(l) + s16(t) + s16(r) + s16(b)
            enc_blob += be16(len(trs)) + be16(0) + be32(_enc_u16s(trs))
    else:
        off_area = 0
    enc_dir += be16(steps) + be16(len(own)) + be32(off_own)
    enc_dir += be16(len(alst)) + be16(0) + be32(off_area)
enc_used_maps = sum(1 for emid, _ in map_records
                    if (enc_own.get(emid) or enc_areas.get(emid)))
off_enctab = section(enc_blob)
off_encdir = section(enc_dir)
print('  encounters: %d walkable maps, %d area nodes'
      % (enc_used_maps, sum(len(v) for v in enc_areas.values())))

struct.pack_into('>28I', blob, 8,
                 off_pal, off_tiles, len(tile_index), off_spr_px, off_spr_dir,
                 len(sprite_dir), off_font, off_adv, off_sfx, off_sfxdir,
                 len(sfx_dir), off_code, off_mapdir, len(map_rec_offs), off_common,
                 len(common_recs), off_tpages, off_tpdir, len(troop_page_dir),
                 NVAR_MAX, NSW_MAX, 0, 0, 0, 0, 0, 0, 0)

os.makedirs(OBJ, exist_ok=True)
with open(os.path.join(OBJ, 'assets.bin'), 'wb') as f:
    f.write(blob)
print('  assets.bin = %.2f MB' % (len(blob) / 1048576.0))

# --------------------------------------------------- generated C header
print('* writing assets_gen.h')
def cstr(s):
    return '"%s"' % latin1(s).decode('latin-1').replace('\\', '\\\\').replace('"', '\\"')

H = []
A = H.append
A('/* generated by tools/convert.py - do not edit */')
A('#ifndef ASSETS_GEN_H')
A('#define ASSETS_GEN_H')
A('')
A('#define AST_OFF_PAL      %du' % off_pal)
A('#define AST_OFF_TILES    %du' % off_tiles)
A('#define AST_NTILES       %d'  % len(tile_index))
A('#define AST_OFF_SPRPX    %du' % off_spr_px)
A('#define AST_OFF_SPRDIR   %du' % off_spr_dir)
A('#define AST_NSPRITES     %d'  % len(sprite_dir))
A('#define AST_OFF_FONT     %du' % off_font)
A('#define AST_OFF_FONTADV  %du' % off_adv)
A('#define AST_OFF_SFX      %du' % off_sfx)
A('#define AST_OFF_SFXDIR   %du' % off_sfxdir)
A('#define AST_NSFX         %d'  % len(sfx_dir))
A('#define AST_OFF_CODE     %du' % off_code)
A('#define AST_OFF_MAPDIR   %du' % off_mapdir)
A('#define AST_NMAPS        %d'  % len(map_rec_offs))
A('#define AST_OFF_COMMON   %du' % off_common)
A('#define AST_NCOMMON      %d'  % len(common_recs))
A('#define AST_OFF_TPAGES   %du' % off_tpages)
A('#define AST_OFF_TPDIR    %du' % off_tpdir)
A('#define AST_NTROOPS2     %d'  % len(troop_page_dir))
A('#define NVARS            %d'  % NVAR_MAX)
A('#define NSWITCHES        %d'  % NSW_MAX)
A('#define SFX_RATE         %d' % SFX_RATE)
A('#define FONT_H           %d'  % FONT_H)
A('#define FONT_FIRST       32')
A('#define FONT_LAST        255')
for _i, _n in enumerate(sfx_used):
    A('#define SFX_%s %d' % (re.sub(r'[^A-Z0-9_]', '_', _n.upper().replace(' ', '_').replace('-', '_').replace('.', '_')), _i))
A('typedef struct { const char *name; short spr; } named_spr_t;')
A('static const named_spr_t sfx_tbl[%d] = { %s };'
  % (max(1, len(sfx_used)),
     ','.join('{%s,%d}' % (cstr(n), i) for i, n in enumerate(sfx_used)) or '{"",-1}'))
A('')
A('#define SPR_TITLE        %d' % title_id)
A('#define SPR_GAMEOVER     %d' % gameover_id)
A('#define SPR_SYSTEM       %d' % system_id)
A('')
A('/* sprites packed with whole-image LZ77 (flag: first u32 of blob = 0xFFFFFFFF) */')
A('#define NLZSPRITES      %d' % len(lz_sprites))
A('#define LZBUF_SIZE      %d' % ((lzbuf_max[0] + 255) & ~255))
A('#define NLOFISPRITES    %d' % len(lofi_sprites))
if lofi_sprites:
    A('static const short lofi_sprite_tbl[%d] = { %s };' % (len(lofi_sprites), ','.join(str(s) for s in sorted(lofi_sprites))))
A('#define NOPAQUESPRITES  %d' % len(opaque_sprites))
if opaque_sprites:
    A('static const short opaque_sprite_tbl[%d] = { %s };' % (len(opaque_sprites), ','.join(str(s) for s in sorted(opaque_sprites))))
if lz_sprites:
    A('static const short lz_sprite_tbl[%d] = { %s };' % (len(lz_sprites), ','.join(str(s) for s in sorted(lz_sprites))))
A('')
A('static const unsigned char map_id_of[%d] = { %s };'
  % (len(map_rec_offs), ','.join(str(mid) for mid, _ in map_rec_offs)))
A('')
A('static const named_spr_t face_tbl[%d] = { %s };'
  % (max(1, len(face_ids)),
     ','.join('{%s,%d}' % (cstr(n), i) for n, i in sorted(face_ids.items()) if i >= 0) or '{"",-1}'))
A('#define NFACES %d' % max(1, len([1 for i in face_ids.values() if i >= 0])))
A('')
A('static const named_spr_t charset_tbl[%d] = { %s };'
  % (max(1, len(charset_ids)),
     ','.join('{%s,%d}' % (cstr(n), i) for n, i in sorted(charset_ids.items()) if i >= 0) or '{"",-1}'))
A('#define NCHARSETS %d' % max(1, len([1 for i in charset_ids.values() if i >= 0])))
A('')
# --- actors (RM2K3 stat tables up to 60 levels kept)
A('typedef struct { const char *name; unsigned short spr; unsigned char cidx;')
A('    unsigned short face; unsigned char fidx; unsigned char lvl;')
A('    const short *hp, *sp, *atk, *def, *spi, *agi; const long *exp;')
A('    unsigned short exp_base, exp_inflation;')
A('    unsigned char nskill; const unsigned short *skill_lvl; const unsigned short *skill_id;')
A('    unsigned char weapon, shield, armor, helmet, accessory; } actor_def_t;')
A('')
actor_list = sorted(actors)
LVLN = 60
for aid in actor_list:
    a = actors[aid]
    p = a.find('parameters')[0] if len(a.find('parameters')) else None
    for key in ['maxhp', 'maxsp', 'attack', 'defense', 'spirit', 'agility']:
        vals = ints(p, key)[:LVLN] or [1] * LVLN
        while len(vals) < LVLN: vals.append(vals[-1])
        A('static const short act%d_%s[%d] = { %s };' % (aid, key, LVLN, ','.join(str(v) for v in vals)))
    # RM2K/2k3 exp curve (EasyRPG Game_Actor::CalculateExp, 2k variant)
    exp = [0] * LVLN
    for lvl in range(1, LVLN):
        base = float(num(a, 'exp_base', 30)); infl = float(num(a, 'exp_inflation', 30))
        corr = float(num(a, 'exp_correction', 0))
        infl = 1.5 + infl * 0.01
        res = 0
        for i in range(lvl, 0, -1):
            res += int(corr + base)
            base *= infl
            infl = ((lvl + 1) * 0.002 + 0.8) * (infl - 1) + 1
        exp[lvl] = min(res, 999999)
    A('static const long act%d_exp[%d] = { %s };' % (aid, LVLN, ','.join(str(v) for v in exp)))
    learn = list(a.iter('Learning'))
    A('static const unsigned short act%d_sl[%d] = { %s };'
      % (aid, max(1, len(learn)), ','.join(str(num(l, 'level')) for l in learn) or '0'))
    A('static const unsigned short act%d_si[%d] = { %s };'
      % (aid, max(1, len(learn)), ','.join(str(num(l, 'skill_id')) for l in learn) or '0'))
A('')
A('static const actor_def_t actor_db[%d] = {' % (max(actor_list) + 1))
for aid in range(max(actor_list) + 1):
    if aid not in actors:
        A('  {0},'); continue
    a = actors[aid]
    eq = a.find('initial_equipment')[0] if len(a.find('initial_equipment')) else None
    learn = list(a.iter('Learning'))
    A('  { %s, %d, %d, %d, %d, %d, act%d_maxhp, act%d_maxsp, act%d_attack, act%d_defense,'
      ' act%d_spirit, act%d_agility, act%d_exp, %d, %d, %d, act%d_sl, act%d_si, %d,%d,%d,%d,%d },'
      % (cstr(txt(a, 'name')),
         charset_ids.get(txt(a, 'character_name'), 0xFFFF) & 0xFFFF, num(a, 'character_index'),
         face_ids.get(txt(a, 'face_name'), 0xFFFF) & 0xFFFF, num(a, 'face_index') & 15,
         max(1, num(a, 'initial_level', 1)),
         aid, aid, aid, aid, aid, aid, aid,
         num(a, 'exp_base', 30), num(a, 'exp_inflation', 30),
         len(learn), aid, aid,
         num(eq, 'weapon_id'), num(eq, 'shield_id'), num(eq, 'armor_id'),
         num(eq, 'helmet_id'), num(eq, 'accessory_id')))
A('};')
A('#define NACTORS %d' % (max(actor_list) + 1))
A('')
# --- items
A('typedef struct { const char *name; unsigned char type; unsigned short price;')
A('    short atk, def, spi, agi, hit; unsigned char uses; short rec_hp, rec_sp;')
A('    unsigned char rec_hp_pct, rec_sp_pct; unsigned char skill_id; unsigned char two_hand; } item_def_t;')
item_list = sorted(items)
A('static const item_def_t item_db[%d] = {' % (max(item_list) + 1))
for iid in range(max(item_list) + 1):
    if iid not in items:
        A('  {0},'); continue
    it = items[iid]
    A('  { %s, %d, %d, %d,%d,%d,%d,%d, %d, %d,%d,%d,%d, %d, %d },'
      % (cstr(txt(it, 'name')), num(it, 'type'), num(it, 'price'),
         num(it, 'atk_points1'), num(it, 'def_points1'), num(it, 'spi_points1'),
         num(it, 'agi_points1'), num(it, 'hit'), num(it, 'uses'),
         num(it, 'recover_hp'), num(it, 'recover_sp'),
         num(it, 'recover_hp_rate'), num(it, 'recover_sp_rate'),
         num(it, 'skill_id'), flag(it, 'two_handed')))
A('};')
A('#define NITEMS %d' % (max(item_list) + 1))
A('')
# --- skills (RM2K3: sp_cost is the absolute number; sp_type 1 = percent)
A('typedef struct { const char *name; unsigned char type; unsigned char sp_cost;')
A('    unsigned char sp_pct; unsigned char scope; short power; short hit;')
A('    short phys_rate, mag_rate; unsigned char affect_hp, affect_sp, absorb; } skill_def_t;')
skill_list = sorted(skills)
A('static const skill_def_t skill_db[%d] = {' % (max(skill_list) + 1))
for sid in range(max(skill_list) + 1):
    if sid not in skills:
        A('  {0},'); continue
    sk = skills[sid]
    A('  { %s, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d },'
      % (cstr(txt(sk, 'name')), num(sk, 'type'), num(sk, 'sp_cost'),
         num(sk, 'sp_type'), num(sk, 'scope'), num(sk, 'power'), num(sk, 'hit', 100),
         num(sk, 'physical_rate'), num(sk, 'magical_rate'),
         flag(sk, 'affect_hp'), flag(sk, 'affect_sp'), flag(sk, 'absorb_damage')))
A('};')
A('#define NSKILLS %d' % (max(skill_list) + 1))
A('')
# --- enemies
A('typedef struct { const char *name; unsigned short spr; short hp, sp, atk, def, spi, agi;')
A('    unsigned short exp, gold; unsigned char drop_id, drop_prob; unsigned char crit; } enemy_def_t;')
enemy_list = sorted(enemies)
A('static const enemy_def_t enemy_db[%d] = {' % (max(enemy_list) + 1))
for eid in range(max(enemy_list) + 1):
    if eid not in enemies:
        A('  {0},'); continue
    e = enemies[eid]
    A('  { %s, %d, %d,%d,%d,%d,%d,%d, %d, %d, %d, %d, %d },'
      % (cstr(txt(e, 'name')), monster_ids.get(txt(e, 'battler_name'), 0xFFFF) & 0xFFFF,
         num(e, 'max_hp'), num(e, 'max_sp'), num(e, 'attack'), num(e, 'defense'),
         num(e, 'spirit'), num(e, 'agility'), num(e, 'exp'), num(e, 'gold'),
         num(e, 'drop_id'), num(e, 'drop_prob'), flag(e, 'critical_hit')))
A('};')
A('#define NENEMIES %d' % (max(enemy_list) + 1))
A('')
# --- troops
A('typedef struct { unsigned char enemy; short x, y; unsigned char hidden; } troop_member_t;')
A('typedef struct { const char *name; unsigned char n; const troop_member_t *m; } troop_def_t;')
troop_list = sorted(troops)
for tid in troop_list:
    ms = list(troops[tid].iter('TroopMember'))
    if not ms: continue
    A('static const troop_member_t trp%d[%d] = { %s };'
      % (tid, len(ms), ','.join('{%d,%d,%d,%d}' % (num(m, 'enemy_id'), num(m, 'x'), num(m, 'y'),
                                flag(m, 'invisible'))
                                for m in ms)))
A('static const troop_def_t troop_db[%d] = {' % (max(troop_list) + 1))
for tid in range(max(troop_list) + 1):
    ms = list(troops[tid].iter('TroopMember')) if tid in troops else []
    if not ms:
        A('  {0,0,0},'); continue
    A('  { %s, %d, trp%d },' % (cstr(txt(troops[tid], 'name')), len(ms), tid))
A('};')
A('#define NTROOPS %d' % (max(troop_list) + 1))
A('')
# --- terrain -> backdrop sprite
A('static const short terrain_bg[%d] = { %s };'
  % (max(terrains) + 1,
     ','.join(str(backdrop_ids.get(txt(terrains[t], 'background_name'), -1) if t in terrains else -1)
              for t in range(max(terrains) + 1))))
# --- terrain -> random encounter rate (percent; RM2K3 multiplies the odds)
A('static const unsigned short terrain_rate[%d] = { %s };'
  % (max(terrains) + 1,
     ','.join((terrains[t].findtext('encounter_rate') or '100').strip() if t in terrains else '100'
              for t in range(max(terrains) + 1))))
A('#define AST_OFF_ENCDIR   %du' % off_encdir)
A('#define AST_OFF_ENCTAB   %du' % off_enctab)
A('')
# --- vocabulary
tm = terms
def term(name, dflt=''):
    return cstr(txt(tm, name, dflt))
A('#define T_FIGHT   %s' % term('battle_fight', 'Fight'))
A('#define T_AUTO    %s' % term('battle_auto', 'Auto'))
A('#define T_ESCAPE  %s' % term('battle_escape', 'Escape'))
A('#define T_ATTACK  %s' % term('command_attack', 'Attack'))
A('#define T_DEFEND  %s' % term('command_defend', 'Defend'))
A('#define T_ITEM    %s' % term('command_item', 'Item'))
A('#define T_SKILL   %s' % term('command_skill', 'Skill'))
A('#define T_ITEMU   %s' % term('menu_item', 'Item'))
A('#define T_SKILLU  %s' % term('menu_skill', 'Skill'))
A('#define T_EQUIP   %s' % term('menu_equipment', 'Equip'))
A('#define T_SAVEM   %s' % term('menu_save', 'Save'))
A('#define T_QUITM   %s' % term('menu_quit', 'Quit'))
A('#define T_LEVEL   %s' % term('lvl_short', 'Lv'))
A('#define T_HP      %s' % term('hp_short', 'HP'))
A('#define T_SP      %s' % term('sp_short', 'MP'))
A('#define T_GOLD    %s' % term('gold', 'G'))
A('#define T_EXP     %s' % term('exp_short', 'EXP'))
A('#define T_VICTORY %s' % term('victory', 'Victory!'))
A('#define T_DEFEAT  %s' % term('defeat', 'Defeated...'))
A('#define T_ESCFAIL %s' % term('escape_failure', 'Could not escape!'))
A('#define T_ESCOK   %s' % term('escape_success', 'Escaped!'))
A('')
tp = MT.find('TreeMap')
st = tp.find('start')[0] if (tp is not None and tp.find('start') is not None and len(tp.find('start'))) else None
A('#define START_MAP  %d' % num(st, 'party_map_id', 1))
A('#define START_X    %d' % num(st, 'party_x'))
A('#define START_Y    %d' % num(st, 'party_y'))
party0 = ints(system, 'party') if system is not None else [1]
A('#define PARTY0_N   %d' % len(party0))
A('static const unsigned char party0[%d] = { %s };'
  % (max(1, len(party0)), ','.join(str(x) for x in party0) or '1'))
A('#define GAME_TITLE %s' % 'Saint Seiya RPG - Asgard Chapter')
A('')
A('/* movies replaced by a still caption (370 MiB of AVI cannot fit a cart) */')
A('#define NMOVIES_SKIPPED %d' % len(movie_names))
A('#endif')

os.makedirs(SRC, exist_ok=True)
with open(os.path.join(SRC, 'assets_gen.h'), 'w') as f:
    f.write('\n'.join(H) + '\n')
print('  done')
