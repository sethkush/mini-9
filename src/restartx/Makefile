# os9lives -- Restart in Mac OS X, an application.
# Invoked from the top-level Makefile.

RETRO68 ?= $(CURDIR)/../../toolchain/Retro68-build/toolchain
BUILD   ?= $(CURDIR)/../../build

PPCGCC  := $(RETRO68)/bin/powerpc-apple-macos-gcc
MAKEPEF := $(RETRO68)/bin/MakePEF
REZ     := $(RETRO68)/bin/Rez
RINC    := $(RETRO68)/powerpc-apple-macos/RIncludes

NAME    := Restart-in-Mac-OS-X
CFLAGS  := -Wno-scalar-storage-order -Wall -Wextra -Wno-pointer-sign -O1
LIBS    := -lInterfaceLib -lAppearanceLib
SRCS    := restartx.c

.PHONY: all clean

all: $(BUILD)/$(NAME).bin

$(BUILD)/$(NAME).xcoff: $(SRCS) 
	@mkdir -p $(BUILD)
	$(PPCGCC) $(CFLAGS) -o $@ $(SRCS) $(LIBS)

$(BUILD)/$(NAME).pef: $(BUILD)/$(NAME).xcoff
	$(MAKEPEF) $< -o $@

# The icon: the Aqua Apple from Tiger's login window, converted by
# scripts/png2icons.py into $(BUILD)/restartx-icons.r (not in the repository).
$(BUILD)/$(NAME).bin: $(BUILD)/$(NAME).pef restartx.r $(BUILD)/restartx-icons.r
	$(REZ) -I $(RINC) -I $(BUILD) restartx.r -o $@ --cc $(BUILD)/$(NAME).APPL \
	  -t APPL -c 'o9rx' --data $<
	python3 ../../scripts/macbin-rename.py $@ "Restart in Mac OS X" bundle
	@echo "built $@"

clean:
	rm -f $(BUILD)/$(NAME).xcoff $(BUILD)/$(NAME).pef $(BUILD)/$(NAME).bin $(BUILD)/$(NAME).APPL
