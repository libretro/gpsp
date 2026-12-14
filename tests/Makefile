
ARMV8PFX=/opt/buildroot-armv8el-uclibc/bin/aarch64-buildroot-linux-uclibc
MIPS32PFX=/opt/buildroot-mipsel32-o32-uclibc/bin/mipsel-buildroot-linux-uclibc

all:
	gcc -o arm64gen arm64gen.c -ggdb -I../arm/
	./arm64gen > bytecode.bin
	$(ARMV8PFX)-as -o bytecoderef.o arm64gen.S
	$(ARMV8PFX)-objcopy -O binary bytecoderef.o bytecoderef.bin
	@ cmp bytecoderef.bin bytecode.bin || echo "Bytecode mismatch"
	@ cmp bytecoderef.bin bytecode.bin && echo "Test passed!"
	gcc -o mipsgen mipsgen.c -ggdb -I../mips/
	./mipsgen > bytecode.bin
	$(MIPS32PFX)-as -EL -o bytecoderef.o mipsgen.S
	$(MIPS32PFX)-objcopy -j .text -O binary bytecoderef.o bytecoderef.bin
	@ cmp bytecoderef.bin bytecode.bin || echo "Bytecode mismatch"
	@ cmp bytecoderef.bin bytecode.bin && echo "Test passed!"



# Core RTC test against the C sources in Makefile.common.
# make rtc SANITIZE=address,undefined for a sanitizer run.
CORE_DIR := ..
include ../Makefile.common

RTC_CC      ?= gcc
RTC_CFLAGS  := -O1 -g -DHAVE_STDINT_H -DHAVE_INTTYPES_H -D__LIBRETRO__ \
               -DINLINE=inline -Wall
RTC_MODES   := cal sys nocal oldstate crafted state
LINK_MODES  := bus bus_shared serial_fix sio_multi sio_normal sio_gpio sio_topo sio_state core_lifecycle rfu_bus rfu_state
ifneq ($(SANITIZE),)
RTC_CFLAGS  += -fsanitize=$(SANITIZE) -fno-sanitize-recover=all
endif

rtc_test: rtc_test.c $(SOURCES_C) $(SOURCES_CC) $(SOURCES_ASM)
	$(RTC_CC) $(RTC_CFLAGS) $(INCFLAGS) -o $@ $^ -lm

rtc: rtc_test
	@for m in $(RTC_MODES); do echo "== $$m"; ./rtc_test $$m || exit 1; done

link_test: link_test.c $(SOURCES_C) $(SOURCES_CC) $(SOURCES_ASM)
	$(RTC_CC) $(RTC_CFLAGS) $(INCFLAGS) -Wl,--wrap=write_siocnt -Wl,--wrap=update_gba -o $@ $^ -lm

link: link_test
	@for m in $(LINK_MODES); do echo "== $$m"; ./link_test $$m || exit 1; done

clean_link:
	rm -f link_test link_test.exe

.PHONY: rtc link clean_link
