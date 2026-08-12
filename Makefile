# SkyRoads SMS (FMV port) -----------------------------------------------
# Code lives in the fixed first 32 KiB (banks 0/1). The pre-rendered video
# (tile dictionary + per-position deltas) is a raw blob spliced into ROM
# banks 2.. by tools/mkrom.py, and paged into 0x8000-0xBFFF at run time.
DEVKIT  ?= $(HOME)/.devkitsms
PROG    ?= skyroads
OUT     ?= release

CC      := sdcc
CFLAGS  := -mz80 -I$(DEVKIT)/include -Igen -Isrc \
           --peep-file $(DEVKIT)/include/peep-rules.txt \
           --max-allocs-per-node 20000
LDFLAGS := -mz80 --no-std-crt0 --data-loc 0xC000

OBJS    := main.rel sfx.rel menu.rel \
           video_data.rel menu_data.rel

# Where the reverse-engineered SkyRoads core lives (used only to regenerate
# the video from the original data files; not needed to build the ROM).
SR      ?= ../skyroads-32x
LEVEL   ?= 1
LEVELS  ?= 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16
SRCORE  := $(SR)/src/core/assets.c $(SR)/src/core/render.c $(SR)/src/core/play.c \
           $(SR)/src/core/gfx.c $(SR)/src/core/lzs.c $(SR)/src/core/tables.c

all: $(OUT)/$(PROG).sms

# --- regenerating the video (optional; gen/ is shipped pre-built) ---------
# Needs the freeware data files: bash tools/fetch_gamedata.sh
build/dump_road2: tools/dump_road2.c
	@mkdir -p build
	gcc -O2 -w -o $@ $< $(SRCORE)

build/ref_trace: tools/ref_trace.c
	@mkdir -p build
	gcc -O2 -w -o $@ $< $(SRCORE)

# NOTE: gen/ is shipped pre-built, so the ROM builds with no external deps.
# `make video` regenerates it (needs $(SR) checked out + gamedata/ fetched).
# Regenerate the whole 30-level video from the original game data.
# Needs $(SR) checked out and gamedata/ fetched; takes ~5 minutes.
# Regenerate the menu art.
menu:
	python3 tools/make_menu.py gamedata gen

video: build/dump_road2
	@mkdir -p lv
	./build/dump_road2 gamedata 1 lv/l01.win >/dev/null
	python3 tools/encode_all.py --keepbg $(LEVELS)
	@rm -f lv/l01.win

# Score the encoded stream for one level against the ideal render.
verify: build/dump_road2
	@mkdir -p lv shots
	python3 tools/verify_all.py $(LEVEL)

main.rel: src/main.c gen/video_data.h src/sfx.h src/menu.h
	$(CC) $(CFLAGS) -c $< -o $@

menu.rel: src/menu.c src/menu.h gen/menu_data.h gen/video_data.h
	$(CC) $(CFLAGS) -c $< -o $@

menu_data.rel: gen/menu_data.c gen/menu_data.h
	$(CC) $(CFLAGS) -c $< -o $@

sfx.rel: src/sfx.c src/sfx.h
	$(CC) $(CFLAGS) -c $< -o $@

video_data.rel: gen/video_data.c gen/video_data.h
	$(CC) $(CFLAGS) -c $< -o $@

# The bundled SMSlib.lib predates SDCC's ABI marker, so the linker emits
# "Conflicting sdcc options" warnings and exits non-zero even on a good
# link (the header still declares __sdcccall(1) per function). Treat only
# undefined symbols / a missing .ihx as a real failure.
$(PROG).ihx: $(OBJS)
	@$(CC) -o $@ $(LDFLAGS) $(DEVKIT)/lib/crt0_sms.rel $(OBJS) \
	      $(DEVKIT)/lib/SMSlib.lib > link.log 2>&1 || true
	@grep -v "Conflicting sdcc options" link.log | grep -v '^   "' | \
	   grep . && echo "--- link warnings above ---" || true
	@if grep -q "Undefined Global" link.log; then \
	   echo "LINK FAILED: undefined symbols"; grep "Undefined" link.log; \
	   exit 1; fi
	@test -s $@ || { echo "LINK FAILED: no $@"; exit 1; }

# base ROM (code only, 32 KiB) then splice the data banks in
$(OUT)/$(PROG).sms: $(PROG).ihx | gen/bank_data.bin
	@mkdir -p $(OUT)
	ihx2sms $(PROG).ihx $(PROG)_code.sms
	python3 tools/mkrom.py $(PROG)_code.sms gen/bank_data.bin $@
	@cp $(PROG).noi $(OUT)/ 2>/dev/null || true

playtest: $(OUT)/$(PROG).sms
	smstest $(OUT)/$(PROG).sms tests/playtest.txt

clean:
	rm -f *.rel *.ihx *.sym *.lst *.map *.noi *.lk *.asm *.rst *_code.sms

.PHONY: all clean playtest video verify menu
