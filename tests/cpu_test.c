/* CPU regression test: a mock frontend runs small synthetic programs and
 * checks the words they leave at the start of EWRAM (or two pixels of the
 * last frame), once on the interpreter and once on the dynarec the test
 * was built with.
 *
 *   make -C tests cpu
 *   make -C tests cpu HAVE_DYNAREC=1 CPU_ARCH=arm \
 *        TEST_CC=arm-linux-gnueabihf-gcc \
 *        TEST_RUN="qemu-arm-static -L /usr/arm-linux-gnueabihf"
 *
 * Each program is ARMv4T machine code placed at 0x080000C0, entered in
 * ARM state; its source is in the comment above it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "libretro.h"
#ifndef _WIN32
#include <signal.h>
#include <unistd.h>
#endif

typedef unsigned int u32;

#define ROM_PATH "cpu_test.gba"

/* A PUSH whose stack pointer is in an ignored region runs the
 * instruction after it.
 *
 *   mov r0, #0x1F;  msr cpsr_c, r0;  ldr sp, =0x03007F00
 *   adr r0, t + 1;  bx r0
 * .thumb
 * t: mov r4, #0;  mov r5, #0;  mov r6, sp
 *   ldr r0, =0x09000100;  mov sp, r0;  push {r0, lr}
 *   add r4, #1;  add r4, #1
 *   ldr r0, =0x00000100;  mov sp, r0;  push {lr}
 *   add r5, #1;  add r5, #1
 *   mov sp, r6;  ldr r1, =0x02000000
 *   str r4, [r1];  str r5, [r1, #4]
 * 1: b 1b */
static const u32 code_store_ignore[] = {
   0xe3a0001f, 0xe121f000, 0xe59fd028, 0xe28f0001, 0xe12fff10, 0x25002400,
   0x4808466e, 0xb5014685, 0x34013401, 0x46854806, 0x3501b500, 0x46b53501,
   0x600c4904, 0xe7fe604d, 0x03007f00, 0x09000100, 0x00000100, 0x02000000,
};

/* The flags survive a direct branch, which is where a block checks its
 * cycle budget. Word 0 counts wrong flags, word 1 counts passes. The
 * _irq variants run with the V-blank and H-blank interrupts enabled, so
 * the budget check also enters and leaves an interrupt.
 *
 *   (IRQ and SYS stacks; r5 = 0x02000000, r4 = 0, r7 = 0)
 *   (_irq: handler at 0x03007FFC, DISPSTAT = 0x18, IE = 3, IME = 1)
 * loop:
 *   cmp r6, r6;  b 1f
 * 1: addne r4, r4, #1;  addcc r4, r4, #1
 *   mov r0, #0;  subs r0, r0, #1;  b 2f
 * 2: addpl r4, r4, #1;  addcs r4, r4, #1
 *   add r7, r7, #1;  str r4, [r5];  str r7, [r5, #4];  b loop
 * handler:
 *   ldr r0, =0x04000200;  ldrh r1, [r0, #2];  strh r1, [r0, #2];  bx lr
 *
 * The Thumb variants use conditional branches around "add r4, #1". */
static const u32 code_flags_arm[] = {
   0xe3a00012, 0xe121f000, 0xe59fd05c, 0xe3a0001f, 0xe121f000, 0xe59fd054,
   0xe3a08402, 0xe1a05008, 0xe3a04000, 0xe3a07000, 0xe1560006, 0xeaffffff,
   0x12844001, 0x32844001, 0xe3a00000, 0xe2500001, 0xeaffffff, 0x52844001,
   0x22844001, 0xe2877001, 0xe5854000, 0xe5857004, 0xeafffff2, 0xe59f0010,
   0xe1d010b2, 0xe1c010b2, 0xe12fff1e, 0x03007fa0, 0x03007f00, 0x04000200,
};
static const u32 code_flags_thumb[] = {
   0xe3a00012, 0xe121f000, 0xe59fd054, 0xe3a0001f, 0xe121f000, 0xe59fd04c,
   0xe3a08402, 0xe1a05008, 0xe3a04000, 0xe3a07000, 0xe28f0001, 0xe12fff10,
   0xe7ff42b6, 0x3401d000, 0x3401d200, 0x38012000, 0xd400e7ff, 0xd3003401,
   0x37013401, 0x606f602c, 0x0000e7ee, 0xe59f0010, 0xe1d010b2, 0xe1c010b2,
   0xe12fff1e, 0x03007fa0, 0x03007f00, 0x04000200,
};
static const u32 code_flags_arm_irq[] = {
   0xe3a00012, 0xe121f000, 0xe59fd088, 0xe3a0001f, 0xe121f000, 0xe59fd080,
   0xe3a08402, 0xe1a05008, 0xe3a04000, 0xe3a07000, 0xe59f0070, 0xe28f1054,
   0xe5801000, 0xe3a00301, 0xe3a01018, 0xe1c010b4, 0xe59f005c, 0xe3a01003,
   0xe1c010b0, 0xe3a01001, 0xe1c010b8, 0xe1560006, 0xeaffffff, 0x12844001,
   0x32844001, 0xe3a00000, 0xe2500001, 0xeaffffff, 0x52844001, 0x22844001,
   0xe2877001, 0xe5854000, 0xe5857004, 0xeafffff2, 0xe59f0014, 0xe1d010b2,
   0xe1c010b2, 0xe12fff1e, 0x03007fa0, 0x03007f00, 0x03007ffc, 0x04000200,
};
static const u32 code_flags_thumb_irq[] = {
   0xe3a00012, 0xe121f000, 0xe59fd080, 0xe3a0001f, 0xe121f000, 0xe59fd078,
   0xe3a08402, 0xe1a05008, 0xe3a04000, 0xe3a07000, 0xe59f0068, 0xe28f104c,
   0xe5801000, 0xe3a00301, 0xe3a01018, 0xe1c010b4, 0xe59f0054, 0xe3a01003,
   0xe1c010b0, 0xe3a01001, 0xe1c010b8, 0xe28f0001, 0xe12fff10, 0xe7ff42b6,
   0x3401d000, 0x3401d200, 0x38012000, 0xd400e7ff, 0xd3003401, 0x37013401,
   0x606f602c, 0x0000e7ee, 0xe59f0014, 0xe1d010b2, 0xe1c010b2, 0xe12fff1e,
   0x03007fa0, 0x03007f00, 0x03007ffc, 0x04000200,
};

/* Indirect branches reach the current code of their target. Word 0 sums
 * the results of 8 calls to a Thumb function in IWRAM, then 8 more after
 * its first instruction is rewritten; word 1 sums 16 calls that alternate
 * between two ARM functions through a table.
 *
 *   ldr r4, =0x03000100;  (copy "mov r0, #5; bx lr" from fn to [r4])
 *   mov r5, #0;  mov r6, #8
 * 1: add r0, r4, #1;  mov lr, pc;  bx r0
 *   add r5, r5, r0;  subs r6, r6, #1;  bne 1b
 *   ldr r1, =0x2009;  strh r1, [r4]       (now "mov r0, #9")
 *   mov r6, #8
 * 2: (same loop);  str r5, [r8]
 *   mov r5, #0;  mov r6, #16
 * 3: and r0, r6, #1;  adr r1, tbl;  ldr r0, [r1, r0, lsl #2]
 *   mov lr, pc;  mov pc, r0
 *   add r5, r5, r0;  subs r6, r6, #1;  bne 3b
 *   str r5, [r8, #4]
 * 4: b 4b
 * fa: mov r0, #3;  bx lr
 * fb: mov r0, #7;  bx lr
 * tbl: .word fa, fb */
static const u32 code_indirect[] = {
   0xe3a0001f, 0xe121f000, 0xe59fd0ac, 0xe3a08402, 0xe59f40a8, 0xe28f009c,
   0xe1d010b0, 0xe1c410b0, 0xe1d010b2, 0xe1c410b2, 0xe3a05000, 0xe3a06008,
   0xe2840001, 0xe1a0e00f, 0xe12fff10, 0xe0855000, 0xe2566001, 0x1afffff9,
   0xe59f1074, 0xe1c410b0, 0xe3a06008, 0xe2840001, 0xe1a0e00f, 0xe12fff10,
   0xe0855000, 0xe2566001, 0x1afffff9, 0xe5885000, 0xe3a05000, 0xe3a06010,
   0xe2060001, 0xe28f102c, 0xe7910100, 0xe1a0e00f, 0xe1a0f000, 0xe0855000,
   0xe2566001, 0x1afffff7, 0xe5885004, 0xeafffffe, 0xe3a00003, 0xe12fff1e,
   0xe3a00007, 0xe12fff1e, 0x08000160, 0x08000168, 0x47702005, 0x03007f00,
   0x03000100, 0x00002009,
};

/* SWP and SWPB at an unmapped I/O address read the open bus, which holds
 * the instruction two ahead of them.
 *
 *   ldr r8, =0x02000000;  ldr r3, =0x04000800;  mov r1, #0x55
 *   swp r0, r1, [r3];  str r0, [r8]
 *   swpb r2, r1, [r3];  str r2, [r8, #4]
 * 1: b 1b */
static const u32 code_swap_open[] = {
   0xe3a0001f, 0xe121f000, 0xe59fd01c, 0xe3a08402, 0xe59f3018, 0xe3a01055,
   0xe1030091, 0xe5880000, 0xe1432091, 0xe5882004, 0xeafffffe, 0x03007f00,
   0x04000800,
};

/* An unconditional branch that follows another one, and is reached by a
 * branch, still spends its cycles: a "b ." there lets the frame end.
 *
 *   ldr r8, =0x02000000;  mov r1, #0x2A;  str r1, [r8]
 *   cmp r1, #0x2A;  beq done
 *   b other
 * done: b done
 * other: b other */
static const u32 code_branch_pair[] = {
   0xe3a0001f, 0xe121f000, 0xe59fd01c, 0xe3a08402, 0xe3a0102a, 0xe5881000,
   0xe351002a, 0x0a000000, 0xea000000, 0xeafffffe, 0xeafffffe, 0x03007f00,
};

/* Loads above the address space and from the unmirrored part of the I/O
 * region read the open bus, which holds the instruction two ahead.
 *
 *   ldr r8, =0x02000000;  mov r3, #0x10000000;  ldr r4, =0x04010000
 *   ldr r0, [r3];  str r0, [r8]
 *   ldr r1, [r4];  str r1, [r8, #4]
 * 1: b 1b */
static const u32 code_open_bus[] = {
   0xe3a0001f, 0xe121f000, 0xe59fd01c, 0xe3a08402, 0xe3a03201, 0xe59f4014,
   0xe5930000, 0xe5880000, 0xe5941000, 0xe5881004, 0xeafffffe, 0x03007f00,
   0x04010000,
};

/* With a blank save and no EEPROM, a halfword read at an odd backup
 * address sees the byte on both halves of the bus, rotated, and region
 * 0x0D reads as cartridge space past the end of the ROM.
 *
 *   ldr r8, =0x02000000;  mov r3, #0x0E000000;  mov r4, #0x0D000000
 *   ldrh r0, [r3, #1];  str r0, [r8]
 *   ldr r1, [r4];  str r1, [r8, #4]
 * 1: b 1b */
static const u32 code_cart_bus[] = {
   0xe3a0001f, 0xe121f000, 0xe59fd01c, 0xe3a08402, 0xe3a0340e, 0xe3a0440d,
   0xe1d300b1, 0xe5880000, 0xe5941000, 0xe5881004, 0xeafffffe, 0x03007f00,
};

/* Past the end of the ROM the cartridge bus holds the address: an aligned
 * and an unaligned load of the same word see the same halfwords.
 *
 *   ldr r8, =0x02000000;  mov r3, #0x09000000
 *   ldr r0, [r3];  str r0, [r8]
 *   ldr r1, [r3, #1];  str r1, [r8, #4]
 * 1: b 1b */
static const u32 code_past_rom[] = {
   0xe3a0001f, 0xe121f000, 0xe59fd018, 0xe3a08402, 0xe3a03409, 0xe5930000,
   0xe5880000, 0xe5931001, 0xe5881004, 0xeafffffe, 0x03007f00,
};

/* A 1 MiB ROM appears four times; the bus holds the address after that.
 *
 *   ldr r8, =0x02000000
 *   ldr r3, =0x08300000;  ldr r0, [r3];  str r0, [r8]
 *   ldr r3, =0x08400000;  ldr r1, [r3];  str r1, [r8, #4]
 * 1: b 1b */
static const u32 code_small_rom[] = {
   0xe3a0001f, 0xe121f000, 0xe59fd01c, 0xe3a08402, 0xe3a03683, 0xe5930000,
   0xe5880000, 0xe3a03521, 0xe5931000, 0xe5881004, 0xeafffffe, 0x03007f00,
};

/* A word store to an odd palette address lands on the aligned word, and a
 * byte store to OAM is ignored.
 *
 *   ldr r8, =0x02000000;  ldr r1, =0x11223344;  mov r2, #0x77
 *   mov r3, #0x05000000;  str r1, [r3, #0x21];  ldr r0, [r3, #0x20]
 *   str r0, [r8]
 *   mov r3, #0x07000000;  str r1, [r3, #0x40];  strb r2, [r3, #0x40]
 *   ldr r0, [r3, #0x40];  str r0, [r8, #4]
 * 1: b 1b */
static const u32 code_video_store[] = {
   0xe3a0001f, 0xe121f000, 0xe59fd030, 0xe3a08402, 0xe59f102c, 0xe3a02077,
   0xe3a03405, 0xe5831021, 0xe5930020, 0xe5880000, 0xe3a03407, 0xe5831040,
   0xe5c32040, 0xe5930040, 0xe5880004, 0xeafffffe, 0x03007f00, 0x11223344,
};

/* Only 16 bit writes reach an EEPROM: after a word and a byte store,
 * region 0x0D still reads as cartridge space past the end of the ROM.
 *
 *   ldr r8, =0x02000000;  mov r3, #0x0D000000;  mov r1, #1
 *   str r1, [r3];  ldr r0, [r3];  str r0, [r8]
 *   strb r1, [r3];  ldr r0, [r3];  str r0, [r8, #4]
 * 1: b 1b */
static const u32 code_eeprom_store[] = {
   0xe3a0001f, 0xe121f000, 0xe59fd024, 0xe3a08402, 0xe3a0340d, 0xe3a01001,
   0xe5831000, 0xe5930000, 0xe5880000, 0xe5c31000, 0xe5930000, 0xe5880004,
   0xeafffffe, 0x03007f00,
};

/* A byte store lands on both halves of a BG halfword and is ignored in
 * OBJ memory, which starts at 0x14000 in the bitmap modes and at 0x10000
 * otherwise. Word 0 is the word at 0x06010000, word 1 mixes the words at
 * 0x06014000 and 0x06013FFC.
 *
 *   ldr r1, =0x11223344;  mov r2, #0x77;  mov r4, #0x04000000
 *   ldr r3, =0x06010000
 *   mov r0, #0;  strh r0, [r4]            (mode 0)
 *   str r1, [r3];  strb r2, [r3]
 *   mov r0, #3;  strh r0, [r4]            (mode 3)
 *   strb r2, [r3, #3];  ldr r0, [r3];  str r0, [r8]
 *   ldr r3, =0x06014000;  str r1, [r3];  strb r2, [r3]
 *   sub r3, r3, #4;  str r1, [r3]
 *   mov r0, #0;  strh r0, [r4]            (mode 0)
 *   strb r2, [r3];  add r3, r3, #4
 *   ldr r0, [r3];  ldr r5, [r3, #-4];  eor r0, r0, r5, ror #8
 *   str r0, [r8, #4]
 * 1: b 1b */
static const u32 code_obj_byte_store[] = {
   0xe3a0001f, 0xe121f000, 0xe59fd06c, 0xe3a08402, 0xe59f1068, 0xe3a02077,
   0xe3a04301, 0xe59f3060, 0xe3a00000, 0xe1c400b0, 0xe5831000, 0xe5c32000,
   0xe3a00003, 0xe1c400b0, 0xe5c32003, 0xe5930000, 0xe5880000, 0xe59f303c,
   0xe5831000, 0xe5c32000, 0xe2433004, 0xe5831000, 0xe3a00000, 0xe1c400b0,
   0xe5c32000, 0xe2833004, 0xe5930000, 0xe5135004, 0xe0200465, 0xe5880004,
   0xeafffffe, 0x03007f00, 0x11223344, 0x06010000, 0x06014000,
};

/* Every word an LDM loads from the open bus is the instruction two ahead
 * of it: above the address space, and from a write-only I/O register.
 *
 *   ldr r8, =0x02000000;  mov r3, #0x10000000;  ldr r4, =0x04000010
 *   ldmia r3, {r0, r1};  str r1, [r8]
 *   ldmia r4, {r0, r1};  str r1, [r8, #4]
 * 1: b 1b */
static const u32 code_block_open[] = {
   0xe3a0001f, 0xe121f000, 0xe59fd01c, 0xe3a08402, 0xe3a03201, 0xe59f4014,
   0xe8930003, 0xe5881000, 0xe8940003, 0xe5881004, 0xeafffffe, 0x03007f00,
   0x04000010,
};

/* The same through SP, which dynarecs expect to point to a stack: above the
 * address space in ARM state, and from a write-only I/O register in Thumb.
 *
 *   mov r8, #0x02000000;  mov sp, #0x10000000
 *   ldmia sp!, {r0, r1};  str r1, [r8]
 *   ldr sp, =0x04000010;  adr r0, t + 1;  bx r0
 * .thumb
 * t: pop {r1, r2};  mov r3, r8;  str r2, [r3, #4]
 * 1: b 1b */
static const u32 code_stack_open[] = {
   0xe3a08402, 0xe3a0d201, 0xe8bd0003, 0xe5881000, 0xe59fd00c, 0xe28f0001,
   0xe12fff10, 0x4643bc06, 0xe7fe605a, 0x04000010,
};

/* Block transfers through SP to all kinds of memory: IWRAM and EWRAM, mirrors
 * of them, VRAM, the palette and OAM. Word 0 mixes what they load and where SP
 * ends. Word 1 has a PC that was stored, and words loaded from the ROM.
 *
 *   mov r8, #0x02000000;  mov r9, #0;  mov r10, #0;  adr r11, tbl
 * 1: ldr sp, [r11], #4;  cmp sp, #0;  beq 3f
 *   ldr r0, =0x11111111;  add r1, r0, r10;  add r2, r1, #0x30
 *   stmia sp!, {r0-r2};  stmdb sp!, {r1, r2}
 *   mov r4, #0;  mov r5, #0;  mov r6, #0
 *   ldmda sp, {r4-r6}
 *   add r9, r4, r9, ror #5;  add r9, r5, r9, ror #5;  add r9, r6, r9, ror #5
 *   ldmib sp, {r4};  add r9, r4, r9, ror #5
 *   sub r0, sp, #4;  ldr r4, [r0];  add r9, r4, r9, ror #5
 *   add r9, sp, r9, ror #5;  add r10, r10, #0x700;  b 1b
 * 3: str r9, [r8]
 *   ldr sp, =0x03007F00;  stmdb sp!, {r8, pc}
 * 4: ldr r0, [sp, #4];  adr r1, 4b;  sub r0, r0, r1
 *   adr r1, code;  ldr r2, =0x06000400;  mov sp, r1
 *   ldmia sp!, {r4-r7}
 *   add r0, r0, r4, ror #7;  add r0, r0, r7, ror #3;  str r0, [r8, #4]
 * 2: b 2b
 * code: .word 0x12345678, 0x9ABCDEF0, 0x0F1E2D3C, 0x55AA1234
 * tbl: .word 0x03003000, 0x02001000, 0x03FF7E00, 0x02FC0100, 0x06000200
 *      .word 0x06014000, 0x05000040, 0x07000080, 0 */
static const u32 code_stack_any[] = {
   0xe3a08402, 0xe3a09000, 0xe3a0a000, 0xe28fb0a0, 0xe49bd004, 0xe35d0000,
   0x0a000013, 0xe59f00b4, 0xe080100a, 0xe2812030, 0xe8ad0007, 0xe92d0006,
   0xe3a04000, 0xe3a05000, 0xe3a06000, 0xe81d0070, 0xe08492e9, 0xe08592e9,
   0xe08692e9, 0xe99d0010, 0xe08492e9, 0xe24d0004, 0xe5904000, 0xe08492e9,
   0xe08d92e9, 0xe28aac07, 0xeaffffe8, 0xe5889000, 0xe59fd064, 0xe92d8100,
   0xe59d0004, 0xe24f100c, 0xe0400001, 0xe28f1018, 0xe59f2050, 0xe1a0d001,
   0xe8bd00f0, 0xe08003e4, 0xe08001e7, 0xe5880004, 0xeafffffe, 0x12345678,
   0x9abcdef0, 0x0f1e2d3c, 0x55aa1234, 0x03003000, 0x02001000, 0x03ff7e00,
   0x02fc0100, 0x06000200, 0x06014000, 0x05000040, 0x07000080, 0x00000000,
   0x11111111, 0x03007f00, 0x06000400,
};

/* Block transfers through SP that go past the end of IWRAM or EWRAM, where the
 * memory starts again. Single loads from its start check what was stored.
 *
 *   mov r8, #0x02000000;  mov r9, #0;  adr r11, tbl
 * 1: ldr sp, [r11], #4;  cmp sp, #0;  beq 3f
 *   ldr r0, =0x11111111;  add r1, r0, r11, lsl #28;  add r2, r1, #0x30
 *   mov r3, sp;  stmia sp!, {r0-r2}
 *   mov r4, r3, lsr #24;  cmp r4, #3
 *   moveq r5, #0x8000;  movne r5, #0x40000;  sub r5, r5, #1
 *   mov r4, r4, lsl #24
 *   add r6, r3, #4;  and r7, r6, r5;  ldr r7, [r4, r7];  add r9, r7, r9, ror #5
 *   add r6, r3, #8;  and r7, r6, r5;  ldr r7, [r4, r7];  add r9, r7, r9, ror #5
 *   ldmdb sp!, {r4-r6}
 *   add r9, r4, r9, ror #5;  add r9, r5, r9, ror #5;  add r9, r6, r9, ror #5
 *   add r9, sp, r9, ror #5;  b 1b
 * 3: str r9, [r8]
 * 2: b 2b
 * tbl: .word 0x03007FFC, 0x03007FF8, 0x03007FF4, 0x03FFFFF8, 0x0300FFFC
 *      .word 0x0203FFFC, 0x0203FFF8, 0x02FFFFFC, 0 */
static const u32 code_stack_wrap[] = {
   0xe3a08402, 0xe3a09000, 0xe28fb074, 0xe49bd004, 0xe35d0000, 0x0a000018,
   0xe59f0088, 0xe0801e0b, 0xe2812030, 0xe1a0300d, 0xe8ad0007, 0xe1a04c23,
   0xe3540003, 0x03a05902, 0x13a05701, 0xe2455001, 0xe1a04c04, 0xe2836004,
   0xe0067005, 0xe7947007, 0xe08792e9, 0xe2836008, 0xe0067005, 0xe7947007,
   0xe08792e9, 0xe93d0070, 0xe08492e9, 0xe08592e9, 0xe08692e9, 0xe08d92e9,
   0xeaffffe3, 0xe5889000, 0xeafffffe, 0x03007ffc, 0x03007ff8, 0x03007ff4,
   0x03fffff8, 0x0300fffc, 0x0203fffc, 0x0203fff8, 0x02fffffc, 0x00000000,
   0x11111111,
};

/* PUSH and POP keep the lower bits of SP, which they do not use.
 *
 *   mov r8, #0x02000000;  ldr sp, =0x02000102;  adr r0, t + 1;  bx r0
 * .thumb
 * t: pop {r1};  mov r3, r8;  mov r2, sp;  str r2, [r3]
 *   push {r1};  push {r1, lr};  mov r2, sp;  str r2, [r3, #4]
 * 1: b 1b */
static const u32 code_stack_bits[] = {
   0xe3a08402, 0xe59fd018, 0xe28f0001, 0xe12fff10, 0x4643bc02, 0x601a466a,
   0xb502b402, 0x605a466a, 0x46c0e7fe, 0x02000102,
};

/* A brightened layer shows a palette store on the very next line: the
 * screen is filled with color 1 at half brightness, turned green on line
 * 50 with a 16 bit store and back to red after the last line with a 32
 * bit one. The pixels checked are on lines 10 and 100.
 *
 *   r4 = 0x04000000, r5 = 0x05000000, r6 = 0x06000000
 *   ldr r0, =0x11111111;  mov r1, #8
 * 1: str r0, [r6], #4;  subs r1, r1, #1;  bne 1b      (tile 0)
 *   mov r0, #0x1F;  strh r0, [r5, #2]                 (color 1)
 *   mov r0, #0x0800;  strh r0, [r4, #8]               (BG0CNT)
 *   mov r0, #0x81;  strh r0, [r4, #0x50]              (BLDCNT)
 *   mov r0, #8;  strh r0, [r4, #0x54]                 (BLDY)
 *   mov r0, #0x0100;  strh r0, [r4]                   (DISPCNT)
 *   mov r7, #0x3E0;  mov r8, #0x001F0000
 * 2: ldrh r0, [r4, #6];  cmp r0, #50;  bne 2b;  strh r7, [r5, #2]
 * 3: ldrh r0, [r4, #6];  cmp r0, #161;  bne 3b;  str r8, [r5]
 *   b 2b */
static const u32 code_fade[] = {
   0xe3a0001f, 0xe121f000, 0xe59fd070, 0xe3a04301, 0xe3a05405, 0xe3a06406,
   0xe59f0064, 0xe3a01008, 0xe4860004, 0xe2511001, 0x1afffffc, 0xe3a0001f,
   0xe1c500b2, 0xe3a00b02, 0xe1c400b8, 0xe3a00081, 0xe1c405b0, 0xe3a00008,
   0xe1c405b4, 0xe3a00c01, 0xe1c400b0, 0xe3a07e3e, 0xe3a0881f, 0xe1d400b6,
   0xe3500032, 0x1afffffc, 0xe1c570b2, 0xe1d400b6, 0xe35000a1, 0x1afffffc,
   0xe5858000, 0xeafffff6, 0x03007f00, 0x11111111,
};

/* Block transfers: an ARM and a Thumb function that save, change and
 * restore registers and return by loading the PC, then blocks that
 * straddle the end of EWRAM and of IWRAM, are loaded from the cartridge,
 * stored to and loaded from VRAM and OAM, stored to I/O, and that load
 * their own base register. Each word is a sum of what was read back.
 *
 *   r0-r3 = 0x11111111, 0x22220000, 0x00333300, 0x44000044;  r11 = 0
 *   bl fa;  add r11, r11, r4;  add r11, r11, r7, ror #3
 *   ldr r9, =0x0203FFF8;  stmia r9, {r0-r3};  ldmia r9, {r4-r7}
 *   add r11, r11, r5, ror #5;  add r11, r11, r6, ror #7
 *   mov r9, #0x08000000;  ldmia r9!, {r4, r5}
 *   add r11, r11, r4;  add r11, r11, r9
 *   ldr r9, =0x06000100;  stmia r9!, {r0-r3};  ldmdb r9, {r4-r7}
 *   add r11, r11, r4, ror #9;  add r11, r11, r7, ror #11
 *   ldr r9, =0x07000040;  stmia r9, {r2, r3};  ldmia r9, {r5, r6}
 *   add r11, r11, r6, ror #13
 *   ldr r9, =0x04000020;  stmia r9, {r0, r1}
 *   ldr r9, =0x03000100;  stmia r9, {r1, r2, r3};  ldmia r9, {r5, r9, r10}
 *   add r11, r11, r9, ror #15;  add r11, r11, r10, ror #17
 *   mov r8, #0x02000000;  str r11, [r8];  adr r0, t + 1;  bx r0
 * fa: stmfd sp!, {r4-r7, lr};  add r4, r0, r1;  add r7, r2, r3
 *   stmfd sp!, {r4, r7};  mov r4, #0;  mov r7, #0;  ldmfd sp!, {r4, r7}
 *   add sp, sp, #16;  ldmfd sp!, {pc}
 * .thumb
 * t: ldr r0, =0x55550000;  ldr r1, =0x00006666;  mov r6, #0
 *   bl ft;  add r6, r4;  add r6, r5
 *   ldr r3, =0x03007FFC;  stmia r3!, {r0, r1};  sub r3, #8
 *   ldmia r3!, {r4, r5};  lsl r5, r5, #3
 *   add r6, r5;  add r6, r4;  add r6, r3
 *   ldr r3, =0x02000004;  str r6, [r3]
 * 1: b 1b
 * ft: push {r4, r5, lr};  add r4, r0, r1;  lsl r5, r4, #1
 *   push {r4, r5};  mov r4, #0;  mov r5, #0;  pop {r4, r5}
 *   add sp, #8;  pop {pc} */
static const u32 code_block[] = {
   0xe3a0001f, 0xe121f000, 0xe59fd0b4, 0xe59f00b4, 0xe59f10b4, 0xe59f20b4,
   0xe59f30b4, 0xe3a0b000, 0xeb00001e, 0xe08bb004, 0xe08bb1e7, 0xe59f90a4,
   0xe889000f, 0xe89900f0, 0xe08bb2e5, 0xe08bb3e6, 0xe3a09302, 0xe8b90030,
   0xe08bb004, 0xe08bb009, 0xe59f9084, 0xe8a9000f, 0xe91900f0, 0xe08bb4e4,
   0xe08bb5e7, 0xe59f9074, 0xe889000c, 0xe8990060, 0xe08bb6e6, 0xe59f9068,
   0xe8890003, 0xe59f9064, 0xe889000e, 0xe8990620, 0xe08bb7e9, 0xe08bb8ea,
   0xe3a08402, 0xe588b000, 0xe28f004d, 0xe12fff10, 0xe92d40f0, 0xe0804001,
   0xe0827003, 0xe92d0090, 0xe3a04000, 0xe3a07000, 0xe8bd0090, 0xe28dd010,
   0xe8bd8000, 0x03007f00, 0x11111111, 0x22220000, 0x00333300, 0x44000044,
   0x0203fff8, 0x06000100, 0x07000040, 0x04000020, 0x03000100, 0x490e480d,
   0xf0002600, 0x1936f80d, 0x4b0c1976, 0x3b08c303, 0x00edcb30, 0x19361976,
   0x4b0918f6, 0xe7fe601e, 0x1844b530, 0xb4300065, 0x25002400, 0xb002bc30,
   0x46c0bd00, 0x55550000, 0x00006666, 0x03007ffc, 0x02000004,
};

/* A block store over code that already ran is noticed: the function in
 * IWRAM returns 1, then 2 once its first instruction is replaced.
 *
 *   mov r8, #0x02000000;  ldr r9, =0x03000200
 *   ldr r4, =0xE3A00001 (mov r0, #1);  ldr r5, =0xE12FFF1E (bx lr)
 *   stmia r9, {r4, r5};  mov lr, pc;  bx r9;  str r0, [r8]
 *   add r4, r4, #1
 *   stmia r9, {r4, r5};  mov lr, pc;  bx r9;  str r0, [r8, #4]
 * 1: b 1b */
static const u32 code_block_smc[] = {
   0xe3a0001f, 0xe121f000, 0xe59fd034, 0xe3a08402, 0xe59f9030, 0xe59f4030,
   0xe59f5030, 0xe8890030, 0xe1a0e00f, 0xe12fff19, 0xe5880000, 0xe2844001,
   0xe8890030, 0xe1a0e00f, 0xe12fff19, 0xe5880004, 0xeafffffe, 0x03007f00,
   0x03000200, 0xe3a00001, 0xe12fff1e,
};

/* The fade test above with block stores to the palette: colors 0 to 3
 * are stored with STMIA, color 1 green on line 50 and red after the last
 * line.
 *
 *   (setup as above)
 *   mov r7, #0x03E00000;  mov r8, #0;  mov r9, #0x001F0000;  mov r10, #0
 * 2: ldrh r0, [r4, #6];  cmp r0, #50;  bne 2b;  stmia r5, {r7, r8}
 * 3: ldrh r0, [r4, #6];  cmp r0, #161;  bne 3b;  stmia r5, {r9, r10}
 *   b 2b */
static const u32 code_fade_block[] = {
   0xe3a0001f, 0xe121f000, 0xe59fd078, 0xe3a04301, 0xe3a05405, 0xe3a06406,
   0xe59f006c, 0xe3a01008, 0xe4860004, 0xe2511001, 0x1afffffc, 0xe3a0001f,
   0xe1c500b2, 0xe3a00b02, 0xe1c400b8, 0xe3a00081, 0xe1c405b0, 0xe3a00008,
   0xe1c405b4, 0xe3a00c01, 0xe1c400b0, 0xe3a0763e, 0xe3a08000, 0xe3a0981f,
   0xe3a0a000, 0xe1d400b6, 0xe3500032, 0x1afffffc, 0xe8850180, 0xe1d400b6,
   0xe35000a1, 0x1afffffc, 0xe8850600, 0xeafffff6, 0x03007f00, 0x11111111,
};

/* A store that enables a pending interrupt is followed by the interrupt,
 * not by the instructions after it: the H-blank interrupt is pending when
 * IME is set, and the handler records how far r4 got (ARM, then Thumb).
 *
 *   (IRQ and SYS stacks, handler at 0x03007FFC)
 *   mov r8, #0x02000000;  ldr r9, =0x04000200;  mov r10, #0x04000000
 *   mov r0, #0x10;  strh r0, [r10, #4];  mov r0, #2;  strh r0, [r9]
 * 1: ldrh r0, [r9, #2];  tst r0, #2;  beq 1b
 *   mov r4, #0;  mov r0, #1;  str r0, [r9, #8]
 *   add r4, r4, #1  (four times)
 * 2: tst r4, #0x100;  beq 2b;  str r5, [r8];  adr r0, t + 1;  bx r0
 * handler: mov r5, r4;  orr r4, r4, #0x100;  ldr r0, =0x04000200
 *   mov r1, #0;  strh r1, [r0, #8];  mov r1, #2;  strh r1, [r0, #2]
 *   bx lr
 * .thumb
 * t: (the same, storing r5 to 0x02000004)
 * 3: b 3b */
static const u32 code_irq_store[] = {
   0xe3a00012, 0xe121f000, 0xe59fd06c, 0xe3a0001f, 0xe121f000, 0xe59fd064,
   0xe3a08402, 0xe59f9060, 0xe3a0a301, 0xe28f0060, 0xe59f1058, 0xe5810000,
   0xe3a00010, 0xe1ca00b4, 0xe3a00002, 0xe1c900b0, 0xe1d900b2, 0xe3100002,
   0x0afffffc, 0xe3a04000, 0xe3a00001, 0xe5890008, 0xe2844001, 0xe2844001,
   0xe2844001, 0xe2844001, 0xe3140c01, 0x0afffffd, 0xe5885000, 0xe28f0035,
   0xe12fff10, 0x03007fa0, 0x03007f00, 0x04000200, 0x03007ffc, 0xe1a05004,
   0xe3844c01, 0xe59f0010, 0xe3a01000, 0xe1c010b8, 0xe3a01002, 0xe1c010b2,
   0xe12fff1e, 0x04000200, 0x8858464b, 0x42082102, 0x2400d0fb, 0x81182001,
   0x34013401, 0x34013401, 0x420c0201, 0x4640d0fd, 0xe7fe6045,
};

/* Leaving GPIO mode through RCNT with SIOCNT already set up for
 * multiplayer enters multiplayer mode: SIOCNT shows all units ready.
 *
 *   mov r8, #0x02000000;  ldr r9, =0x04000120
 *   mov r0, #0x8000;  strh r0, [r9, #0x14]            (RCNT)
 *   mov r0, #0x2000;  strh r0, [r9, #8]               (SIOCNT)
 *   ldrh r1, [r9, #8];  str r1, [r8]
 *   mov r0, #0;  strh r0, [r9, #0x14]
 *   ldrh r1, [r9, #8];  str r1, [r8, #4]
 * 1: b 1b */
static const u32 code_rcnt_multi[] = {
   0xe3a08402, 0xe59f9028, 0xe3a00902, 0xe1c901b4, 0xe3a00a02, 0xe1c900b8,
   0xe1d910b8, 0xe5881000, 0xe3a00000, 0xe1c901b4, 0xe1d910b8, 0xe5881004,
   0xeafffffe, 0x04000120,
};

/* A load into the PC jumps also when the memory map is not enough for it,
 * here as the address is not aligned (the word is rotated).
 *
 *   mov r8, #0x02000000;  mov r1, #0
 *   add r0, pc, #18 (tbl + 2);  ldr pc, [r0];  b 1f
 * ok: mov r1, #1
 * 1: str r1, [r8]
 * 2: b 2b
 * tbl: .word ok rotated by 16 */
static const u32 code_load_pc[] = {
   0xe3a08402, 0xe3a01000, 0xe28f0012, 0xe590f000, 0xea000000, 0xe3a01001,
   0xe5881000, 0xeafffffe, 0x00d40800,
};

/* The SPSR of an invalid mode, and a multiplication that overflows. The sum has
 * the upper word 0x40000000 with the carry out of 64 bits lost.
 *
 *   mov r8, #0x02000000;  mov r1, #0x04;  orr r1, r1, #0xC0;  msr cpsr_c, r1
 *   mov r2, #0x50000000;  orr r2, r2, #0x9F
 *   msr spsr_fc, r2;  mrs r3, spsr;  str r3, [r8]
 *   mov r1, #0x1F;  msr cpsr_c, r1
 *   mov r1, #0x80000000;  mvn r4, #0x80000000;  mov r5, #0;  mov r6, #0x80000000
 *   smlal r5, r6, r1, r4;  str r6, [r8, #4]
 * 1: b 1b */
static const u32 code_invalid_mode[] = {
   0xe3a08402, 0xe3a01004, 0xe38110c0, 0xe121f001, 0xe3a02205, 0xe382209f,
   0xe169f002, 0xe14f3000, 0xe5883000, 0xe3a0101f, 0xe121f001, 0xe3a01102,
   0xe3e04102, 0xe3a05000, 0xe3a06102, 0xe0e65491, 0xe5886004, 0xeafffffe,
};

/* A jump past 0x0FFFFFFF stays in the memory map.
 *
 *   mov r8, #0x02000000
 *   adr r0, hi;  orr r0, r0, #0x18000000;  bx r0
 *   .word 0, 0
 * hi: mov r1, #1;  str r1, [r8]
 * 1: b 1b */
static const u32 code_high_pc[] = {
   0xe3a08402, 0xe28f000c, 0xe3800306, 0xe12fff10, 0x00000000, 0x00000000,
   0xe3a01001, 0xe5881000, 0xeafffffe,
};

/* A program that jumps to a region without memory runs from the ROM page
 * that its address gives. Doing that many times in a frame ends.
 *
 *   mov r8, #0x02000000;  mov r2, #0;  adr r0, t
 * t: add r2, r2, #1;  cmp r2, #0x800
 *   eor r0, r0, #0x06000000;  bxne r0
 *   str r2, [r8]
 * 1: b 1b */
static const u32 code_no_memory[] = {
   0xe3a08402, 0xe3a02000, 0xe24f0004, 0xe2822001, 0xe3520b02, 0xe2200406,
   0x112fff10, 0xe5882000, 0xeafffffe,
};

/* The same with the I/O registers (eor r0, r0, #0x0C000000), which are smaller
 * than the 32KB pages that code is fetched from. */
static const u32 code_io_memory[] = {
   0xe3a08402, 0xe3a02000, 0xe24f0004, 0xe2822001, 0xe3520b02, 0xe220040c,
   0x112fff10, 0xe5882000, 0xeafffffe,
};

/* Waits in several ways, and counts how often a loop runs after each of them, for
 * four frames. So the result depends on when a wait ends, to a few cycles. Word 0
 * has the counts, word 1 the number of frames. The dynarecs only look at events at
 * branches, so they have a result of their own.
 *
 *   (IRQ and SYS stacks; r9 = 0x03000000, r10 = 0x04000000, r11 = 0x02000000,
 *    r6 = r7 = 0; V-blank interrupt enabled; timer 0 runs, with 1024 cycles)
 * frame:
 *   mov r0, #0;  str r0, [r9]
 *   mov r1, r9;  mov r5, #0;  bl wait              (set by the handler)
 *   add r1, r10, #6;  mov r5, #160;  bl wait       (the same loop)
 *   count until line 200
 * 1: ldrh r0, [r10, #6];  cmp r0, #20;  bne 1b
 *   count until line 25;  mov r2, #0;  mov r3, #0;  mov r4, #0
 * 1: mov r4, r3;  mov r3, r2;  ldrh r2, [r10, #4];  tst r4, #2;  beq 1b
 *   add r7, r2, r7, ror #27;  count until line 50
 *   add r1, r10, #0x100;  ldrh r5, [r1]
 * 1: ldrh r0, [r1];  cmp r0, r5;  beq 1b
 *   count until line 70
 *   add r1, r10, #0xDC;  ldr r2, =0x84000040
 * 1: ldrh r0, [r10, #6];  cmp r0, #82;  bne 1b
 *   str r2, [r1]                                   (DMA 3, as in the handler)
 *   count until line 87
 *   (Thumb, r0 = 0x04000000)
 * 1: ldrh r1, [r0, #6];  cmp r1, #90;  bne 1b
 *   count until line 100
 *   add r6, r6, #1;  cmp r6, #4;  blt frame
 *   str r7, [r11];  str r6, [r11, #4]
 * 1: b 1b
 * wait:
 *   ldrh r0, [r1];  cmp r0, r5;  beq wait;  bx lr
 * handler:
 *   DMA 3 of 64 words, which stops the CPU;  acknowledge the interrupt;
 *    mov r1, #1;  str r1, [r9]
 *
 * Counting until a line is, in ARM and in Thumb state:
 *   mov r3, #0
 * 1: add r3, r3, #1;  ldrh r0, [r10, #6];  cmp r0, #line;  bne 1b
 *   add r7, r3, r7, ror #27 */
static const u32 code_wait[] = {
   0xe3a00012, 0xe121f000, 0xe59fd1c4, 0xe3a0001f, 0xe121f000, 0xe59fd1bc,
   0xe3a0a301, 0xe3a0b402, 0xe3a09403, 0xe59f01b0, 0xe59f11b0, 0xe5810000,
   0xe3a00008, 0xe1ca00b4, 0xe28a8c02, 0xe3a00001, 0xe1c800b0, 0xe1c800b8,
   0xe3a00883, 0xe28a1c01, 0xe5810000, 0xe3a07000, 0xe3a06000, 0xe3a00000,
   0xe5890000, 0xe1a01009, 0xe3a05000, 0xeb000046, 0xe28a1006, 0xe3a050a0,
   0xeb000043, 0xe3a03000, 0xe2833001, 0xe1da00b6, 0xe35000c8, 0x1afffffb,
   0xe0837de7, 0xe1da00b6, 0xe3500014, 0x1afffffc, 0xe3a03000, 0xe2833001,
   0xe1da00b6, 0xe3500019, 0x1afffffb, 0xe0837de7, 0xe3a02000, 0xe3a03000,
   0xe3a04000, 0xe1a04003, 0xe1a03002, 0xe1da20b4, 0xe3140002, 0x0afffffa,
   0xe0827de7, 0xe3a03000, 0xe2833001, 0xe1da00b6, 0xe3500032, 0x1afffffb,
   0xe0837de7, 0xe28a1c01, 0xe1d150b0, 0xe1d100b0, 0xe1500005, 0x0afffffc,
   0xe3a03000, 0xe2833001, 0xe1da00b6, 0xe3500046, 0x1afffffb, 0xe0837de7,
   0xe28a10dc, 0xe59f20b8, 0xe1da00b6, 0xe3500052, 0x1afffffc, 0xe5812000,
   0xe3a03000, 0xe2833001, 0xe1da00b6, 0xe3500057, 0x1afffffb, 0xe0837de7,
   0xe28f0001, 0xe12fff10, 0x06002004, 0x295a88c1, 0x2300d1fc, 0x88c13301,
   0xd1fb2964, 0x4700a000, 0xe0837de7, 0xe2866001, 0xe3560004, 0xbaffffb6,
   0xe58b7000, 0xe58b6004, 0xeafffffe, 0xe1d100b0, 0xe1500005, 0x0afffffc,
   0xe12fff1e, 0xe59f0044, 0xe3a01302, 0xe5801000, 0xe59f103c, 0xe5801004,
   0xe59f102c, 0xe5801008, 0xe59f0030, 0xe1d010b2, 0xe1c010b2, 0xe3a01001,
   0xe3a00403, 0xe5801000, 0xe12fff1e, 0x03007fa0, 0x03007f00, 0x0800025c,
   0x03007ffc, 0x84000040, 0x040000d4, 0x02000100, 0x04000200,
};

/* What a program that crashed may run into: all of IWRAM has the same word. The core
 * still has to return after each frame.
 *
 *   mov r8, #0x02000000;  mov r0, #1;  str r0, [r8]
 *   ldr r0, =0x03000000;  ldr r1, =word;  ldr r2, =0x1F00
 * 1: str r1, [r0], #4;  subs r2, r2, #1;  bne 1b
 *   ldr r0, =entry;  bx r0
 *
 * The words are: andeq r0, r0, r0;  the same as Thumb code (lsl r0, r0, #0);  beq to
 * the instruction after the next;  an instruction with the condition 15;  and
 * ldmlsib r9, {r1-r5, r7, r8, r10, r12, lr}. */
static const u32 code_run_nothing[] = {
   0xe3a08402, 0xe3a00001, 0xe5880000, 0xe59f0018, 0xe59f1018, 0xe59f2018,
   0xe4801004, 0xe2522001, 0x1afffffc, 0xe59f000c, 0xe12fff10, 0x03000000,
   0x00000000, 0x00001f00, 0x03000000,
};
static const u32 code_run_nothing_thumb[] = {
   0xe3a08402, 0xe3a00001, 0xe5880000, 0xe59f0018, 0xe59f1018, 0xe59f2018,
   0xe4801004, 0xe2522001, 0x1afffffc, 0xe59f000c, 0xe12fff10, 0x03000000,
   0x00000000, 0x00001f00, 0x03000001,
};
static const u32 code_run_branches[] = {
   0xe3a08402, 0xe3a00001, 0xe5880000, 0xe59f0018, 0xe59f1018, 0xe59f2018,
   0xe4801004, 0xe2522001, 0x1afffffc, 0xe59f000c, 0xe12fff10, 0x03000000,
   0x0a000000, 0x00001f00, 0x03000000,
};
static const u32 code_run_reserved[] = {
   0xe3a08402, 0xe3a00001, 0xe5880000, 0xe59f0018, 0xe59f1018, 0xe59f2018,
   0xe4801004, 0xe2522001, 0x1afffffc, 0xe59f000c, 0xe12fff10, 0x03000000,
   0xf0800001, 0x00001f00, 0x03000000,
};
static const u32 code_run_long[] = {
   0xe3a08402, 0xe3a00001, 0xe5880000, 0xe59f0018, 0xe59f1018, 0xe59f2018,
   0xe4801004, 0xe2522001, 0x1afffffc, 0xe59f000c, 0xe12fff10, 0x03000000,
   0x993955be, 0x00001f00, 0x03000000,
};

/* Indirect branches only:  adr r0, t;  mov r8, #0x02000000;  mov r1, #1
 *   str r1, [r8]
 * t: bx r0 */
static const u32 code_run_indirect[] = {
   0xe28f0008, 0xe3a08402, 0xe3a01001, 0xe5881000, 0xe12fff10,
};

/* Code in IWRAM that writes an instruction of itself 2400000 times, for which the
 * dynarecs leave it to the interpreter after a while.
 *
 *   (copies this to 0x03000000 and jumps to it, with r8 = 0x02000000)
 *   mov r4, #0;  ldr r5, =2400000;  ldr r6, =(add r4, r4, #0)
 * 1: and r7, r5, #7;  orr r7, r7, r6;  str r7, 2f
 * 2: add r4, r4, #0;  subs r5, r5, #1;  bne 1b
 *   str r4, [r8];  str r8, [r8, #4]
 * 3: b 3b */
static const u32 code_writes_itself[] = {
   0xe3a08402, 0xe28f001c, 0xe3a01403, 0xe3a0200e, 0xe4903004, 0xe4813004,
   0xe2522001, 0x1afffffb, 0xe3a00403, 0xe12fff10, 0xe3a04000, 0xe59f5024,
   0xe59f6024, 0xe2057007, 0xe1877006, 0xe50f7004, 0xe2844000, 0xe2555001,
   0x1afffff9, 0xe5884000, 0xe5888004, 0xeafffffe, 0x00249f00, 0xe2844000,
};

/* Code in VRAM that stores to the instructions after the store. The next two have
 * been fetched by then, so the old ones run, but after a branch the new ones do.
 *
 *   (copies this to 0x06000000 and jumps to it, with r8 = 0x02000000)
 *   mov r4, #0;  mov r6, #2;  ldr r1, =(add r4, r4, #16)
 * 1: str r1, 2f;  add r4, r4, #1
 * 2: add r4, r4, #2                              (the old one, the first time)
 *   str r1, 3f;  add r4, r4, #1;  add r4, r4, #1
 * 3: add r4, r4, #4                              (always the new one)
 *   subs r6, r6, #1;  bne 1b
 *   str r1, 4f;  b 4f
 * 4: add r4, r4, #8                              (the new one)
 *   str r4, [r8]
 *   (the same in Thumb state, to [r8, #4])
 * 5: b 5b */
static const u32 code_fetched[] = {
   0xe3a08402, 0xe28f001c, 0xe3a01406, 0xe3a0201f, 0xe4903004, 0xe4813004,
   0xe2522001, 0x1afffffb, 0xe3a00406, 0xe12fff10, 0xe3a04000, 0xe3a06002,
   0xe59f1038, 0xe58f1000, 0xe2844001, 0xe2844002, 0xe58f1004, 0xe2844001,
   0xe2844001, 0xe2844004, 0xe2566001, 0x1afffff6, 0xe58f1000, 0xeaffffff,
   0xe2844008, 0xe5884000, 0xe28f0005, 0xe12fff10, 0xe2844010, 0x26022400,
   0xa2024909, 0xa506a303, 0x34018011, 0x80193402, 0x34013401, 0x3e013404,
   0x46c0d1f6, 0xe7ff8029, 0x46403408, 0xe7fe6044, 0x46c03410,
};

/* Block transfers over the end of VRAM, which goes on at 0x06010000 then, and of the
 * 64KB of this ROM. The words are the sums of what was loaded, each rotated.
 *
 *   (fills the last 32KB of VRAM with a pattern;  r1-r7 = 0x11, 0x22, ..., 0x77)
 *   ldr r9, =0x06017FF4;  stmia r9, {r1-r7};  ldmia r9, {r0-r3, r10-r12}
 *   ldr r4, =0x06010000;  ldmia r4, {r4-r7};  (sum to [0x02000000])
 *   ldr r9, =0x0800FFF0;  ldmia r9, {r0-r7};  (sum to [0x02000004]) */
static const u32 code_block_ends[] = {
   0xe3a08402, 0xe3a00406, 0xe2800801, 0xe3a01001, 0xe3a02901, 0xe4801004,
   0xe2811c2b, 0xe2811005, 0xe2522002, 0x1afffffa, 0xe3a01011, 0xe3a02022,
   0xe3a03033, 0xe3a04044, 0xe3a05055, 0xe3a06066, 0xe3a07077, 0xe3a09406,
   0xe2899906, 0xe249900c, 0xe88900fe, 0xe8991c0f, 0xe3a04406, 0xe2844801,
   0xe89400f0, 0xe0800e61, 0xe0820e60, 0xe0830e60, 0xe08a0e60, 0xe08b0e60,
   0xe08c0e60, 0xe0840e60, 0xe0850e60, 0xe0860e60, 0xe0870e60, 0xe5880000,
   0xe3a09302, 0xe2899801, 0xe2499010, 0xe89900ff, 0xe0800e61, 0xe0820e60,
   0xe0830e60, 0xe0840e60, 0xe0850e60, 0xe0860e60, 0xe0870e60, 0xe5880004,
   0xeafffffe,
};

/* Block stores to memory that is not RAM: the palette and OAM get the words, and the
 * ROM stays as it is. The first word is the sum of what is there, each rotated.
 *
 *   (r1-r4 = 0x11, 0x22, 0x33, 0x44)
 *   stmia r9, {r1-r4};  stmia r10, {r1-r4};  stmia r11, {r1-r4}
 *   (r9 = 0x05000000, r10 = 0x07000000, r11 = 0x08001000) */
static const u32 code_block_other[] = {
   0xe3a08402, 0xe3a01011, 0xe3a02022, 0xe3a03033, 0xe3a04044, 0xe3a09405,
   0xe889001e, 0xe3a0a407, 0xe88a001e, 0xe3a0b302, 0xe28bba01, 0xe88b001e,
   0xe3a00000, 0xe3a05004, 0xe4996004, 0xe0860e60, 0xe49a6004, 0xe0860e60,
   0xe49b6004, 0xe0860e60, 0xe2555001, 0x1afffff7, 0xe5880000, 0xe3a07001,
   0xe5887004, 0xeafffffe,
};

/* Sound with a timer that overflows in each cycle. All that matters is that frames
 * still end: the first word is stored before a wait for VBlank, and the second one
 * after it. */
static const u32 code_fast_fifo[] = {
   0xe3a00301, 0xe3a08402, 0xe3a01080, 0xe1c018b4, 0xe3a01c0b, 0xe381100f,
   0xe1c018b2, 0xe3a02302, 0xe58020bc, 0xe28030a0, 0xe58030c0, 0xe3a014b6,
   0xe3811501, 0xe3811004, 0xe58010c4, 0xe3e014ff, 0xe3c1187f, 0xe5801100,
   0xe3a01001, 0xe5881000, 0xe1d010b6, 0xe35100a0, 0x1afffffc, 0xe3a01002,
   0xe5881004, 0xeafffffe,
};

struct cpu_case
{
   const char *name;
   const u32 *code;
   unsigned words;
   unsigned frames;
   unsigned rom_size;
   int counts;        /* 0: expect[] exact; 1: word 0 == 0, word 1 != 0;
                         2: expect[] are RGB565 pixels of the last frame;
                         3: like 0, without the dynarec;
                         4: like 0, without the interpreter */
   u32 expect[2];
};

#define CASE(n, c, f, k, e0, e1) \
   { n, c, sizeof(c) / sizeof(c[0]), f, 0x10000, k, { e0, e1 } }
#define CASE_1M(n, c, f, k, e0, e1) \
   { n, c, sizeof(c) / sizeof(c[0]), f, 0x100000, k, { e0, e1 } }

static const struct cpu_case cases[] = {
   CASE("store to an ignored region", code_store_ignore,  4, 0, 2, 2),
   CASE("indirect branches",          code_indirect,      4, 0, 112, 80),
   CASE("swap on the open bus",       code_swap_open,     4, 0,
         0xe1432091, 0xfe),
   CASE("branch after a branch",      code_branch_pair,   4, 0, 0x2A, 0),
   CASE("open bus loads",             code_open_bus,      4, 0,
         0xe5941000, 0xeafffffe),
   CASE("backup and EEPROM region loads", code_cart_bus,  4, 0,
         0xff0000ff, 0x00010000),
   CASE("loads past the end of the ROM", code_past_rom,   4, 0,
         0x00010000, 0x00000100),
   CASE_1M("loads from a 1 MiB ROM",  code_small_rom,     4, 0,
         0xea00002e, 0x00010000),
   CASE("video memory stores",        code_video_store,   4, 0,
         0x11223344, 0x11223344),
   CASE("EEPROM region stores",       code_eeprom_store,  4, 0,
         0x00010000, 0x00010000),
   CASE("byte stores to OBJ memory",  code_obj_byte_store, 4, 0,
         0x77773344, 0x11223344 ^ 0x44112233),
   CASE("open bus block loads",       code_block_open,    4, 0,
         0xe8940003, 0xeafffffe),
   CASE("open bus loads through SP",  code_stack_open,    4, 0,
         0xe59fd00c, 0x605a605a),
   CASE("block transfers through SP", code_stack_any,     4, 0,
         0x100f0ef9, 0x7ad9aafa),
   CASE("block transfers through SP that wrap", code_stack_wrap, 4, 0,
         0xe724531f, 0xd1111141),
   CASE("PUSH and POP with an unaligned SP", code_stack_bits, 4, 0,
         0x02000106, 0x020000fa),
   CASE("palette stores under a fade", code_fade,          8, 2,
         0xfc10, 0x87f0),
   CASE("block transfers",            code_block,         4, 0,
         0xa8203903, 0x5858e666),
   CASE("block transfers over the end of VRAM and ROM", code_block_ends, 4, 0,
         0x9bdbbf1e, 0x9bdf8ace),
   CASE("block stores to other memory", code_block_other, 4, 0,
         0x23646964, 1),
   CASE("a sound FIFO that is too fast", code_fast_fifo, 4, 0, 1, 2),
   CASE("block store over code",      code_block_smc,     4, 0, 1, 2),
   CASE("palette block stores under a fade", code_fade_block, 8, 2,
         0xfc10, 0x87f0),
   CASE("store that enables an interrupt", code_irq_store, 6, 0, 0, 0),
   CASE("multiplayer mode through RCNT", code_rcnt_multi, 4, 0,
         0x2000, 0x2008),
   CASE("SPSR of an invalid mode",    code_invalid_mode, 4, 0,
         0x5000009f, 0x40000000),
   CASE("unaligned load into the PC", code_load_pc,   4, 0, 1, 0),
   CASE("jump past the memory map",   code_high_pc,   4, 0, 1, 0),
   CASE("jumps to where there is no memory", code_no_memory, 8, 0, 0x800, 0),
   CASE("jumps to the I/O registers", code_io_memory, 8, 0, 0x800, 0),
   CASE("loops that wait",            code_wait, 8, 3, 0xf87ee888, 4),
   CASE("loops that wait",            code_wait, 8, 4, 0xd4aec4ef, 4),
   CASE("no branch in RAM",          code_run_nothing, 4, 0, 1, 0),
   CASE("no branch in RAM, Thumb",   code_run_nothing_thumb, 4, 0, 1, 0),
   CASE("more branches than fit",    code_run_branches, 4, 0, 1, 0),
   CASE("the reserved condition",    code_run_reserved, 4, 0, 1, 0),
   CASE("long conditional code",     code_run_long, 4, 0, 1, 0),
   CASE("indirect branches only",     code_run_indirect, 4, 0, 1, 0),
   CASE("code that writes itself",    code_writes_itself, 120, 0, 0x802c80, 0x02000000),
   CASE("stores to fetched code",     code_fetched,       4, 0, 72, 72),
   CASE("flags over a branch, ARM",   code_flags_arm,   120, 1, 0, 0),
   CASE("flags over a branch, Thumb", code_flags_thumb, 120, 1, 0, 0),
   CASE("flags over a branch and an interrupt, ARM",
         code_flags_arm_irq,   120, 1, 0, 0),
   CASE("flags over a branch and an interrupt, Thumb",
         code_flags_thumb_irq, 120, 1, 0, 0)
};

static int use_drc;
static int fails;

static void log_cb(enum retro_log_level l, const char *f, ...)
{
   (void)l;
   (void)f;
}

static bool env(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_VARIABLE:
         {
            struct retro_variable *v = (struct retro_variable*)data;
            v->value = NULL;
            if (!strcmp(v->key, "gpsp_bios"))
               v->value = "builtin";
            else if (!strcmp(v->key, "gpsp_drc"))
               v->value = use_drc ? "enabled" : "disabled";
            return v->value != NULL;
         }
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback*)data)->log = log_cb;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char**)data = ".";
         return true;
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         return true;
      default:
         break;
   }
   return false;
}

/* First pixel of lines 10 and 100 of the last frame */
static u32 pixels[2];

static void video_cb(const void *d, unsigned w, unsigned h, size_t p)
{
   unsigned short a, b;
   (void)w;
   if (!d || h <= 100)
      return;
   memcpy(&a, (const unsigned char*)d + 10 * p, sizeof(a));
   memcpy(&b, (const unsigned char*)d + 100 * p, sizeof(b));
   pixels[0] = a;
   pixels[1] = b;
}
static void audio_cb(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t audio_batch_cb(const int16_t *d, size_t f) { (void)d; return f; }
static void poll_cb(void) { }
static int16_t state_cb(unsigned a, unsigned b, unsigned c, unsigned d)
{
   (void)a; (void)b; (void)c; (void)d;
   return 0;
}

#ifndef _WIN32
/* A core that never returns from retro_run() fails the case. */
static void stuck(int sig)
{
   static const char msg[] = "FAIL the core did not return\n";
   (void)sig;
   if (write(1, msg, sizeof(msg) - 1) < 0)
      _exit(2);
   _exit(1);
}
#endif

static void write_rom(const struct cpu_case *t)
{
   static unsigned char rom[0x100000];
   unsigned i, c = 0;
   FILE *f;
   memset(rom, 0, sizeof(rom));
   /* b 0x080000C0 */
   rom[0] = 0x2E; rom[3] = 0xEA;
   memcpy(rom + 0xA0, "CPUTEST     ZZZZ", 16);
   rom[0xB2] = 0x96;
   for (i = 0xA0; i < 0xBD; i++)
      c -= rom[i];
   rom[0xBD] = (unsigned char)(c - 0x19);
   for (i = 0; i < t->words; i++)
   {
      rom[0xC0 + i * 4 + 0] = (unsigned char)(t->code[i]);
      rom[0xC0 + i * 4 + 1] = (unsigned char)(t->code[i] >> 8);
      rom[0xC0 + i * 4 + 2] = (unsigned char)(t->code[i] >> 16);
      rom[0xC0 + i * 4 + 3] = (unsigned char)(t->code[i] >> 24);
   }
   f = fopen(ROM_PATH, "wb");
   if (!f || fwrite(rom, 1, t->rom_size, f) != t->rom_size)
      exit(2);
   fclose(f);
}

static u32 ram_word(unsigned n)
{
   const unsigned char *m =
      (const unsigned char*)retro_get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
   m += n * 4;
   return m[0] | (m[1] << 8) | (m[2] << 16) | ((u32)m[3] << 24);
}

static void run(const struct cpu_case *t)
{
   struct retro_game_info gi;
   unsigned n;
   u32 w0, w1;
   int ok;

   write_rom(t);
   pixels[0] = pixels[1] = 0;
   memset(&gi, 0, sizeof(gi));
   gi.path = ROM_PATH;
   retro_set_environment(env);
   retro_set_video_refresh(video_cb);
   retro_set_audio_sample(audio_cb);
   retro_set_audio_sample_batch(audio_batch_cb);
   retro_set_input_poll(poll_cb);
   retro_set_input_state(state_cb);
   retro_init();
   if (!retro_load_game(&gi))
   {
      printf("FAIL load\n");
      exit(2);
   }
#ifndef _WIN32
   signal(SIGALRM, stuck);
   alarm(120);
#endif
   for (n = 0; n < t->frames; n++)
      retro_run();
#ifndef _WIN32
   alarm(0);
#endif
   w0 = (t->counts == 2) ? pixels[0] : ram_word(0);
   w1 = (t->counts == 2) ? pixels[1] : ram_word(1);
   retro_unload_game();
   retro_deinit();

   if (t->counts == 1)
      ok = (w0 == 0 && w1 != 0);
   else
      ok = (w0 == t->expect[0] && w1 == t->expect[1]);
   printf("%s %s (%s): %08x %08x\n", ok ? "ok  " : "FAIL", t->name,
         use_drc ? "dynarec" : "interpreter", w0, w1);
   fflush(stdout);
   if (!ok)
      fails++;
}

int main(void)
{
   unsigned i;
   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
   {
      use_drc = 0;
      if (cases[i].counts != 4)
         run(&cases[i]);
#ifdef HAVE_DYNAREC
      if (cases[i].counts == 3)
         continue;
      use_drc = 1;
      run(&cases[i]);
#endif
   }
   remove(ROM_PATH);
   printf(fails ? "%d FAILED\n" : "all passed\n", fails);
   return fails ? 1 : 0;
}
