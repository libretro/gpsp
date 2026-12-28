# gameplaySP
#
# Copyright (C) 2006 Exophase <exophase@gmail.com>
#
# This program is free software; you can redistribute it and/or
# modify it under the terms of the GNU General Public License as
# published by the Free Software Foundation; either version 2 of
# the License, or (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
# General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program; if not, write to the Free Software
# Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA

#include "../gpsp_config.h"

// This is also defined in sys/asm.h but doesn't seem portable?
#ifdef __mips64
  .set mips64
  #define SZREG 8
  #define REG_L ld
  #define REG_S sd
#else
  .set mips32r2
  #define SZREG 4
  #define REG_L lw
  #define REG_S sw
#endif

#define defsymbl(symbol) \
.type symbol, %function ;\
.global symbol ;         \
symbol:

#define defobj(symbol) \
.type symbol, %object ;\
.global symbol ;       \
symbol:


.align 4

# MIPS register layout:

# $0 - constant zero
# $1 - temporary
# $2 - temporary / return value
# $3 - ARM r0 (not saved)
# $4 - temporary / function argument 0
# $5 - temporary / function argument 1
# $6 - temporary / function argument 2
# $7 - ARM r1 (not saved)
# $8 - ARM r2 (not saved)
# $9 - ARM r3 (not saved)
# $10 - ARM r4 (not saved)
# $11 - ARM r5 (not saved)
# $12 - ARM r6 (not saved)
# $13 - ARM r7 (not saved)
# $14 - ARM r8 (not saved)
# $15 - ARM r9 (not saved)
# $16 - ARM machine state pointer (saved)
# $17 - cycle counter (saved)
# $18 - ARM r10 (saved)
# $19 - block start address (roughly r15) (saved)
# $20 - ARM negative register (saved)
# $21 - ARM zero register (saved)
# $22 - ARM carry register (saved)
# $23 - ARM overflow register (saved)
# $24 - ARM r11 (not saved)
# $25 - ARM r12 (not saved)
# $26 - kernel temporary 0
# $27 - kernel temporary 1
# $28 - ARM r13 (saved)
# $29 - stack pointer
# $30 - ARM r14 (saved)
# $31 - return address

.equ REG_R0,              (0 * 4)
.equ REG_R1,              (1 * 4)
.equ REG_R2,              (2 * 4)
.equ REG_R3,              (3 * 4)
.equ REG_R4,              (4 * 4)
.equ REG_R5,              (5 * 4)
.equ REG_R6,              (6 * 4)
.equ REG_R7,              (7 * 4)
.equ REG_R8,              (8 * 4)
.equ REG_R9,              (9 * 4)
.equ REG_R10,             (10 * 4)
.equ REG_R11,             (11 * 4)
.equ REG_R12,             (12 * 4)
.equ REG_R13,             (13 * 4)
.equ REG_R14,             (14 * 4)
.equ REG_PC,              (15 * 4)
.equ REG_CPSR,            (16 * 4)
.equ CPU_MODE,            (17 * 4)
.equ CPU_HALT_STATE,      (18 * 4)

.equ REG_BUS_VALUE,       (19 * 4)
.equ REG_N_FLAG,          (20 * 4)
.equ REG_Z_FLAG,          (21 * 4)
.equ REG_C_FLAG,          (22 * 4)
.equ REG_V_FLAG,          (23 * 4)
.equ REG_SLEEP_CYCLES,    (24 * 4)
.equ OAM_UPDATED,         (25 * 4)
.equ REG_SAVE,            (26 * 4)
.equ REG_SAVE2,           (27 * 4)
.equ REG_SAVE3,           (28 * 4)
.equ REG_SAVE4,           (29 * 4)
.equ GP_SAVE,             (30 * 4)
.equ GP_SAVE_HI,          (31 * 4)

.equ CPU_ALERT_HALT,      (1 << 0)
.equ CPU_ALERT_SMC,       (1 << 1)
.equ CPU_ALERT_IRQ,       (1 << 2)

.equ SPSR_BASE,           (0x100 + 0x400 * 3)
.equ REGMODE_BASE,        (SPSR_BASE + 24)
.equ SUPERVISOR_MODE,     (0x13)
.equ SUPERVISOR_SPSR,     (3 * 4 + SPSR_BASE)
.equ SUPERVISOR_LR,       ((3 * (7 * 4)) + (6 * 4) + REGMODE_BASE)
.equ FNPTRS_MEMOPS,       (REGMODE_BASE + 196)
.equ FNPTRS_BASE,         (FNPTRS_MEMOPS + 960*2)
.equ IBTC_OFF,            (FNPTRS_BASE + 13*4)

#define reg_cycles        $17

.set noat
.set noreorder

# make sure $16 has the register base for these macros

#ifdef MIPS_HAS_R2_INSTS
  .macro collapse_flag flag_reg, shift
    ins $2, $\flag_reg, \shift, 1    # insert flag into CPSR
  .endm

  .macro extract_flag shift, flag_reg
    ext $\flag_reg, $1, \shift, 1   # extract flag from CPSR
  .endm
#else
  .macro collapse_flag flag_reg, shift
    sll $1, $\flag_reg, \shift
    or  $2, $2, $1
  .endm

  .macro extract_flag shift, flag_reg
    srl $\flag_reg, $1, \shift
    andi $\flag_reg, $\flag_reg, 1
  .endm
#endif

.macro collapse_flags
  lw $2, REG_CPSR($16)            # load CPSR
  andi $2, $2, 0xFF               # isolate lower 8bits
  collapse_flag 20, 31            # store flags
  collapse_flag 21, 30
  collapse_flag 22, 29
  collapse_flag 23, 28
  sw $2, REG_CPSR($16)            # store CPSR
.endm

.macro extract_flags_body         # extract flags from $1
  extract_flag 31, 20             # load flags
  extract_flag 30, 21
  extract_flag 29, 22
  extract_flag 28, 23
.endm

.macro extract_flags
  lw $1, REG_CPSR($16)            # load CPSR
  extract_flags_body
.endm

.macro save_registers
  sw $3, REG_R0($16)
  sw $7, REG_R1($16)
  sw $8, REG_R2($16)
  sw $9, REG_R3($16)
  sw $10, REG_R4($16)
  sw $11, REG_R5($16)
  sw $12, REG_R6($16)
  sw $13, REG_R7($16)
  sw $14, REG_R8($16)
  sw $15, REG_R9($16)
  sw $24, REG_R11($16)
  sw $25, REG_R12($16)

  sw $18, REG_R10($16)
  sw $28, REG_R13($16)
  sw $30, REG_R14($16)
.endm

.macro restore_registers
  lw $3, REG_R0($16)
  lw $7, REG_R1($16)
  lw $8, REG_R2($16)
  lw $9, REG_R3($16)
  lw $10, REG_R4($16)
  lw $11, REG_R5($16)
  lw $12, REG_R6($16)
  lw $13, REG_R7($16)
  lw $14, REG_R8($16)
  lw $15, REG_R9($16)
  lw $24, REG_R11($16)
  lw $25, REG_R12($16)

  lw $18, REG_R10($16)
  lw $28, REG_R13($16)
  lw $30, REG_R14($16)
.endm

# PIC ABI mandates to jump to target via $t9

#if defined(PIC) || defined(__PIC__)
.macro cfncall target, targetid
  lw $t9, (FNPTRS_BASE + \targetid * 4)($16)
  jalr $t9
  REG_L $28, GP_SAVE($16)
.endm
#else
.macro cfncall target, targetid
  jal \target
  REG_L $28, GP_SAVE($16)
.endm
#endif


# Process a hardware event. Since an interrupt might be
# raised we have to check if the PC has changed.

# $4: next address
# $16: register base
# $17: cycle counter

.balign 64

# This gets called every time the cycle counter runs out
# (checked at every branch/jump)
defsymbl(mips_update_gba)
  sw $4, REG_PC($16)              # current PC = $4

  sw $ra, REG_SAVE2($16)          # save return addr
  collapse_flags                  # update cpsr
  save_registers                  # save registers
  move $4, reg_cycles             # Remaining cycles as asg0
  cfncall update_gba_dynarec, 0           # process the next event

  bltz $2, return_to_main         # Exit if a frame is complete (bit 31 is set)

  and reg_cycles, $2, 0x7FFF      # update new cycle count (ret value)

  sll $1, $2, 1                   # Check bit 30 now (PC changed)
  bltz $1, lookup_pc
  lw $ra, REG_SAVE2($16)          # restore return address

  restore_registers

  jr $ra                          # if not, go back to caller
  nop


# Processes cheats whenever we hit the master PC
defsymbl(mips_cheat_hook)
  sw $ra, REG_SAVE2($16)
  save_registers
  cfncall process_cheats, 8
  lw $ra, REG_SAVE2($16)
  restore_registers
  jr $ra
  nop


# Loads the main context and returns to it.
# ARM regs must be saved before branching here
return_to_main:
  REG_L $28, GP_SAVE($16)            # Restore previous state
  REG_L $s0,  4*SZREG($sp)
  REG_L $s1,  5*SZREG($sp)
  REG_L $s2,  6*SZREG($sp)
  REG_L $s3,  7*SZREG($sp)
  REG_L $s4,  8*SZREG($sp)
  REG_L $s5,  9*SZREG($sp)
  REG_L $s6, 10*SZREG($sp)
  REG_L $s7, 11*SZREG($sp)
  REG_L $fp, 12*SZREG($sp)
  REG_L $ra, 13*SZREG($sp)
  jr $ra                          # Return to main
  addiu $sp, $sp, 112             # Restore stack pointer (delay slot)

# Perform an indirect branch.

# $4: GBA address to branch to

# A hit in the indirect branch target cache jumps straight to the translated
# block, with the guest registers still in place. The cache maps a guest PC
# and mode to a host address: 1024 entries of {key, address} after the
# function pointers, keyed Thumb = pc | 1, ARM = (pc & ~3) | 2 (zero never
# matches), cleared by flush_translation_cache_ram/rom.
# Uses $1, $2, $5 and $6; the key waits in REG_SAVE across the C lookup.

.macro ibtc_entry_addr
  srl $6, $5, 12
  xor $6, $6, $5                  # hash the key
  andi $6, $6, 0x7FE              # 10 bit index, times two
  sll $6, $6, 2                   # 8 byte entries
  addu $6, $6, $16
.endm

.macro ibtc_branch target, targetid
  ibtc_entry_addr
  lw $1, IBTC_OFF($6)             # cached key
  bne $1, $5, 9f                  # miss: look it up
  lw $2, (IBTC_OFF + 4)($6)       # host address (delay slot)
  jr $2
  nop
9:
  sw $5, REG_SAVE($16)
  save_registers
  cfncall \target, \targetid
  restore_registers
  lw $5, REG_SAVE($16)
  beq $2, $0, 8f                  # failed lookups are not cached
  nop
  ibtc_entry_addr
  sw $5, IBTC_OFF($6)
  sw $2, (IBTC_OFF + 4)($6)
8:
  jr $2                           # $2 = value returned
  nop
.endm

.macro ibtc_key_arm
  srl $5, $4, 2
  sll $5, $5, 2
  ori $5, $5, 2
.endm

.macro ibtc_key_thumb
  ori $5, $4, 1
.endm

# A program that only has such branches gets no events from the direct ones. So
# these look too, but only if the last one is long overdue.

.macro indirect_check_events target
  slti $1, reg_cycles, -4096
  bne $1, $0, \target
  nop
.endm

indirect_event_arm:
  srl $4, $4, 2
  j indirect_event
  sll $4, $4, 2                   # (delay slot)
indirect_event_thumb:
  srl $4, $4, 1
  sll $4, $4, 1
indirect_event:
  sw $4, REG_PC($16)
  collapse_flags
  save_registers
  move $4, reg_cycles
  cfncall update_gba_dynarec, 0
  bltz $2, return_to_main         # Exit if a frame is complete (bit 31 is set)
  and reg_cycles, $2, 0x7FFF      # (delay slot)
  j lookup_pc
  nop

defsymbl(mips_indirect_branch_arm)
  indirect_check_events indirect_event_arm
  ibtc_key_arm
  ibtc_branch block_lookup_address_arm, 1

defsymbl(mips_indirect_branch_thumb)
  indirect_check_events indirect_event_thumb
  ibtc_key_thumb
  ibtc_branch block_lookup_address_thumb, 2

defsymbl(mips_indirect_branch_dual)
  andi $1, $4, 1
  bne $1, $0, 1f
  lw $2, REG_CPSR($16)            # (delay slot)
  addiu $4, $4, 2                 # two LSB are cleared after
  addiu $1, $0, -33
  and $2, $2, $1                  # going to ARM mode
  sw $2, REG_CPSR($16)
  indirect_check_events indirect_event_arm
  ibtc_key_arm
  ibtc_branch block_lookup_address_arm, 1
1:
  ori $2, $2, 0x20                # going to Thumb mode
  sw $2, REG_CPSR($16)
  indirect_check_events indirect_event_thumb
  ibtc_key_thumb
  ibtc_branch block_lookup_address_thumb, 2


# Run code outside the BIOS, RAM and ROM in the interpreter. Its entry puts
# the exact guest PC in $4 and jumps here. Guest registers are saved to reg[]
# before C runs and lookup_pc reloads them when returning to translated code.
defsymbl(execute_uncached_arm)
  sw $4, REG_PC($16)
  collapse_flags                  # full CPSR remains in $2
  addiu $1, $zero, -33            # ~(1 << 5)
  and $2, $2, $1                  # force ARM mode
  b execute_uncached_common
  sw $2, REG_CPSR($16)

defsymbl(execute_uncached_thumb)
  sw $4, REG_PC($16)
  collapse_flags                  # full CPSR remains in $2
  ori $2, $2, 0x20               # force Thumb mode
  sw $2, REG_CPSR($16)

execute_uncached_common:
  save_registers
  move $4, reg_cycles
  cfncall execute_arm_uncached, 10

  bltz $2, return_to_main
  and reg_cycles, $2, 0x7FFF      # delay slot; harmless on frame exit

  b lookup_pc
  nop


# Called on I/O writes that have side-effects
defsymbl(write_io_epilogue)
  # Check for SMC, IRQ, and HALT bits
  move $19, $2                    # destroy $19 (saved ~reg_pc) since we won't return
  collapse_flags                  # CPSR needs to be updated

  andi $4, $19, CPU_ALERT_SMC     # check if SMC code happened
  beqz $4, 1f                     # skip if no SMC happened
  nop
  cfncall flush_translation_cache_ram, 4

1:
  andi $4, $19, CPU_ALERT_IRQ     # check if IRQ was raised
  beqz $4, 2f                     # skip if no IRQ was raised
  nop
  cfncall check_and_raise_interrupts, 9

2:
  andi $4, $19, CPU_ALERT_HALT    # check if CPU is halted
  beqz $4, lookup_pc              # continue running if not halted

  # Purposely fallthrough to cpu_sleep_loop, wait for CPU wakeup

cpu_sleep_loop:
  move $4, reg_cycles             # Remaining cycles as asg0
  cfncall update_gba_halt, 3           # process the next event

  bltz $2, return_to_main         # Exit if a frame is complete (bit 31 is set)

  # since no frame was completed, this means CPU is active again.
  # Fall through to lookup_pc to resume execution
  and reg_cycles, $2, 0x7FFF      # update new cycle count (ret value)

lookup_pc:
  extract_flags                   # $1 contains CPSR now
lookup_pc_noflags:
  andi $1, $1, 0x20               # isolate mode bit
  beq $1, $0, 1f                  # if T bit is zero use arm handler
  lw $4, REG_PC($16)              # load PC as arg 0

  cfncall block_lookup_address_thumb, 2  # get Thumb address
  restore_registers
  jr $2                                  # jump to result
  nop
1:
  cfncall block_lookup_address_arm, 1  # get ARM address
  restore_registers
  jr $2                                # jump to result
  nop


defsymbl(smc_write)
  sw $6, REG_PC($16)              # save PC
  save_registers
  cfncall flush_translation_cache_ram, 4
  b lookup_pc_noflags
  lw $1, REG_CPSR($16)            # (delay)


# Return the current cpsr

defsymbl(execute_read_cpsr)
  collapse_flags                  # fold flags into cpsr, put cpsr into $2
  jr $ra                          # return
  nop

# Return the current spsr

defsymbl(execute_read_spsr)
  lw $1, CPU_MODE($16)            # $1 = cpu_mode
  andi $1, $1, 0xF                # remove privilege bits
  sll $1, $1, 2                   # adjust to word offset size
  addu $2, $1, $16
  jr $ra                          # return
  lw $2, SPSR_BASE($2)            # $2 = spsr[cpu_mode] (delay slot)

# Switch into SWI, has to collapse flags
# $4: Current pc

defsymbl(execute_swi)
  sw $ra, REG_SAVE3($16)
  sw $4, SUPERVISOR_LR($16)       # store next PC in the supervisor's LR
  collapse_flags                  # get cpsr in $2
  sw $2, SUPERVISOR_SPSR($16)     # save cpsr in SUPERVISOR_CPSR
  srl $2, $2, 6                   # zero out bottom 6 bits of CPSR
  sll $2, $2, 6
  ori $2, (0x13 | 0x80)           # mode supervisor + disable IRQs
  sw $2, REG_CPSR($16)            # write back CPSR
  save_registers
  li $4, SUPERVISOR_MODE
  cfncall set_cpu_mode, 5         # set the CPU mode to supervisor
  lw $ra, REG_SAVE3($16)
  restore_registers
  la $2, 0xe3a02004               # Update open BUS value
  jr $ra                          # return
  sw $2, REG_BUS_VALUE($16)

# An LDM/STM ^ that transfers the user registers (see arm_block_memory_s)
# $4: opcode
# $5: pc

defsymbl(mips_execute_block_user)
  sw $ra, REG_SAVE3($16)
  save_registers
  cfncall execute_arm_block_user, 11
  lw $ra, REG_SAVE3($16)
  restore_registers
  jr $ra
  nop

# Finds where a block transfer through SP goes (see generate_stack_pointer)
# $4: registers, and bit 16 for a store
# $5: pc
# $6: address
# returns in $5 the distance of its host address from iwram+0x8000

defsymbl(mips_stack_block)
  srl $1, $6, 24
  addiu $2, $1, -3
  beq $2, $0, 1f                  # a mirror of IWRAM
  addiu $2, $1, -2
  bne $2, $0, 2f
  lui $2, 0x3                     # EWRAM, which is 128KB after it

  ori $2, $2, 0xFFFC
  and $5, $6, $2
  addiu $2, $2, -0x3C             # 0x3FFC0: up to 16 words fit
  sltu $1, $2, $5
  bne $1, $0, 2f
  lui $1, 0x2
  jr $ra
  addu $5, $5, $1
1:
  andi $5, $6, 0x7FFC
  sltiu $1, $5, 0x7FC4            # up to 16 words fit
  beq $1, $0, 2f
  nop
  jr $ra
  nop
2:                                # other memory, or it may wrap around
  sw $ra, REG_SAVE3($16)
  save_registers
  cfncall transfer_stack_block, 12
  lw $ra, REG_SAVE3($16)
  restore_registers
  jr $ra
  addu $5, $2, $0

# The same for loads from any address. They are nearly always in memory that has a
# pointer for each 32KB.

defsymbl(mips_block_load)
  srl $1, $6, 24
  addiu $2, $1, -2                # regions 2 to 12, but not 4 (I/O)
  sltiu $2, $2, 11
  beq $2, $0, 2b
  addiu $2, $1, -4
  beq $2, $0, 2b
  andi $1, $6, 0x7FFC
  sltiu $2, $1, 0x7FC4            # up to 16 words fit
  beq $2, $0, 2b
  srl $2, $6, 15
  sll $2, $2, 2
  addu $2, $2, $16
  lw $2, -0x8000($2)              # the map is right before the registers
  beq $2, $0, 2b
  addu $1, $1, $2
  lw $2, (0x1800-0x8000)($16)     # iwram+0x8000, from the map as well
  jr $ra
  subu $5, $1, $2

# Finds where the words of a block store go.
# $6: address (aligned)
# returns a pointer in $5, or 0 if that is not RAM or VRAM, or less than 16 words
# before the end of 32KB

defsymbl(mips_block_store)
  srl $1, $6, 24
  addiu $2, $1, -2
  sltiu $2, $2, 2
  bne $2, $0, 1f                  # EWRAM or IWRAM
  addiu $2, $1, -6
  bne $2, $0, 9f                  # not VRAM
1:
  andi $1, $6, 0x7FFF
  sltiu $2, $1, 0x7FC4            # up to 16 words fit
  beq $2, $0, 9f
  srl $2, $6, 15
  sll $2, $2, 2
  addu $2, $2, $16
  lw $5, -0x8000($2)              # the map of what is read is the same for these
  jr $ra
  addu $5, $5, $1
9:
  jr $ra
  addu $5, $0, $0

# $4: pc to restore to
# returns in $4

defsymbl(execute_spsr_restore)
  lw $1, CPU_MODE($16)            # $1 = cpu_mode
  andi $1, $1, 0xF                # Remove privilege bits

  beq $1, $0, no_spsr_restore     # only restore if the cpu isn't user/sys mode
  sll $2, $1, 2                   # adjust to word offset size (delay)

  addu $2, $2, $16
  lw $1, SPSR_BASE($2)            # $1 = spsr[cpu_mode]
  sw $1, REG_CPSR($16)            # cpsr = spsr[cpu_mode]
  extract_flags_body              # extract flags from $1
  sw $ra, REG_SAVE3($16)
  save_registers
  cfncall execute_spsr_restore_body, 6  # do the dirty work in this C function
  restore_registers
  lw $ra, REG_SAVE3($16)
  jr $ra
  addu $4, $2, $0                 # move return value to $4

no_spsr_restore:
  jr $ra
  nop

# $4: new cpsr
# $5: current PC
# [ra]:   store mask (user)
# [ra+4]: store mask (privileged)

defsymbl(execute_store_cpsr)
  lw $6, CPU_MODE($16)            # $6 = cpu_mode
  andi $6, $6, 0x10               # Get privilege bit
  srl $6, $6, 2                   # Calculate offset
  addu $6, $6, $ra
  lw $6, ($6)                     # Load mask
  addu $ra, $ra, 8                # Real return address

  and $1, $4, $6                  # $1 = new_cpsr & store_mask
  lw $2, REG_CPSR($16)            # $2 = current cpsr
  nor $4, $6, $0                  # $4 = ~store_mask
  and $2, $2, $4                  # $2 = (cpsr & (~store_mask))
  or $1, $1, $2                   # $1 = new cpsr combined with old
  extract_flags_body              # extract flags from $1

  andi $6, $6, 0xff               # Check whether we overwrote mode
  bnez $6, 1f
  sw $1, REG_CPSR($16)            # Store new CPSR (delay slot)

  jr $ra
  nop

1:
  sw $ra, REG_SAVE3($16)
  save_registers
  addu $4, $1, $0                 # load the new CPSR
  cfncall execute_store_cpsr_body, 7   # do the dirty work in this C function

  bnez $2, 2f                     # this could have changed the pc
  nop

  restore_registers
  lw $ra, REG_SAVE3($16)
  jr $ra
  nop

2:
  addu $4, $2, $0                      # load new address in $4
  cfncall block_lookup_address_arm, 1  # GBA address is in $4
  restore_registers                    # restore registers
  jr $2                                # jump to the new address
  nop


# $4: new spsr
# $5: store mask

defsymbl(execute_store_spsr)
  lw $1, CPU_MODE($16)            # $1 = cpu_mode
  andi $1, $1, 0xF                # Remove privilege bits
  sll $1, $1, 2                   # adjust to word offset size
  addu $1, $1, $16
  lw $2, SPSR_BASE($1)            # $2 = spsr[cpu_mode]
  and $4, $4, $5                  # $4 = new_spsr & store_mask
  nor $5, $5, $0                  # $5 = ~store_mask
  and $2, $2, $5                  # $2 = (spsr & (~store_mask))
  or $4, $4, $2                   # $4 = new spsr combined with old
  jr $ra                          # return
  sw $4, SPSR_BASE($1)            # spsr[cpu_mode] = $4 (delay slot)


# $4: cycle counter argument
# $5: pointer to reg

defsymbl(execute_arm_translate_internal)

  addiu $sp, $sp, -112            # Store the main thread context
  REG_S $s0,  4*SZREG($sp)
  REG_S $s1,  5*SZREG($sp)
  REG_S $s2,  6*SZREG($sp)
  REG_S $s3,  7*SZREG($sp)
  REG_S $s4,  8*SZREG($sp)
  REG_S $s5,  9*SZREG($sp)
  REG_S $s6, 10*SZREG($sp)
  REG_S $s7, 11*SZREG($sp)
  REG_S $fp, 12*SZREG($sp)
  REG_S $ra, 13*SZREG($sp)

  move $16, $5
  REG_S $28, GP_SAVE($16)

  move reg_cycles, $4             # load cycle counter register

  extract_flags                   # load flag variables

  # CPU might be sleeping, do not wake ip up!
  lw $1, CPU_HALT_STATE($16)      # check if CPU is sleeping
  bne $1, $0, cpu_sleep_loop      # see if it hasn't changed

  lw $1, REG_CPSR($16)
  and $1, $1, 0x20                # see if Thumb bit is set in flags

  bne $1, $0, 1f
  lw $4, REG_PC($16)              # load PC into $4 (delay)

  cfncall block_lookup_address_arm, 1
  restore_registers               # load initial register values
  jr $2                           # jump to return
  nop

1:
  cfncall block_lookup_address_thumb, 2
  restore_registers               # load initial register values
  jr $2                           # jump to return
  nop

.bss
.align 6

# mips_stack_block needs ewram to be 128KB after iwram+0x8000
defsymbl(iwram)
  .space 0x10000
defsymbl(vram)
  .space 0x18000
defsymbl(ewram)
  .space 0x80000
defsymbl(io_registers)
  .space 0x400

.data
.align 6

defobj(memory_map_read)
  .space 0x8000

# memory_map_read is immediately before arm_reg on purpose (offset used
# to access it, via lw op). We do not use write though.
defobj(reg)
  .space 0x100

# Placed here for easy access
defobj(palette_ram)
  .space 0x400
defobj(palette_ram_converted)
  .space 0x400
defobj(oam_ram)
  .space 0x400
defobj(spsr)
  .space 24     # u32[6]
defobj(reg_mode)
  .space 196    # u32[7][7];

# Here we store:
#  void *tmemld[11][16];  # 10 types of loads
#  void *tmemst[ 4][16];  #  3 types of stores
# Essentially a list of pointers to the different mem load handlers
# Keep them close for a fast patcher.
defobj(tmemld)
  .space 704
defobj(tmemst)
  .space 256
defobj(thnjal)
  .space 960
fnptrs:
  .long update_gba_dynarec             # 0
  .long block_lookup_address_arm       # 1
  .long block_lookup_address_thumb     # 2
  .long update_gba_halt                # 3
  .long flush_translation_cache_ram    # 4
  .long set_cpu_mode                   # 5
  .long execute_spsr_restore_body      # 6
  .long execute_store_cpsr_body        # 7
  .long process_cheats                 # 8
  .long check_and_raise_interrupts     # 9
  .long execute_arm_uncached               # 10
  .long execute_arm_block_user         # 11
  .long transfer_stack_block           # 12
  .org fnptrs + (IBTC_OFF - FNPTRS_BASE)   # an error if there are more of them
defobj(ibtc_table)
  .space 0x2000   # 1024 entries of {key, host address}

#if !defined(MMAP_JIT_CACHE)

# Make this section executable!
.text
#if defined(PSP) || defined(PS2)
  .section .bss
#else
  # Need to mark the section as awx (for Linux)
  .section .jit,"awx",%nobits
#endif
.align 2

defsymbl(rom_translation_cache)
  .space ROM_TRANSLATION_CACHE_SIZE
defsymbl(ram_translation_cache)
  .space RAM_TRANSLATION_CACHE_SIZE

#endif

#if defined(__linux__) && defined(__ELF__)
  .section .note.GNU-stack,"",%progbits
#endif

