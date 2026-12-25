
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

# The CPU and link tests also run their programs on a dynarec when one is selected:
# make cpu HAVE_DYNAREC=1 CPU_ARCH=<x86_32|arm|arm64|mips>, with TEST_CC
# and TEST_RUN naming the cross compiler and the emulator to run it under.
CPU_CFLAGS  := $(TEST_CFLAGS) -DMMAP_JIT_CACHE
ifeq ($(HAVE_DYNAREC), 1)
CPU_CFLAGS  += -DHAVE_DYNAREC
endif
ifeq ($(CPU_ARCH), arm)
CPU_CFLAGS  += -DARM_ARCH
else ifeq ($(CPU_ARCH), arm64)
CPU_CFLAGS  += -DARM64_ARCH
else ifeq ($(CPU_ARCH), mips)
CPU_CFLAGS  += -DMIPS_ARCH
else ifeq ($(CPU_ARCH), x86_32)
CPU_CFLAGS  += -DX86_ARCH
endif

rtc_test: rtc_test.c $(SOURCES_C) $(SOURCES_CC) $(SOURCES_ASM)
	$(RTC_CC) $(TEST_CFLAGS) $(INCFLAGS) -o $@ $^ -lm

savestate_test: savestate_test.c $(SOURCES_C) $(SOURCES_CC) $(SOURCES_ASM)
	$(TEST_CC) $(TEST_CFLAGS) $(INCFLAGS) -o $@ $^ -lm

cpu_test: cpu_test.c $(SOURCES_C) $(SOURCES_CC) $(SOURCES_ASM)
	$(TEST_CC) $(CPU_CFLAGS) $(INCFLAGS) -o $@ $^ -lm

link_test: link_test.c $(SOURCES_C) $(SOURCES_CC) $(SOURCES_ASM)
	$(TEST_CC) $(CPU_CFLAGS) $(INCFLAGS) -o $@ $^ -lm

proto_test: proto_test.c $(CORE_DIR)/serial_proto.c
	$(TEST_CC) $(TEST_CFLAGS) $(INCFLAGS) -o $@ $^

video_test: video_test.c $(CORE_DIR)/video.c
	$(TEST_CC) $(TEST_CFLAGS) $(INCFLAGS) -o $@ $^

rtc: rtc_test
	@for m in $(RTC_MODES); do echo "== $$m"; ./rtc_test $$m || exit 1; done

savestate: savestate_test
	./savestate_test

cpu: cpu_test
	$(TEST_RUN) ./cpu_test

link: link_test
	$(TEST_RUN) ./link_test

proto: proto_test
	$(TEST_RUN) ./proto_test

video: video_test
	$(TEST_RUN) ./video_test

.PHONY: rtc savestate cpu link proto video
