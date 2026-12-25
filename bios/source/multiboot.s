@ MultiBoot for the built-in GBA BIOS: SWI 25h, which sends a program to the
@ consoles on the link cable, and the receiver that the BIOS starts instead of
@ the cartridge when Start and Select are held at boot.
@
@ This program is free software; you can redistribute it and/or
@ modify it under the terms of the GNU General Public License
@ as published by the Free Software Foundation; either version 2
@ of the License, or (at your option) any later version.
@
@ This program is distributed in the hope that it will be useful,
@ but WITHOUT ANY WARRANTY; without even the implied warranty of
@ MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
@ GNU General Public License for more details.
@
@ You should have received a copy of the GNU General Public License
@ along with this program; if not, write to the Free Software
@ Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
@
@ The protocol is the one GBATEK describes under "BIOS Multi Boot" and
@ "Multiboot Transfer Protocol". The game that sends does the first part (the
@ 62xx, 61xx, 63pp and 64hh words and the header) by itself, then calls the SWI.
@
@ This is assembly so that the block in open_gba_bios.bin is the same whatever
@ the compiler: see ../multiboot/Makefile. It runs from ROM and has no data.

	.arm
	.align 2

	.equ IO,        0x04000100	@ r10 holds this throughout
	.equ SIODATA32, 0x20		@ also SIOMULTI0, the parent's word
	.equ SIOMULTI1, 0x22
	.equ SIOMULTI2, 0x24
	.equ SIOMULTI3, 0x26
	.equ SIOCNT,    0x28
	.equ SIOSEND,   0x2A
	.equ KEYINPUT,  0x30
	.equ RCNT,      0x34

	.equ KEY_MULTI,  0x6465646F
	.equ KEY_NORMAL, 0x43202F2F
	.equ CRC_MULTI,  0xA517
	.equ CRC_NORMAL, 0xC37B
	.equ ADDRESS,    0xFE000000 - 0xC0
	.equ MAX_LENGTH, 0x3FF40
	.equ TRIES,      0x1000		@ how often to ask for 0075
	.equ PATIENCE,   128		@ frames a receiver waits for the next word

@ MultiBootParam
	.equ P_HANDSHAKE,   0x14
	.equ P_CLIENT_DATA, 0x19
	.equ P_PALETTE,     0x1C
	.equ P_CLIENT_BIT,  0x1E
	.equ P_SRC,         0x20
	.equ P_END,         0x24

@ One transfer of r0, in multiplayer mode if r11 is 0, else in normal mode with
@ r11 for SIOCNT. The words of clients 1 to 3 come back in r0 to r2.
transfer:
	mov     r3, #0x100000
	cmp     r11, #0
	streqh  r0, [r10, #SIOSEND]
	ldreqh  r12, [r10, #SIOCNT]
	strne   r0, [r10, #SIODATA32]
	strneh  r11, [r10, #SIOCNT]
	movne   r12, r11
	orr     r12, r12, #0x80
	strh    r12, [r10, #SIOCNT]
1:	ldrh    r12, [r10, #SIOCNT]
	tst     r12, #0x80
	beq     2f
	subs    r3, r3, #1
	bne     1b
2:	ldrh    r0, [r10, #SIOMULTI1]
	ldrh    r1, [r10, #SIOMULTI2]
	ldrh    r2, [r10, #SIOMULTI3]
	bx      lr

@ r0 = the low byte of r0, and above it a byte from each client's last word:
@ FFh for those that are not in r12.
pack_answers:
	ldrh    r1, [r10, #SIOMULTI1]
	ldrh    r2, [r10, #SIOMULTI2]
	ldrh    r3, [r10, #SIOMULTI3]
@ The same with the bytes in r1 to r3
pack:
	tst     r12, #2
	moveq   r1, #0xFF
	tst     r12, #4
	moveq   r2, #0xFF
	tst     r12, #8
	moveq   r3, #0xFF
	and     r0, r0, #0xFF
	and     r1, r1, #0xFF
	and     r2, r2, #0xFF
	orr     r0, r0, r1, lsl #8
	orr     r0, r0, r2, lsl #16
	orr     r0, r0, r3, lsl #24
	bx      lr

@ Adds r0 to the CRC in r9, with the polynomial in r4
crc_word:
	eor     r9, r9, r0
	mov     r3, #32
1:	movs    r9, r9, lsr #1
	eorcs   r9, r9, r4
	subs    r3, r3, #1
	bne     1b
	bx      lr

@---------------------------------------------------------------------------------
@ r0: MultiBootParam. r1: 0 normal mode at 256 KHz, 1 multiplayer mode, 2 normal
@ mode at 2 MHz. Returns 0 when every client has the program, else 1.
	.global swi_MultiBoot
	.type swi_MultiBoot STT_FUNC
swi_MultiBoot:
@---------------------------------------------------------------------------------
	cmp     r1, #2
	bhi     invalid
	ldr     r2, [r0, #P_SRC]
	ldr     r3, [r0, #P_END]
	cmp     r3, r2
	bls     invalid
	sub     r3, r3, r2
	cmp     r3, #0xD0
	blo     invalid
	ldr     r12, =MAX_LENGTH
	cmp     r3, r12
	bhi     invalid
	tst     r3, #3
	bne     invalid

	stmfd   sp!, {r4-r11, lr}
	sub     sp, sp, #16		@ SIOCNT, clients, f, key
	mov     r4, r0
	mov     r5, r2
	mov     r7, r3
	ldr     r10, =IO
	ldrh    r2, [r10, #SIOCNT]
	str     r2, [sp]

	cmp     r1, #1
	mov     r12, #2			@ normal mode has one client
	ldreqb  r12, [r4, #P_CLIENT_BIT]
	ands    r12, r12, #0x0E
	moveq   r12, #2
	str     r12, [sp, #4]
	cmp     r1, #1
	moveq   r11, #0
	ldrne   r11, =0x1001
	orrhi   r11, r11, #2
	andeq   r2, r2, #3		@ at the speed that the game set
	orreq   r2, r2, #0x2000
	streqh  r2, [r10, #SIOCNT]

	@ The clients need 1/16 second after the 64hh that the game sent
	mov     r2, #4
	mov     r3, #0x04000000
1:	ldrh    r0, [r3, #6]
	cmp     r0, #160
	bhs     1b
2:	ldrh    r0, [r3, #6]
	cmp     r0, #160
	blo     2b
	subs    r2, r2, #1
	bne     1b

	@ The length, and each client's random byte for the CRC
	mov     r0, r7, lsr #2
	sub     r0, r0, #0x34
	bl      transfer
	ldr     r12, [sp, #4]
	ldrb    r0, [r4, #P_HANDSHAKE]
	bl      pack_answers
	str     r0, [sp, #8]

	ldrb    r0, [r4, #P_PALETTE]
	ldrb    r1, [r4, #P_CLIENT_DATA]
	ldrb    r2, [r4, #P_CLIENT_DATA + 1]
	ldrb    r3, [r4, #P_CLIENT_DATA + 2]
	bl      pack
	mov     r8, r0
	ldr     r6, =ADDRESS

	cmp     r11, #0
	ldreq   r0, =KEY_MULTI
	ldrne   r0, =KEY_NORMAL
	str     r0, [sp, #12]
	ldreq   r4, =CRC_MULTI
	ldrne   r4, =CRC_NORMAL
	ldreq   r9, =0xFFF8
	ldrne   r9, =0xC387

3:	ldrb    r0, [r5], #1
	ldrb    r1, [r5], #1
	ldrb    r2, [r5], #1
	ldrb    r3, [r5], #1
	orr     r0, r0, r1, lsl #8
	orr     r0, r0, r2, lsl #16
	orr     r0, r0, r3, lsl #24
	bl      crc_word
	ldr     r1, =0x6F646573
	mul     r2, r8, r1
	add     r8, r2, #1
	ldr     r1, [sp, #12]
	eor     r0, r0, r6
	eor     r0, r0, r8
	eor     r0, r0, r1
	sub     r6, r6, #4
	cmp     r11, #0
	bne     4f
	str     r0, [sp, #12]		@ the key's place, for the high half
	bl      transfer		@ the low half
	ldrh    r0, [sp, #14]
	ldr     r1, =KEY_MULTI
	str     r1, [sp, #12]
4:	bl      transfer
	subs    r7, r7, #4
	bne     3b

	ldr     r0, [sp, #8]
	bl      crc_word
	mov     r9, r9, lsl #16
	mov     r9, r9, lsr #16

	@ Until every client has the whole program
	mov     r7, #TRIES
5:	mov     r0, #0x65
	bl      transfer
	mov     r3, #0x75
	bl      all_said
	beq     6f
	subs    r7, r7, #1
	bne     5b
	b       7f			@ with r4, the polynomial, for a failure

6:	mov     r0, #0x66
	bl      transfer
	mov     r0, r9
	bl      transfer
	mov     r3, r9
	bl      all_said
	moveq   r4, #0
7:	ldr     r1, [sp]
	bic     r1, r1, #0x80
	strh    r1, [r10, #SIOCNT]
	cmp     r4, #0
	movne   r4, #1
	mov     r0, r4
	add     sp, sp, #16
	ldmfd   sp!, {r4-r11, lr}
	bx      lr

invalid:
	mov     r0, #1
	bx      lr

@ EQ if the word of every client, in r0 to r2, is r3
all_said:
	ldr     r12, [sp, #4]
	tst     r12, #2
	cmpne   r0, r3
	bxne    lr
	tst     r12, #4
	cmpne   r1, r3
	bxne    lr
	tst     r12, #8
	cmpne   r2, r3
	bx      lr

@---------------------------------------------------------------------------------
@ Where the BIOS goes after its logo
	.global bios_BootHook
	.type bios_BootHook STT_FUNC
bios_BootHook:
@---------------------------------------------------------------------------------
	ldr     r10, =IO
	ldrh    r0, [r10, #KEYINPUT]
	tst     r0, #0x0C		@ Start and Select, 0 when held
	bne     swi_SoftReset

	mov     r0, #0
	add     r1, r10, #0x100
	strh    r0, [r1, #0x08]		@ IME
	strh    r0, [r1]		@ IE

@ r7: our bit. r11: our number. r12: the clients that take part.
receive:
	mov     r0, #0
	strh    r0, [r10, #RCNT]
	ldr     r0, =0x2003
	strh    r0, [r10, #SIOCNT]
	orr     r0, r0, #0x4000		@ for the flag in IF
	strh    r0, [r10, #SIOCNT]
	add     r1, r10, #0x100
	mov     r0, #0x80
	strh    r0, [r1, #2]

	@ 62xx until 61xx names us. Our number is there after a transfer.
	mov     r0, #0
1:	bl      next_word
	ldrh    r11, [r10, #SIOCNT]
	mov     r11, r11, lsr #4
	ands    r11, r11, #3
	moveq   r0, #0
	beq     1b
	mov     r1, #1
	mov     r7, r1, lsl r11
	and     r12, r0, #0x0E
	mov     r2, r0, lsr #8
	orr     r0, r7, #0x7200
	cmp     r2, #0x61
	bne     1b
	tst     r12, r7
	beq     1b

	@ The header, each answer with the number of halfwords left
	mov     r5, #0x02000000
	mov     r6, #0x60
2:	orr     r0, r7, r6, lsl #8
	bl      next_word_soon
	strh    r0, [r5], #2
	subs    r6, r6, #1
	bne     2b

	@ 62xx, 63pp until every client gave its byte, 64hh
	mov     r0, r7
3:	bl      next_word_soon
	mov     r1, r0, lsr #8
	cmp     r1, #0x64
	beq     4f
	cmp     r1, #0x63
	andeq   r8, r0, #0xFF
	ldreq   r0, =0x73C0
	orreq   r0, r0, r11
	orrne   r0, r7, #0x7200
	b       3b
4:	mov     r9, r0			@ hh
	mov     r0, r8
	bl      pack_answers
	mov     r8, r0

	@ The length
	ldr     r0, =0x7370
	orr     r0, r0, r11
	bl      next_word_soon
	add     r0, r0, #0x34
	mov     r7, r0, lsl #2
	ldr     r1, =MAX_LENGTH
	cmp     r7, r1
	bhi     receive
	mov     r0, r9
	bl      pack_answers
	mov     r12, r0

	ldr     r4, =CRC_MULTI
	ldr     r9, =0xFFF8
	ldr     r6, =ADDRESS
5:	mov     r0, r5			@ 0x020000C0 at first
	bl      next_word_soon
	strh    r0, [r5]
	add     r0, r5, #2
	bl      next_word_soon
	strh    r0, [r5, #2]
	ldr     r0, [r5]
	ldr     r1, =0x6F646573
	mul     r2, r8, r1
	add     r8, r2, #1
	ldr     r1, =KEY_MULTI
	eor     r0, r0, r6
	eor     r0, r0, r8
	eor     r0, r0, r1
	str     r0, [r5], #4
	sub     r6, r6, #4
	bl      crc_word
	subs    r7, r7, #4
	bne     5b

	mov     r0, r12
	bl      crc_word
	mov     r9, r9, lsl #16
	mov     r9, r9, lsr #16

	@ 0065, which we answer with 0075, then 0066 and the CRC
	mov     r0, r5
6:	bl      next_word_soon
	cmp     r0, #0x66
	beq     7f
	cmp     r0, #0x65
	mov     r1, r0, lsr #8
	moveq   r0, #0x75
	beq     6b
	cmp     r1, #0x62		@ the parent started again
	beq     receive
	mov     r0, r5
	b       6b
7:	mov     r0, r9
	bl      next_word_soon
	cmp     r0, r9
	bne     receive

	@ Tell the program that it came over the cable, and to which client
	mov     r5, #0x02000000
	mov     r0, #3
	strb    r0, [r5, #0xC4]
	strb    r11, [r5, #0xC5]
	ldr     r0, =0x2003
	strh    r0, [r10, #SIOCNT]
	add     r1, r10, #0x100
	mov     r0, #0x80
	strh    r0, [r1, #2]
	mov     r3, #0x04000000
	bl      init
	ldmdb   r3, {r0-r12}
	mov     r0, #0x1F
	msr     cpsr_cf, r0
	mov     r0, #0
	mov     lr, #0x02000000
	add     lr, lr, #0xC0
	bx      lr

@ The parent's word in r0, from the next transfer, in which we say r0. After
@ PATIENCE frames without one, next_word_soon gives up and starts again.
next_word:
	mov     r3, #0
	b       1f
next_word_soon:
	mov     r3, #PATIENCE
1:	strh    r0, [r10, #SIOSEND]
	mov     r2, #1
2:	add     r1, r10, #0x100
	ldrh    r1, [r1, #2]
	tst     r1, #0x80
	bne     3f
	sub     r1, r10, #0x100
	ldrh    r1, [r1, #6]
	cmp     r1, #160
	movlo   r2, #0
	blo     2b
	cmp     r2, #0
	bne     2b
	mov     r2, #1
	subs    r3, r3, #1
	bne     2b
	b       receive
3:	mov     r0, #0x80
	add     r1, r10, #0x100
	strh    r0, [r1, #2]
	ldrh    r0, [r10, #SIODATA32]
	bx      lr

	.ltorg
