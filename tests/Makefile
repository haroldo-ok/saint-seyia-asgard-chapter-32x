# Raintown Slickers 32X - test harness build + run
PICODIR ?= /tmp/picodrive
CORE    ?= emu/picodrive_libretro.so
ROM     ?= ../rom/asgard.32x

CC      ?= cc
CFLAGS  += -O2 -std=c11 -Wall

all: harness

harness: harness.c
	$(CC) $(CFLAGS) -o $@ $< -ldl -lm

emu/picodrive_libretro.so:
	@echo "Build PicoDrive first:"; \
	 echo "  git clone --depth 1 --recurse-submodules https://github.com/libretro/picodrive.git"; \
	 echo "  make -C picodrive -f Makefile.libretro platform=unix -j\$$(nproc)"; \
	 echo "  mkdir -p tests/emu && cp picodrive/picodrive_libretro.so tests/emu/"; \
	 exit 1

run: harness emu/picodrive_libretro.so
	python3 run_tests.py

clean:
	rm -f harness
	rm -rf out

.PHONY: all run clean
