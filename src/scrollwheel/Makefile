# os9lives -- Scroll Wheel, a 68k INIT for the Extensions folder.
# Invoked from the top-level Makefile.

RETRO68 ?= $(CURDIR)/../../toolchain/Retro68-build/toolchain
BUILD   ?= $(CURDIR)/../../build

GCC     := $(RETRO68)/bin/m68k-apple-macos-gcc
REZ     := $(RETRO68)/bin/Rez
RINC    := $(RETRO68)/RIncludes

NAME    := Scroll-Wheel
CFLAGS  := -Wall -Wextra -Os -Wno-array-bounds

.PHONY: all clean
all: $(BUILD)/$(NAME).bin

$(BUILD)/$(NAME).flt: scrollwheel.c
	@mkdir -p $(BUILD)
	$(GCC) $(CFLAGS) -o $@ $< -Wl,--mac-flat

$(BUILD)/$(NAME).bin: $(BUILD)/$(NAME).flt scrollwheel.r
	sed 's|SCROLLWHEEL_FLT|$(BUILD)/$(NAME).flt|' scrollwheel.r > $(BUILD)/$(NAME).r
	$(REZ) -I $(RINC) $(BUILD)/$(NAME).r -o $@ -t INIT -c 'o9sw'
	python3 ../../scripts/macbin-rename.py $@ "os9lives Scroll Wheel"
	@echo "built $@"

clean:
	rm -f $(BUILD)/$(NAME).flt $(BUILD)/$(NAME).bin $(BUILD)/$(NAME).r
