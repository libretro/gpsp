# Puts ../source/multiboot.s into ../open_gba_bios.bin. Only needed after a
# change to that file, and it needs only binutils for ARM: the cores embed
# open_gba_bios.bin as it is.
#
#   make          writes ../open_gba_bios.bin
#   make check    says whether it is up to date
#
# A build of the whole BIOS (../Makefile) has MultiBoot from the same source.

CROSS ?= arm-none-eabi-

all: bios.bin
	cp bios.bin ../open_gba_bios.bin

check: bios.bin
	cmp bios.bin ../open_gba_bios.bin

bios.bin: splice.s ../source/multiboot.s ../open_gba_bios.bin
	$(CROSS)as -march=armv4t -o bios.o splice.s
	$(CROSS)ld -Ttext=0 -o bios.elf bios.o
	$(CROSS)objcopy -O binary -j .text bios.elf $@

clean:
	rm -f bios.o bios.elf bios.bin

.PHONY: all check clean
