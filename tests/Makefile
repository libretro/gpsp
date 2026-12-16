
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

TEST_CC     ?= gcc
RTC_CC      ?= $(TEST_CC)
TEST_CFLAGS := -O1 -g -DHAVE_STDINT_H -DHAVE_INTTYPES_H -D__LIBRETRO__ \
               -DINLINE=inline -Wall
RTC_MODES   := cal sys nocal oldstate crafted state
ifneq ($(SANITIZE),)
TEST_CFLAGS += -fsanitize=$(SANITIZE) -fno-sanitize-recover=all
endif

rtc_test: rtc_test.c $(SOURCES_C) $(SOURCES_CC) $(SOURCES_ASM)
	$(RTC_CC) $(TEST_CFLAGS) $(INCFLAGS) -o $@ $^ -lm

savestate_test: savestate_test.c $(SOURCES_C) $(SOURCES_CC) $(SOURCES_ASM)
	$(TEST_CC) $(TEST_CFLAGS) $(INCFLAGS) -o $@ $^ -lm

rtc: rtc_test
	@for m in $(RTC_MODES); do echo "== $$m"; ./rtc_test $$m || exit 1; done

savestate: savestate_test
	./savestate_test

.PHONY: rtc savestate
