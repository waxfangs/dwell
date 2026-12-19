.RECIPEPREFIX = >
CC     ?= gcc
CFLAGS ?= -O2
CFLAGS += -Wall -std=gnu99
# the Brick's chip
ifeq ($(shell uname -m),aarch64)
CFLAGS += -mcpu=cortex-a53
endif

CORE = dsp.c wav.c log.c
UI   = ui.c draw.c
SRC  = main.c audio.c battery.c platform.c $(CORE) $(UI)
HDR  = $(wildcard *.h)

dwell: $(SRC) $(HDR)
> $(CC) $(CFLAGS) $(shell sdl2-config --cflags) -o $@ $(SRC) $(shell sdl2-config --libs) -lm -lpthread

# the Brick Pro's own system: copy the Apps folder onto the SD card
trimui: dwell
> rm -rf dist && mkdir -p dist/Apps/DWELL/sounds dist/Apps/DWELL/stretched
> cp dwell README.txt trimui/launch.sh trimui/config.json trimui/icon.png trimui/controls.cfg dist/Apps/DWELL/
> cp test/demo/*.wav dist/Apps/DWELL/sounds/
> chmod +x dist/Apps/DWELL/dwell dist/Apps/DWELL/launch.sh

# PC-only: the stretcher by itself: pitch, level, clicks, gaps, window changes, freeze, recording
sim: test/dsp_test.c test/shots.c $(CORE) $(UI) $(HDR)
> $(CC) $(CFLAGS) -o dsp_test test/dsp_test.c dsp.c log.c -lm -lpthread && ./dsp_test
> $(CC) $(CFLAGS) -o session test/shots.c ui.c dsp.c wav.c log.c draw.c -lm -lpthread && ./session shots

# PC-only: the real main.c compiled against a pretend SDL (it has to build; the screens are in sim)
check: main.c $(HDR) test/sdl/SDL.h
> $(CC) $(CFLAGS) -Itest/sdl -fsyntax-only main.c audio.c

clean:
> rm -rf dwell dist dsp_test session shots

.PHONY: trimui clean sim check
