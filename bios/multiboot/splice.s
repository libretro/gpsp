@ open_gba_bios.bin with MultiBoot in it: the BIOS as it is, two of its words
@ replaced, and ../source/multiboot.s in the free space at the end.

	.set swi_SoftReset, 0x1804	@ where these are in open_gba_bios.bin
	.set init, 0x1830

	.global _start
_start:
	.incbin "../open_gba_bios.bin", 0, 0x144
	.word   swi_MultiBoot		@ SWI 25h, in swi_branch_table
	.incbin "../open_gba_bios.bin", 0x148, 0x164 - 0x148
	.word   bios_BootHook		@ where the reset vector goes after the logo
	.incbin "../open_gba_bios.bin", 0x168, 0x2440 - 0x168
	.include "../source/multiboot.s"
	.org    0x4000
