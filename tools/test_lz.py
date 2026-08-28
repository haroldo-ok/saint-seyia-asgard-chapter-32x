import sys, random, time
sys.path.insert(0, 'tools')
# import lz_encode without running the whole converter
import importlib.util
spec = importlib.util.spec_from_file_location("conv", "tools/convert.py")
# can't exec whole module (it runs main); instead copy the function via exec of the def block
src = open('tools/convert.py').read()
start = src.index('def lz_encode')
end = src.index('LZ_MAGIC')
ns = {}
exec(src[start:end], ns)
lz_encode = ns['lz_encode']

def lz_decode(blob, usize):
    out = bytearray()
    i = 0
    while len(out) < usize:
        flags = blob[i]; i += 1
        for b in range(8):
            if len(out) >= usize: break
            if flags & (1 << b):
                out.append(blob[i]); i += 1
            else:
                off = (blob[i] << 4) | (blob[i+1] >> 4)
                ln = (blob[i+1] & 15) + 3
                i += 2
                p = len(out) - off
                for k in range(ln):
                    out.append(out[p + k])
    return bytes(out)

random.seed(42)
t0 = time.time()
# test 1: all zeros (big pictures are mostly transparent)
d = bytes(76800)
e = lz_encode(d)
assert lz_decode(e, len(d)) == d, "zeros roundtrip FAILED"
print("zeros: %d -> %d bytes" % (len(d), len(e)))
# test 2: random
d = bytes(random.randrange(256) for _ in range(20000))
e = lz_encode(d)
assert lz_decode(e, len(d)) == d, "random roundtrip FAILED"
print("random: %d -> %d bytes" % (len(d), len(e)))
# test 3: mixed realistic (mostly zero with random blobs)
buf = bytearray(76800)
for _ in range(300):
    p = random.randrange(76800 - 40)
    buf[p:p+20] = bytes(random.randrange(1, 60) for _ in range(20))
d = bytes(buf)
t1 = time.time()
e = lz_encode(d)
t2 = time.time()
assert lz_decode(e, len(d)) == d, "mixed roundtrip FAILED"
print("mixed: %d -> %d bytes (encode %.2fs)" % (len(d), len(e), t2 - t1))
# test 4: worst-case timing on 256x300 area of noise
d = b''.join(bytes(random.randrange(256) for _ in range(256)) for _ in range(300))
t1 = time.time()
e = lz_encode(d)
t2 = time.time()
assert lz_decode(e, len(d)) == d, "noise roundtrip FAILED"
print("noise 76800: %d bytes (encode %.2fs)" % (len(e), t2 - t1))
print("ALL LZ TESTS PASS (total %.1fs)" % (time.time() - t0))
