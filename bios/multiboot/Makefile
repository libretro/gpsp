# Rebuilds the MultiBoot block and bakes it into ../open_gba_bios.bin.
# Developer-only tool; normal gpSP builds embed ../open_gba_bios.bin directly.
#
# Usage:
#   make                   (auto-selects clang + ld.lld, or arm-none-eabi-gcc)
#   make TOOLCHAIN=llvm    (clang --target=arm-none-eabi + ld.lld)
#   make TOOLCHAIN=gcc     (arm-none-eabi-gcc; override prefix via CROSS=...)

HAS_LLVM := $(shell command -v clang >/dev/null 2>&1 && \
                    command -v ld.lld >/dev/null 2>&1 && \
                    command -v llvm-objcopy >/dev/null 2>&1 && \
                    command -v llvm-nm >/dev/null 2>&1 && echo 1)

ifneq ($(origin CROSS),undefined)
TOOLCHAIN ?= gcc
endif
TOOLCHAIN ?= $(if $(HAS_LLVM),llvm,gcc)
CROSS ?= arm-none-eabi-

CFLAGS = -marm -mcpu=arm7tdmi -Os -ffreestanding -fno-builtin -fno-pic \
         -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra

ifeq ($(TOOLCHAIN),llvm)
CC      = clang --target=arm-none-eabi
LD      = ld.lld
OBJCOPY = llvm-objcopy
NM      = llvm-nm
else
CC      = $(CROSS)gcc
LD      = $(CROSS)ld
OBJCOPY = $(CROSS)objcopy
NM      = $(CROSS)nm
endif

.DELETE_ON_ERROR:
.PHONY: all clean

all: ../open_gba_bios.bin

multiboot.o: multiboot.c
	$(CC) $(CFLAGS) -c -o $@ $<

multiboot.elf: multiboot.o multiboot.ld
	$(LD) -T multiboot.ld -o $@ multiboot.o

multiboot.bin: multiboot.elf
	$(OBJCOPY) -O binary -j .text $< $@

entry.txt: multiboot.elf
	$(NM) $< | sed -n 's/^\([0-9a-fA-F]*\) T swi_MultiBoot$$/\1/p' > $@
	$(NM) $< | sed -n 's/^\([0-9a-fA-F]*\) T bios_BootHook$$/\1/p' >> $@

../open_gba_bios.bin: multiboot.bin entry.txt patch_bios.py
	python3 patch_bios.py $@ multiboot.bin $$(cat entry.txt)

clean:
	rm -f multiboot.o multiboot.elf multiboot.bin entry.txt
