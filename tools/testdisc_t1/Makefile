# Test disc T1 (README_T1.txt): make -> build/t1_cd.cue and build/t1_cd.bin
# Needs the v810-gcc 4.9.4 toolchain (V810GCC), libpcfx built into it (LIBPCFX)
# and pcfxtools (bincat, pcfx-cdlink), as the GhostWing FX workspace has them.
V810GCC ?= /home/claude/fx/v810-gcc/v810-gcc
PCFXTOOLS ?= /home/claude/fx/pcfxtools
LIBPCFX ?= /home/claude/fx/libpcfx
PREFIX  = $(V810GCC)/bin/v810
CFLAGS  = -I$(V810GCC)/include -I$(V810GCC)/v810/include -I$(LIBPCFX)/include -Ibuild -O2 -Wall -std=gnu99 -mv810 -msda=256 -mprolog-function
LDFLAGS = -T$(LIBPCFX)/ldscripts/v810.x -L$(V810GCC)/lib -L$(V810GCC)/v810/lib -L$(LIBPCFX) \
          -L$(V810GCC)/lib/gcc/v810/4.9.4 $(V810GCC)/v810/lib/crt0.o
LIBS    = -leris -lc -lsim -lgcc

all: build/t1_cd.cue

build/frames.h: tools/mkframes.py tools/rbenc.py
	mkdir -p build
	python3 tools/mkframes.py $@

build/main.o: src/main.c build/frames.h
	$(PREFIX)-gcc $(CFLAGS) -c $< -o $@

build/t1.elf: build/main.o
	$(PREFIX)-ld $(LDFLAGS) $< $(LIBS) -o $@ -Map build/t1.map

build/t1.bin: build/t1.elf
	$(PREFIX)-objcopy -O binary $< $@

build/t1_cd.cue: build/t1.bin cdlink.txt
	cd build && $(PCFXTOOLS)/bincat out.bin lbas.h t1.bin && $(PCFXTOOLS)/pcfx-cdlink ../cdlink.txt t1_cd

clean:
	rm -rf build
