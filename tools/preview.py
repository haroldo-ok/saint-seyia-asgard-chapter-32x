#!/usr/bin/env python3
"""Desktop oracle: render a map (or a sprite) straight out of assets.bin.

Proves the converter's tile atlas / map layers / palette are right before any
of it is trusted on the 32X.

usage: preview.py <assets.bin> map <index> <out.png>
       preview.py <assets.bin> sprite <index> <out.png>
"""
import sys, struct
from PIL import Image

blob = open(sys.argv[1], 'rb').read()
(off_pal, off_tiles, ntiles, off_sprpx, off_sprdir, nsprites, off_font,
 off_adv, off_code, off_mapdir, nmaps, off_common) = struct.unpack_from('>12I', blob, 8)

pal = []
for i in range(256):
    v = struct.unpack_from('>H', blob, off_pal + i * 2)[0]
    r = (v & 31) << 3; g = ((v >> 5) & 31) << 3; b = ((v >> 10) & 31) << 3
    pal += [r, g, b]

mode = sys.argv[2]
idx = int(sys.argv[3])
out = sys.argv[4]

if mode == 'sprite':
    o, w, h = struct.unpack_from('>IHH', blob, off_sprdir + idx * 8)
    im = Image.frombytes('P', (w, h), blob[off_sprpx + o: off_sprpx + o + w * h])
    im.putpalette(pal)
    im.convert('RGB').save(out)
    print('sprite %d: %dx%d -> %s' % (idx, w, h, out))
    sys.exit()

base, rec = struct.unpack_from('>II', blob, off_mapdir + idx * 8)
w, h, nev, csid = struct.unpack_from('>4H', blob, rec)
o_lo, o_up, o_pa, o_te, o_ev, o_pg = struct.unpack_from('>6I', blob, rec + 8)
print('map %d: %dx%d, %d events, chipset %d' % (idx, w, h, nev, csid))

img = Image.new('P', (w * 16, h * 16))
img.putpalette(pal)
px = img.load()
for layer, off in ((0, o_lo), (1, o_up)):
    for y in range(h):
        for x in range(w):
            t = struct.unpack_from('>H', blob, base + off + (y * w + x) * 2)[0]
            if t == 0 and layer: continue
            tp = off_tiles + t * 256
            for ty in range(16):
                for tx in range(16):
                    v = blob[tp + ty * 16 + tx]
                    if layer and v == 0: continue
                    px[x * 16 + tx, y * 16 + ty] = v
img.convert('RGB').save(out)

# passability map as a sanity overlay
rgb = img.convert('RGB'); p = rgb.load()
for y in range(h):
    for x in range(w):
        pv = blob[base + o_pa + y * w + x]
        if (pv & 0x0F) == 0:
            for ty in range(0, 16, 4):
                for tx in range(0, 16, 4):
                    p[x * 16 + tx, y * 16 + ty] = (255, 0, 255)
rgb.save(out.replace('.png', '_pass.png'))
print('wrote %s' % out)
