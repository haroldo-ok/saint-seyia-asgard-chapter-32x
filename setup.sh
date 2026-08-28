#!/bin/sh
# Re-create the build environment for the Raintown Slickers 32X port.
#   - Chilly Willy's 32XDK (sh-elf + m68k-elf GCC 12.1) in /opt/toolchains/sega
#   - liblcf's lcf2xml (to dump the RPG Maker 2000 data as XML)
#   - PicoDrive's libretro core (for tests/)
set -e
GENDEV=${GENDEV:-/opt/toolchains/sega}
WORK=${WORK:-/tmp/rt32x-setup}
mkdir -p "$WORK"

if [ ! -x "$GENDEV/sh-elf/bin/sh-elf-gcc" ]; then
    echo "== installing 32XDK toolchain"
    cd "$WORK"
    curl -LO https://github.com/viciious/32XDK/releases/download/20220418/chillys-sega-devkit-20220418-opt.tar.zst
    if command -v zstd >/dev/null; then
        sudo tar --zstd -xf chillys-sega-devkit-20220418-opt.tar.zst -C /
    else
        python3 -c "import zstandard,sys" 2>/dev/null || pip install zstandard
        python3 - <<'PY'
import zstandard
d = zstandard.ZstdDecompressor()
with open('chillys-sega-devkit-20220418-opt.tar.zst','rb') as f, open('devkit.tar','wb') as o:
    d.copy_stream(f, o)
PY
        sudo tar -xf devkit.tar -C /
        rm -f devkit.tar
    fi
fi
"$GENDEV/sh-elf/bin/sh-elf-gcc" --version | head -1

if ! command -v lcf2xml >/dev/null && [ ! -x "$WORK/liblcf/build/lcf2xml" ]; then
    echo "== building liblcf (lcf2xml)"
    cd "$WORK"
    [ -d liblcf ] || git clone --depth 1 https://github.com/EasyRPG/liblcf.git
    cd liblcf
    cmake -B build -DCMAKE_BUILD_TYPE=Release -DLIBLCF_UPDATE_MIMEDB=OFF
    cmake --build build -j"$(nproc)"
fi

if [ ! -f tests/emu/picodrive_libretro.so ]; then
    echo "== building PicoDrive (libretro)"
    cd "$WORK"
    [ -d picodrive ] || git clone --depth 1 --recurse-submodules https://github.com/libretro/picodrive.git
    make -C picodrive -f Makefile.libretro platform=unix -j"$(nproc)"
    mkdir -p "$OLDPWD/tests/emu"
    cp picodrive/picodrive_libretro.so "$OLDPWD/tests/emu/"
fi

echo "setup complete - now: export RS_DIR=/path/to/RaintownSlickers && make convert-data && make"
