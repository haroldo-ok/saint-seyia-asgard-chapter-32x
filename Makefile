# Saint Seiya RPG - Asgard Chapter 32X
#
# Requires Chilly Willy's Sega devkit (viciious/32XDK release 20220418),
# liblcf's lcf2xml, and the original RPG Maker 2003 game folder (ASGARD_DIR).

SEGA     ?= /home/user/toolchains/opt/toolchains/sega
SHPREFIX ?= $(SEGA)/sh-elf/bin/sh-elf-
MDPREFIX ?= $(SEGA)/m68k-elf/bin/m68k-elf-

SHCC  := $(SHPREFIX)gcc
SHAS  := $(SHPREFIX)as
SHLD  := $(SHPREFIX)ld
SHOC  := $(SHPREFIX)objcopy
SHNM  := $(SHPREFIX)nm
SHSZ  := $(SHPREFIX)size
MDAS  := $(MDPREFIX)as
MDLD  := $(MDPREFIX)ld
MDOC  := $(MDPREFIX)objcopy

OBJDIR := obj
ROM    := rom/asgard.32x
ELF    := $(OBJDIR)/asgard.elf

ASGARD_DIR ?= /home/user/game_src/Saint Seiya RPG - Asgard Chapter
XML    ?= data-xml

SHCFLAGS := -m2 -mb -O2 -std=c11 -mtas -fomit-frame-pointer \
            -fno-asynchronous-unwind-tables -fno-unwind-tables \
            -fno-builtin -nostdlib -Wall -Wextra -Wno-unused-parameter $(EXTRA_CFLAGS) -Isrc -I$(OBJDIR)
SHLIBGCC := $(shell $(SHCC) -m2 -mb -print-libgcc-file-name)

CSRC := src/main.c src/video.c src/map.c src/interp.c src/msg.c src/pic.c \
        src/xlibc.c \
        src/weather.c src/party.c src/battle.c src/menu.c src/sound.c
COBJ := $(patsubst src/%.c,$(OBJDIR)/%.o,$(CSRC))

all: $(ROM)

# dump the original RPG Maker 2003 data to XML with liblcf's lcf2xml
LCF2XML ?= /home/user/toolchains/build-deps/liblcf/build/lcf2xml
convert-data:
	@test -d "$(ASGARD_DIR)" || { echo "set ASGARD_DIR to the game folder"; exit 1; }
	mkdir -p $(XML)
	cd "$(ASGARD_DIR)" && for f in RPG_RT.ldb RPG_RT.lmt Map*.lmu; do \
	    LD_LIBRARY_PATH=$(dir $(LCF2XML)) $(LCF2XML) "$$f" >/dev/null 2>&1 || echo "fail $$f"; done
	cp "$(ASGARD_DIR)"/*.edb "$(ASGARD_DIR)"/*.emt "$(ASGARD_DIR)"/*.emu $(XML)/
	rm -f "$(ASGARD_DIR)"/*.edb "$(ASGARD_DIR)"/*.emt "$(ASGARD_DIR)"/*.emu
	@ls $(XML) | wc -l

$(OBJDIR) rom:
	mkdir -p $@

# ---------------------------------------------------------- assets
assets: $(OBJDIR)/assets.bin
$(OBJDIR)/assets.bin src/assets_gen.h: tools/convert.py data-xml | $(OBJDIR)
	python3 tools/convert.py "$(ASGARD_DIR)" $(XML) $(OBJDIR) src

# ---------------------------------------------------------- 68000 side
$(OBJDIR)/m68k.o: src-md/m68k.s | $(OBJDIR)
	$(MDAS) -m68000 --register-prefix-optional -o $@ $<

$(OBJDIR)/m68k.bin: $(OBJDIR)/m68k.o
	$(MDLD) -T src-md/m68k.ld -o $(OBJDIR)/m68k.elf $<
	$(MDOC) -O binary $(OBJDIR)/m68k.elf $@

# ---------------------------------------------------------- SH2 side
$(OBJDIR)/crt0.o: src/crt0.s src/sega_startup.inc $(OBJDIR)/m68k.bin | $(OBJDIR)
	cp src/sega_startup.inc $(OBJDIR)/
	$(SHAS) --small -I src -I $(OBJDIR) -o $@ $<

$(OBJDIR)/assets.o: src/assets.s $(OBJDIR)/assets.bin | $(OBJDIR)
	$(SHAS) -o $@ $<

$(OBJDIR)/%.o: src/%.c src/*.h src/assets_gen.h | $(OBJDIR)
	$(SHCC) $(SHCFLAGS) -c $< -o $@

$(ELF): $(OBJDIR)/crt0.o $(COBJ) $(OBJDIR)/assets.o ldscripts/mars.ld
	$(SHLD) -T ldscripts/mars.ld -Map=$(OBJDIR)/asgard.map \
	    -o $@ $(OBJDIR)/crt0.o $(COBJ) $(OBJDIR)/assets.o $(SHLIBGCC)
	@$(SHSZ) $@
	@$(SHNM) $@ | grep -E "__bss_end|__data_start" || true

$(ROM): $(ELF) | rom
	$(SHOC) -O binary $< $@
	python3 tools/fixrom.py $@
	@ls -l $@

check: $(ROM)
	python3 tests/verify_rom.py $(ROM) $(ELF) --title "SAINT SEIYA" \
	    --marker "PRESS START" --marker "SaGa" --marker "Asgard"
	$(MAKE) -C tests run

clean:
	rm -rf $(OBJDIR) rom/*.32x

.PHONY: all clean check assets convert-data
