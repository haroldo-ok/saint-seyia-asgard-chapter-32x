#!/usr/bin/env python3
"""Walk the compiled RM2K3 command stream in obj/assets.bin.

    python3 tools/dump_code.py <off> [end_off]

Offsets are relative to the code blob (as printed by the debug overlay /
decode_ring, e.g. +233924). Record layout: u16 code, u8 indent, u8 nparams,
u16 slen, s16 params[nparams], char str[slen], NUL, pad to 2.
Terminator: code 0xFFFF (6 bytes).
"""
import sys, struct, re

AST_MARKS = {}

def load():
    blob = open('obj/assets.bin', 'rb').read()
    # find the code-blob base: assets_gen.h has AST_OFF_CODE as a decimal/hex
    hdr = open('src/assets_gen.h').read()
    m = re.search(r'#define\s+AST_OFF_CODE\s+(\d+)', hdr)
    code_off = int(m.group(1))
    return blob, code_off

def main():
    start = int(sys.argv[1])
    end = int(sys.argv[2]) if len(sys.argv) > 2 else start + 1024
    blob, code_off = load()
    off = start
    while off < end:
        p = code_off + off
        code, indent, nparams, slen = struct.unpack_from('>HBBH', blob, p)
        if code == 0xFFFF:
            print(f'+{off}: TERM')
            break
        params = struct.unpack_from(f'>{nparams}h', blob, p + 6) if nparams else ()
        s = blob[p + 6 + 2 * nparams: p + 6 + 2 * nparams + slen]
        try:
            txt = s.decode('latin-1')
        except Exception:
            txt = repr(s)
        sz = (8 + 2 * nparams + slen) & ~1
        ptxt = f' params={list(params)}' if params else ''
        ttxt = f' str="{txt}"' if slen else ''
        print(f'+{off}: code={code} ind={indent}{ptxt}{ttxt}  (sz={sz})')
        off += sz

if __name__ == '__main__':
    main()
