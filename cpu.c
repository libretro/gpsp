/* gameplaySP
 *
 * Copyright (C) 2006 Exophase <exophase@gmail.com>
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of
 * the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

#include "common.h"
#include "cpu_instrument.h"

const u8 bit_count[256] =
{
  0, 1, 1, 2, 1, 2, 2, 3, 1, 2, 2, 3, 2, 3, 3, 4, 1, 2, 2, 3, 2, 3, 3,
  4, 2, 3, 3, 4, 3, 4, 4, 5, 1, 2, 2, 3, 2, 3, 3, 4, 2, 3, 3, 4, 3, 4,
  4, 5, 2, 3, 3, 4, 3, 4, 4, 5, 3, 4, 4, 5, 4, 5, 5, 6, 1, 2, 2, 3, 2,
  3, 3, 4, 2, 3, 3, 4, 3, 4, 4, 5, 2, 3, 3, 4, 3, 4, 4, 5, 3, 4, 4, 5,
  4, 5, 5, 6, 2, 3, 3, 4, 3, 4, 4, 5, 3, 4, 4, 5, 4, 5, 5, 6, 3, 4, 4,
  5, 4, 5, 5, 6, 4, 5, 5, 6, 5, 6, 6, 7, 1, 2, 2, 3, 2, 3, 3, 4, 2, 3,
  3, 4, 3, 4, 4, 5, 2, 3, 3, 4, 3, 4, 4, 5, 3, 4, 4, 5, 4, 5, 5, 6, 2,
  3, 3, 4, 3, 4, 4, 5, 3, 4, 4, 5, 4, 5, 5, 6, 3, 4, 4, 5, 4, 5, 5, 6,
  4, 5, 5, 6, 5, 6, 6, 7, 2, 3, 3, 4, 3, 4, 4, 5, 3, 4, 4, 5, 4, 5, 5,
  6, 3, 4, 4, 5, 4, 5, 5, 6, 4, 5, 5, 6, 5, 6, 6, 7, 3, 4, 4, 5, 4, 5,
  5, 6, 4, 5, 5, 6, 5, 6, 6, 7, 4, 5, 5, 6, 5, 6, 6, 7, 5, 6, 6, 7, 6,
  7, 7, 8
};

static const u8 gba_header_logo[156] = {
  0x24, 0xFF, 0xAE, 0x51, 0x69, 0x9A, 0xA2, 0x21, 0x3D, 0x84, 0x82, 0x0A,
  0x84, 0xE4, 0x09, 0xAD, 0x11, 0x24, 0x8B, 0x98, 0xC0, 0x81, 0x7F, 0x21,
  0xA3, 0x52, 0xBE, 0x19, 0x93, 0x09, 0xCE, 0x20, 0x10, 0x46, 0x4A, 0x4A,
  0xF8, 0x27, 0x31, 0xEC, 0x58, 0xC7, 0xE8, 0x33, 0x82, 0xE3, 0xCE, 0xBF,
  0x85, 0xF4, 0xDF, 0x94, 0xCE, 0x4B, 0x09, 0xC1, 0x94, 0x56, 0x8A, 0xC0,
  0x13, 0x72, 0xA7, 0xFC, 0x9F, 0x84, 0x4D, 0x73, 0xA3, 0xCA, 0x9A, 0x61,
  0x58, 0x97, 0xA3, 0x27, 0xFC, 0x03, 0x98, 0x76, 0x23, 0x1D, 0xC7, 0x61,
  0x03, 0x04, 0xAE, 0x56, 0xBF, 0x38, 0x84, 0x00, 0x40, 0xA7, 0x0E, 0xFD,
  0xFF, 0x52, 0xFE, 0x03, 0x6F, 0x95, 0x30, 0xF1, 0x97, 0xFB, 0xC0, 0x85,
  0x60, 0xD6, 0x80, 0x25, 0xA9, 0x63, 0xBE, 0x03, 0x01, 0x4E, 0x38, 0xE2,
  0xF9, 0xA2, 0x34, 0xFF, 0xBB, 0x3E, 0x03, 0x44, 0x78, 0x00, 0x90, 0xCB,
  0x88, 0x11, 0x3A, 0x94, 0x65, 0xC0, 0x7C, 0x63, 0x87, 0xF0, 0x3C, 0xAF,
  0xD6, 0x25, 0xE4, 0x8B, 0x38, 0x0A, 0xAC, 0x72, 0x21, 0xD4, 0xF8, 0x07
};


#define arm_decode_data_proc_reg(opcode)                                      \
  rn = (opcode >> 16) & 0x0F;                                                 \
  rd = (opcode >> 12) & 0x0F;                                                 \
  rm = opcode & 0x0F;                                                         \
  using_register(arm, rd, op_dest);                                           \
  using_register(arm, rn, op_src);                                            \
  using_register(arm, rm, op_src)                                             \

#define arm_decode_data_proc_imm(opcode)                                      \
  rn = (opcode >> 16) & 0x0F;                                                 \
  rd = (opcode >> 12) & 0x0F;                                                 \
  imm_ror = ((opcode >> 8) & 0xF) << 1;                                       \
  ror(imm, opcode & 0xFF, imm_ror);                                           \
  using_register(arm, rd, op_dest);                                           \
  using_register(arm, rn, op_src)                                             \

#define arm_decode_psr_reg(opcode)                                            \
  psr_pfield = ((opcode >> 16) & 1) | ((opcode >> 18) & 2);                   \
  rd = (opcode >> 12) & 0x0F;                                                 \
  rm = opcode & 0x0F;                                                         \
  using_register(arm, rd, op_dest);                                           \
  using_register(arm, rm, op_src)                                             \

#define arm_decode_psr_imm(opcode)                                            \
  psr_pfield = ((opcode >> 16) & 1) | ((opcode >> 18) & 2);                   \
  rd = (opcode >> 12) & 0x0F;                                                 \
  ror(imm, opcode & 0xFF, ((opcode >> 8) & 0x0F) * 2);                        \
  using_register(arm, rd, op_dest)                                            \

#define arm_decode_branchx(opcode)                                            \
  rn = opcode & 0x0F;                                                         \
  using_register(arm, rn, branch_target)                                      \

#define arm_decode_multiply()                                                 \
  rd = (opcode >> 16) & 0x0F;                                                 \
  rn = (opcode >> 12) & 0x0F;                                                 \
  rs = (opcode >> 8) & 0x0F;                                                  \
  rm = opcode & 0x0F;                                                         \
  using_register(arm, rd, op_dest);                                           \
  using_register(arm, rn, op_src);                                            \
  using_register(arm, rm, op_src)                                             \

#define arm_decode_multiply_long()                                            \
  rdhi = (opcode >> 16) & 0x0F;                                               \
  rdlo = (opcode >> 12) & 0x0F;                                               \
  rn = (opcode >> 8) & 0x0F;                                                  \
  rm = opcode & 0x0F;                                                         \
  using_register(arm, rdhi, op_dest);                                         \
  using_register(arm, rdlo, op_dest);                                         \
  using_register(arm, rn, op_src);                                            \
  using_register(arm, rm, op_src)                                             \

#define arm_decode_swap()                                                     \
  rn = (opcode >> 16) & 0x0F;                                                 \
  rd = (opcode >> 12) & 0x0F;                                                 \
  rm = opcode & 0x0F;                                                         \
  using_register(arm, rd, memory_target);                                     \
  using_register(arm, rn, memory_base);                                       \
  using_register(arm, rm, memory_target)                                      \

#define arm_decode_half_trans_r()                                             \
  rn = (opcode >> 16) & 0x0F;                                                 \
  rd = (opcode >> 12) & 0x0F;                                                 \
  rm = opcode & 0x0F;                                                         \
  using_register(arm, rd, memory_target);                                     \
  using_register(arm, rn, memory_base);                                       \
  using_register(arm, rm, memory_offset)                                      \

#define arm_decode_half_trans_of()                                            \
  rn = (opcode >> 16) & 0x0F;                                                 \
  rd = (opcode >> 12) & 0x0F;                                                 \
  offset = ((opcode >> 4) & 0xF0) | (opcode & 0x0F);                          \
  using_register(arm, rd, memory_target);                                     \
  using_register(arm, rn, memory_base)                                        \

#define arm_decode_data_trans_imm()                                           \
  rn = (opcode >> 16) & 0x0F;                                                 \
  rd = (opcode >> 12) & 0x0F;                                                 \
  offset = opcode & 0x0FFF;                                                   \
  using_register(arm, rd, memory_target);                                     \
  using_register(arm, rn, memory_base)                                        \

#define arm_decode_data_trans_reg()                                           \
  rn = (opcode >> 16) & 0x0F;                                                 \
  rd = (opcode >> 12) & 0x0F;                                                 \
  rm = opcode & 0x0F;                                                         \
  using_register(arm, rd, memory_target);                                     \
  using_register(arm, rn, memory_base);                                       \
  using_register(arm, rm, memory_offset)                                      \

#define arm_decode_branch()                                                   \
  br_offset = ((s32)((u32)(opcode << 8))) >> 6                                \


#define thumb_decode_shift()                                                  \
  imm = (opcode >> 6) & 0x1F;                                                 \
  rs = (opcode >> 3) & 0x07;                                                  \
  rd = opcode & 0x07;                                                         \
  using_register(thumb, rd, op_dest);                                         \
  using_register(thumb, rs, op_shift)                                         \

#define thumb_decode_add_sub()                                                \
  rn = (opcode >> 6) & 0x07;                                                  \
  rs = (opcode >> 3) & 0x07;                                                  \
  rd = opcode & 0x07;                                                         \
  using_register(thumb, rd, op_dest);                                         \
  using_register(thumb, rn, op_src);                                          \
  using_register(thumb, rs, op_src)                                           \

#define thumb_decode_add_sub_imm()                                            \
  imm = (opcode >> 6) & 0x07;                                                 \
  rs = (opcode >> 3) & 0x07;                                                  \
  rd = opcode & 0x07;                                                         \
  using_register(thumb, rd, op_src_dest);                                     \
  using_register(thumb, rs, op_src)                                           \

#define thumb_decode_imm()                                                    \
  imm = opcode & 0xFF;                                                        \
  using_register(thumb, ((opcode >> 8) & 0x07), op_dest)                      \

#define thumb_decode_alu_op()                                                 \
  rs = (opcode >> 3) & 0x07;                                                  \
  rd = opcode & 0x07;                                                         \
  using_register(thumb, rd, op_src_dest);                                     \
  using_register(thumb, rs, op_src)                                           \

#define thumb_decode_hireg_op()                                               \
  rs = (opcode >> 3) & 0x0F;                                                  \
  rd = ((opcode >> 4) & 0x08) | (opcode & 0x07);                              \
  using_register(thumb, rd, op_src_dest);                                     \
  using_register(thumb, rs, op_src)                                           \


#define thumb_decode_mem_reg()                                                \
  ro = (opcode >> 6) & 0x07;                                                  \
  rb = (opcode >> 3) & 0x07;                                                  \
  rd = opcode & 0x07;                                                         \
  using_register(thumb, rd, memory_target);                                   \
  using_register(thumb, rb, memory_base);                                     \
  using_register(thumb, ro, memory_offset)                                    \


#define thumb_decode_mem_imm()                                                \
  imm = (opcode >> 6) & 0x1F;                                                 \
  rb = (opcode >> 3) & 0x07;                                                  \
  rd = opcode & 0x07;                                                         \
  using_register(thumb, rd, memory_target);                                   \
  using_register(thumb, rb, memory_base)                                      \


#define thumb_decode_add_sp()                                                 \
  imm = opcode & 0x7F;                                                        \
  using_register(thumb, REG_SP, op_dest)                                      \

#define thumb_decode_branch_cond()                                            \
  br_offset = (s8)(opcode & 0xFF)                                             \

#define thumb_decode_branch()                                                 \
  offset = opcode & 0x07FF                                                    \


/* (The PC reads as the instruction's address + 12 here: see
   arm_data_proc_reg) */
#define get_shift_register(dest)                                              \
  shift = reg[(opcode >> 8) & 0x0F] & 0xFF;                                   \
  using_register(arm, ((opcode >> 8) & 0x0F), op_shift);                      \
  dest = reg[rm]                                                              \


#define calculate_z_flag(dest)                                                \
  z_value = (dest)                                                            \

#define calculate_n_flag(dest)                                                \
  n_value = (dest)                                                            \

#define calculate_c_flag_sub(dest, src_a, src_b, carry)                       \
  c_flag = (carry) ? ((unsigned)src_b <= (unsigned)src_a) :                   \
                     ((unsigned)src_b < (unsigned)src_a);                     \

#define calculate_v_flag_sub(dest, src_a, src_b)                              \
  v_value = (((src_a) ^ (src_b)) & ((src_a) ^ (dest)))

#define calculate_v_flag_add(dest, src_a, src_b)                              \
  v_value = (((src_a) ^ (dest)) & ((src_b) ^ (dest)))

#define calculate_reg_sh()                                                    \
  switch((opcode >> 4) & 0x07)                                                \
  {                                                                           \
    /* LSL imm */                                                             \
    case 0x0:                                                                 \
    {                                                                         \
      reg_sh = reg[rm] << ((opcode >> 7) & 0x1F);                             \
      break;                                                                  \
    }                                                                         \
                                                                              \
    /* LSL reg */                                                             \
    case 0x1:                                                                 \
    {                                                                         \
      get_shift_register(reg_sh);                                             \
      if(shift <= 31)                                                         \
        reg_sh = reg_sh << shift;                                             \
      else                                                                    \
        reg_sh = 0;                                                           \
      break;                                                                  \
    }                                                                         \
                                                                              \
    /* LSR imm */                                                             \
    case 0x2:                                                                 \
    {                                                                         \
      imm = (opcode >> 7) & 0x1F;                                             \
      if(imm == 0)                                                            \
        reg_sh = 0;                                                           \
      else                                                                    \
        reg_sh = reg[rm] >> imm;                                              \
      break;                                                                  \
    }                                                                         \
                                                                              \
    /* LSR reg */                                                             \
    case 0x3:                                                                 \
    {                                                                         \
      get_shift_register(reg_sh);                                             \
      if(shift <= 31)                                                         \
        reg_sh = reg_sh >> shift;                                             \
      else                                                                    \
        reg_sh = 0;                                                           \
      break;                                                                  \
    }                                                                         \
                                                                              \
    /* ASR imm */                                                             \
    case 0x4:                                                                 \
    {                                                                         \
      imm = (opcode >> 7) & 0x1F;                                             \
      reg_sh = reg[rm];                                                       \
                                                                              \
      if(imm == 0)                                                            \
        reg_sh = (s32)reg_sh >> 31;                                           \
      else                                                                    \
        reg_sh = (s32)reg_sh >> imm;                                          \
      break;                                                                  \
    }                                                                         \
                                                                              \
    /* ASR reg */                                                             \
    case 0x5:                                                                 \
    {                                                                         \
      get_shift_register(reg_sh);                                             \
      if(shift <= 31)                                                         \
        reg_sh = (s32)reg_sh >> shift;                                        \
      else                                                                    \
        reg_sh = (s32)reg_sh >> 31;                                           \
      break;                                                                  \
    }                                                                         \
                                                                              \
    /* ROR imm */                                                             \
    case 0x6:                                                                 \
    {                                                                         \
      imm = (opcode >> 7) & 0x1F;                                             \
                                                                              \
      if(imm == 0)                                                            \
        reg_sh = (reg[rm] >> 1) | (c_flag << 31);                             \
      else                                                                    \
        ror(reg_sh, reg[rm], imm);                                            \
      break;                                                                  \
    }                                                                         \
                                                                              \
    /* ROR reg (the count is a byte: it rotates by count % 32) */             \
    case 0x7:                                                                 \
    {                                                                         \
      get_shift_register(reg_sh);                                             \
      ror(reg_sh, reg_sh, shift & 0x1F);                                      \
      break;                                                                  \
    }                                                                         \
  }                                                                           \

#define calculate_reg_sh_flags()                                              \
  switch((opcode >> 4) & 0x07)                                                \
  {                                                                           \
    /* LSL imm */                                                             \
    case 0x0:                                                                 \
    {                                                                         \
      imm = (opcode >> 7) & 0x1F;                                             \
      reg_sh = reg[rm];                                                       \
                                                                              \
      if(imm != 0)                                                            \
      {                                                                       \
        c_flag = (reg_sh >> (32 - imm)) & 0x01;                               \
        reg_sh <<= imm;                                                       \
      }                                                                       \
                                                                              \
      break;                                                                  \
    }                                                                         \
                                                                              \
    /* LSL reg */                                                             \
    case 0x1:                                                                 \
    {                                                                         \
      get_shift_register(reg_sh);                                             \
      if(shift != 0)                                                          \
      {                                                                       \
        if(shift > 31)                                                        \
        {                                                                     \
          if(shift == 32)                                                     \
            c_flag = reg_sh & 0x01;                                           \
          else                                                                \
            c_flag = 0;                                                       \
          reg_sh = 0;                                                         \
        }                                                                     \
        else                                                                  \
        {                                                                     \
          c_flag = (reg_sh >> (32 - shift)) & 0x01;                           \
          reg_sh <<= shift;                                                   \
        }                                                                     \
      }                                                                       \
      break;                                                                  \
    }                                                                         \
                                                                              \
    /* LSR imm */                                                             \
    case 0x2:                                                                 \
    {                                                                         \
      imm = (opcode >> 7) & 0x1F;                                             \
      reg_sh = reg[rm];                                                       \
      if(imm == 0)                                                            \
      {                                                                       \
        c_flag = reg_sh >> 31;                                                \
        reg_sh = 0;                                                           \
      }                                                                       \
      else                                                                    \
      {                                                                       \
        c_flag = (reg_sh >> (imm - 1)) & 0x01;                                \
        reg_sh >>= imm;                                                       \
      }                                                                       \
      break;                                                                  \
    }                                                                         \
                                                                              \
    /* LSR reg */                                                             \
    case 0x3:                                                                 \
    {                                                                         \
      get_shift_register(reg_sh);                                             \
      if(shift != 0)                                                          \
      {                                                                       \
        if(shift > 31)                                                        \
        {                                                                     \
          if(shift == 32)                                                     \
            c_flag = (reg_sh >> 31) & 0x01;                                   \
          else                                                                \
            c_flag = 0;                                                       \
          reg_sh = 0;                                                         \
        }                                                                     \
        else                                                                  \
        {                                                                     \
          c_flag = (reg_sh >> (shift - 1)) & 0x01;                            \
          reg_sh >>= shift;                                                   \
        }                                                                     \
      }                                                                       \
      break;                                                                  \
    }                                                                         \
                                                                              \
    /* ASR imm */                                                             \
    case 0x4:                                                                 \
    {                                                                         \
      imm = (opcode >> 7) & 0x1F;                                             \
      reg_sh = reg[rm];                                                       \
      if(imm == 0)                                                            \
      {                                                                       \
        reg_sh = (s32)reg_sh >> 31;                                           \
        c_flag = reg_sh & 0x01;                                               \
      }                                                                       \
      else                                                                    \
      {                                                                       \
        c_flag = (reg_sh >> (imm - 1)) & 0x01;                                \
        reg_sh = (s32)reg_sh >> imm;                                          \
      }                                                                       \
      break;                                                                  \
    }                                                                         \
                                                                              \
    /* ASR reg */                                                             \
    case 0x5:                                                                 \
    {                                                                         \
      get_shift_register(reg_sh);                                             \
      if(shift != 0)                                                          \
      {                                                                       \
        if(shift > 31)                                                        \
        {                                                                     \
          reg_sh = (s32)reg_sh >> 31;                                         \
          c_flag = reg_sh & 0x01;                                             \
        }                                                                     \
        else                                                                  \
        {                                                                     \
          c_flag = (reg_sh >> (shift - 1)) & 0x01;                            \
          reg_sh = (s32)reg_sh >> shift;                                      \
        }                                                                     \
      }                                                                       \
      break;                                                                  \
    }                                                                         \
                                                                              \
    /* ROR imm */                                                             \
    case 0x6:                                                                 \
    {                                                                         \
      imm = (opcode >> 7) & 0x1F;                                             \
      reg_sh = reg[rm];                                                       \
      if(imm == 0)                                                            \
      {                                                                       \
        temp = c_flag;                                                        \
        c_flag = reg_sh & 0x01;                                               \
        reg_sh = (reg_sh >> 1) | (temp << 31);                                \
      }                                                                       \
      else                                                                    \
      {                                                                       \
        c_flag = (reg_sh >> (imm - 1)) & 0x01;                                \
        ror(reg_sh, reg_sh, imm);                                             \
      }                                                                       \
      break;                                                                  \
    }                                                                         \
                                                                              \
    /* ROR reg */                                                             \
    case 0x7:                                                                 \
    {                                                                         \
      get_shift_register(reg_sh);                                             \
      if(shift != 0)                                                          \
      {                                                                       \
        /* By 32, 64...: same value, carry is bit 31 */                       \
        c_flag = (reg_sh >> ((shift - 1) & 0x1F)) & 0x01;                     \
        ror(reg_sh, reg_sh, shift & 0x1F);                                    \
      }                                                                       \
      break;                                                                  \
    }                                                                         \
  }                                                                           \

#define calculate_reg_offset()                                                \
  switch((opcode >> 5) & 0x03)                                                \
  {                                                                           \
    /* LSL imm */                                                             \
    case 0x0:                                                                 \
    {                                                                         \
      reg_offset = reg[rm] << ((opcode >> 7) & 0x1F);                         \
      break;                                                                  \
    }                                                                         \
                                                                              \
    /* LSR imm */                                                             \
    case 0x1:                                                                 \
    {                                                                         \
      imm = (opcode >> 7) & 0x1F;                                             \
      if(imm == 0)                                                            \
        reg_offset = 0;                                                       \
      else                                                                    \
        reg_offset = reg[rm] >> imm;                                          \
      break;                                                                  \
    }                                                                         \
                                                                              \
    /* ASR imm */                                                             \
    case 0x2:                                                                 \
    {                                                                         \
      imm = (opcode >> 7) & 0x1F;                                             \
      if(imm == 0)                                                            \
        reg_offset = (s32)reg[rm] >> 31;                                      \
      else                                                                    \
        reg_offset = (s32)reg[rm] >> imm;                                     \
      break;                                                                  \
    }                                                                         \
                                                                              \
    /* ROR imm */                                                             \
    case 0x3:                                                                 \
    {                                                                         \
      imm = (opcode >> 7) & 0x1F;                                             \
      if(imm == 0)                                                            \
        reg_offset = (reg[rm] >> 1) | (c_flag << 31);                         \
      else                                                                    \
        ror(reg_offset, reg[rm], imm);                                        \
      break;                                                                  \
    }                                                                         \
  }                                                                           \

#define calculate_flags_add(dest, src_a, src_b)                               \
  calculate_z_flag(dest);                                                     \
  calculate_n_flag(dest);                                                     \
  calculate_v_flag_add(dest, src_a, src_b)                                    \

#define calculate_flags_sub(dest, src_a, src_b, carry)                        \
  calculate_z_flag(dest);                                                     \
  calculate_n_flag(dest);                                                     \
  calculate_c_flag_sub(dest, src_a, src_b, carry);                            \
  calculate_v_flag_sub(dest, src_a, src_b)                                    \

#define calculate_flags_logic(dest)                                           \
  calculate_z_flag(dest);                                                     \
  calculate_n_flag(dest)                                                      \

#define extract_flags()                                                       \
  n_value = reg[REG_CPSR];                                                    \
  z_value = ~reg[REG_CPSR] & 0x40000000;                                      \
  c_flag = (reg[REG_CPSR] >> 29) & 0x01;                                      \
  v_value = reg[REG_CPSR] << 3                                                \

#define collapse_flags()                                                      \
  reg[REG_CPSR] = (n_value & 0x80000000) | ((z_value == 0) << 30) |           \
   (c_flag << 29) | ((v_value >> 31) << 28) | (reg[REG_CPSR] & 0xFF)          \

/* pc is the address of the instruction, which is aligned: jumps clear the lower
 * bits. When it is in the same 32KB as the previous one nothing else has to be
 * done. In a block that has the cheat hook or the idle loop pc_base has the upper
 * bit inverted: the PC is never the same as the previous one then, and is
 * compared with them.
 *
 * reg[REG_PC] only has the PC where something reads it: the instructions that
 * have it as an operand, memory accesses that are not plain, and update_gba.
 *
 * The map only covers 0x00000000-0x0FFFFFFF: what is past that mirrors it. Code
 * that runs here for the dynarec ends when it gets to where that has blocks. */
#define pc_moved()                                                            \
  (((pc ^ pc_base) >> 15) != 0)                                               \

#define pc_in_block(address)                                                  \
  (((pc ^ (address)) >> 15) == 0)                                             \

#define check_pc_region()                                                     \
  if(pc_moved())                                                              \
  {                                                                           \
    if(!pc_in_block(pc_block))                                                \
    {                                                                         \
      if(pc_has_blocks(pc) & uncached_mask)                                   \
        goto leave_uncached;                                                  \
      pc_block = pc_base = pc & 0xFFFF8000;                                   \
      if(pc_in_block(cheat_hook) || pc_in_block(idle_loop))                   \
        pc_base ^= 0x80000000;                                                \
      pc_address_block = memory_map_read[(pc >> 15) & 0x1FFF];                \
      fetch_seq = ws_cyc_seq[(pc >> 24) & 0xF];                               \
      fetch_nseq = ws_cyc_nseq[(pc >> 24) & 0xF];                             \
      touch_gamepak_page(pc >> 15);                                           \
                                                                              \
      /* The I/O registers are not a page: like the other regions without     \
       * code it gets the one of the ROM that the address gives */            \
      if(!pc_address_block || ((pc >> 24) & 0xF) == 0x04)                     \
        pc_address_block = load_gamepak_page((pc >> 15) & 0x3FF);             \
      pc_code = (uintptr_t)pc_address_block - pc_block;                       \
                                                                              \
      if(fetched_left)                                                        \
        take_fetched()                                                        \
    }                                                                         \
    reg[REG_PC] = pc;                                                         \
                                                                              \
    /* Process cheats if we are about to execute the cheat hook */            \
    if(pc == cheat_hook)                                                      \
      process_cheats();                                                       \
  }                                                                           \

/* When an instruction stores, the CPU has already fetched the next two. If it
 * stores to one of those, the old one still runs, unless a branch comes first. The
 * games of the Classic NES Series check that when they start, with code in VRAM.
 * fetched[] keeps both, and until they have run the PC is not in pc_block, so that
 * check_pc_region gets here for each of them. Only single halfword and word stores
 * to VRAM look for this: there are many more to work RAM, and no game was found that
 * needs it. */
#define keep_fetched(size, address, step)                                     \
{                                                                             \
  if((u32)((address) + size / 8 - 1 - pc - (step)) < 2 * (step) + size / 8 - 1 \
     && (pc & 0x7FFF) + 3 * (step) <= 0x8000)                                 \
  {                                                                           \
    const u8 *next = pc_address_block + (pc & 0x7FFF) + (step);               \
    if(fetched_left)                                                          \
      fetched[0] = fetched[1];                                                \
    else                                                                      \
      memcpy(&fetched[0], next, step);                                        \
    memcpy(&fetched[1], next + (step), step);                                 \
    fetched_left = 2;                                                         \
    fetched_step = step;                                                      \
    fetched_pc = pc + (step);                                                 \
    pc_block = pc_base = ~pc;                                                 \
  }                                                                           \
}                                                                             \

#define take_fetched()                                                        \
{                                                                             \
  if(pc == fetched_pc)                                                        \
  {                                                                           \
    pc_code = (uintptr_t)&fetched[2 - fetched_left] - pc;                     \
    pc_block = pc_base = ~pc;                                                 \
    fetched_pc += fetched_step;                                               \
    fetched_left--;                                                           \
  }                                                                           \
  else                                                                        \
    fetched_left = 0;                                                         \
}                                                                             \

/* The time to fetch the instruction at the PC, which is now the next one. After
 * a branch it is a non sequential and a sequential fetch. If it is in the same
 * block, and there is time left, it is executed next. */
#define fetch_cycles(set, wide, branch)                                       \
  if(pc_moved())                                                              \
  {                                                                           \
    if(branch)                                                                \
    {                                                                         \
      cycles_remaining -= ws_cyc_nseq[(pc >> 24) & 0xF][wide];                \
      fetched_left = 0;                                                       \
    }                                                                         \
    cycles_remaining -= ws_cyc_seq[(pc >> 24) & 0xF][wide];                   \
    if(pc == idle_loop && cycles_remaining > 0)                               \
      cycles_remaining = 0;                                                   \
  }                                                                           \
  else                                                                        \
  {                                                                           \
    if(branch)                                                                \
      cycles_remaining -= fetch_nseq[wide];                                   \
    cycles_remaining -= fetch_seq[wide];                                      \
    if(cycles_remaining > 0)                                                  \
      goto set##_fetch;                                                       \
  }                                                                           \

/* Stores the PC, at an offset from the instruction */
#define set_pc(offset)                                                        \
  reg[REG_PC] = pc + (offset)                                                 \

/* An instruction ends with a goto to arm_next or thumb_next if it did not
 * write the PC, or to arm_branch or thumb_branch with the target in pc. The rest
 * end with a break, or at arm_done: these read it back. */
#define arm_end_unless_pc(rd)                                                 \
  if(rd != REG_PC)                                                            \
    goto arm_next                                                             \

#define arm_end_load()                                                        \
  arm_end_unless_pc(rd)                                                       \

#define arm_end_store()                                                       \
  goto arm_next                                                               \

#define arm_next_instruction()                                                \
  goto arm_next                                                               \

/* It should be okay to still generate result flags, spsr will overwrite them.
 * This is pretty infrequent (returning from interrupt handlers, et al) so
 * probably not worth optimizing for. */

#define check_for_interrupts()                                                \
  if((read_ioreg(REG_IE) & read_ioreg(REG_IF)) &&                             \
   read_ioreg(REG_IME) && ((reg[REG_CPSR] & 0x80) == 0))                      \
  {                                                                           \
    REG_MODE(MODE_IRQ)[6] = reg[REG_PC] + 4;                                  \
    REG_SPSR(MODE_IRQ) = reg[REG_CPSR];                                       \
    reg[REG_CPSR] = 0xD2;                                                     \
    reg[REG_PC] = 0x00000018;                                                 \
    set_cpu_mode(MODE_IRQ);                                                   \
    goto arm_loop;                                                            \
  }                                                                           \

#define arm_spsr_restore()                                                    \
  {                                                                           \
    if(reg[CPU_MODE] != MODE_USER && reg[CPU_MODE] != MODE_SYSTEM)            \
    {                                                                         \
      reg[REG_CPSR] = REG_SPSR(reg[CPU_MODE]);                                \
      extract_flags();                                                        \
      set_cpu_mode(cpu_modes[reg[REG_CPSR] & 0xF]);                           \
      check_for_interrupts();                                                 \
    }                                                                         \
                                                                              \
    if(reg[REG_CPSR] & 0x20)                                                  \
      goto thumb_loop;                                                        \
  }                                                                           \

#define arm_spsr_restore_check()                                              \
  if(rd == REG_PC)                                                            \
  {                                                                           \
    arm_spsr_restore()                                                        \
      goto arm_done;                                                          \
}                                                                             \

/* TSTP, CMPP...: see cpu_threaded.c. These do not write the PC. */
#define arm_spsr_restore_check_test()                                         \
  if(rd == REG_PC)                                                            \
  {                                                                           \
    set_pc(4);                                                                \
    arm_spsr_restore()                                                        \
      goto arm_done;                                                          \
}                                                                             \

/* Most operands are not shifted (LSL #0). Shifted by a register, the instruction
   reads the PC (as Rn or Rm) as its address + 12 rather than + 8. */
#define arm_data_proc_flags_reg()                                             \
  arm_decode_data_proc_reg(opcode);                                           \
  reg_sh = reg[rm];                                                           \
  if(opcode & 0xFF0)                                                          \
  {                                                                           \
    if(opcode & 0x10)                                                         \
      set_pc(12);                                                             \
    calculate_reg_sh_flags()                                                  \
  }                                                                           \

#define arm_data_proc_reg()                                                   \
  arm_decode_data_proc_reg(opcode);                                           \
  reg_sh = reg[rm];                                                           \
  if(opcode & 0xFF0)                                                          \
  {                                                                           \
    if(opcode & 0x10)                                                         \
      set_pc(12);                                                             \
    calculate_reg_sh()                                                        \
  }                                                                           \

#define arm_data_proc_flags_imm()                                             \
  arm_decode_data_proc_imm(opcode)                                            \
  if(imm_ror)                                                                 \
    c_flag = (imm >> 31);  /* imm is rotated already! */                      \

#define arm_data_proc_imm()                                                   \
  arm_decode_data_proc_imm(opcode)                                            \

#define arm_data_proc(expr, type)                                             \
{                                                                             \
  set_pc(8);                                                                  \
  arm_data_proc_##type();                                                     \
  dest = expr;                                                                \
  reg[rd] = dest;                                                             \
  arm_end_unless_pc(rd);                                                      \
}                                                                             \

#define flags_vars(src_a, src_b)                                              \
  _sa = src_a;                                                                \
  _sb = src_b                                                                 \

#define arm_data_proc_logic_flags(expr, type)                                 \
{                                                                             \
  set_pc(8);                                                                  \
  arm_data_proc_flags_##type();                                               \
  dest = expr;                                                                \
  calculate_flags_logic(dest);                                                \
  reg[rd] = dest;                                                             \
  arm_spsr_restore_check();                                                   \
  goto arm_next;                                                              \
}                                                                             \

#define arm_data_proc_add_flags(src_a, src_b, src_c, type)                    \
{                                                                             \
  _sc = src_c;                                                                \
  set_pc(8);                                                                  \
  arm_data_proc_##type();                                                     \
  flags_vars(src_a, src_b);                                                   \
  dest = _sa + _sb;                                                           \
  c_flag = (dest < _sb);                                                      \
  dest += _sc;                                                                \
  c_flag |= (dest < _sc);                                                     \
  calculate_flags_add(dest, _sa, _sb);                                        \
  reg[rd] = dest;                                                             \
  arm_spsr_restore_check();                                                   \
  goto arm_next;                                                              \
}                                                                             \

#define arm_data_proc_sub_flags(src_a, src_b, src_c, type)                    \
{                                                                             \
  _sc = src_c;                                                                \
  set_pc(8);                                                                  \
  arm_data_proc_##type();                                                     \
  flags_vars(src_a, src_b);                                                   \
  dest = _sa + (~(_sb)) + _sc;                                                \
  calculate_flags_sub(dest, _sa, _sb, _sc);                                   \
  reg[rd] = dest;                                                             \
  arm_spsr_restore_check();                                                   \
  goto arm_next;                                                              \
}                                                                             \

#define arm_data_proc_test_logic(expr, type)                                  \
{                                                                             \
  set_pc(8);                                                                  \
  arm_data_proc_flags_##type();                                               \
  dest = expr;                                                                \
  calculate_flags_logic(dest);                                                \
  arm_spsr_restore_check_test();                                              \
  goto arm_next;                                                              \
}                                                                             \

#define arm_data_proc_test_add(src_a, src_b, type)                            \
{                                                                             \
  set_pc(8);                                                                  \
  arm_data_proc_##type();                                                     \
  flags_vars(src_a, src_b);                                                   \
  dest = _sa + _sb;                                                           \
  c_flag = (dest < _sb);                                                      \
  calculate_flags_add(dest, _sa, _sb);                                        \
  arm_spsr_restore_check_test();                                              \
  goto arm_next;                                                              \
}                                                                             \

#define arm_data_proc_test_sub(src_a, src_b, type)                            \
{                                                                             \
  set_pc(8);                                                                  \
  arm_data_proc_##type();                                                     \
  flags_vars(src_a, src_b);                                                   \
  dest = _sa - _sb;                                                           \
  calculate_flags_sub(dest, _sa, _sb, 1);                                     \
  arm_spsr_restore_check_test();                                              \
  goto arm_next;                                                              \
}                                                                             \

#define arm_multiply_flags_yes(_dest)                                         \
  calculate_z_flag(_dest);                                                    \
  calculate_n_flag(_dest);                                                    \

#define arm_multiply_flags_no(_dest)                                          \

#define arm_multiply_long_flags_yes(_dest_lo, _dest_hi)                       \
  z_value = _dest_lo | _dest_hi;                                              \
  calculate_n_flag(_dest_hi)                                                  \

#define arm_multiply_long_flags_no(_dest_lo, _dest_hi)                        \

#define arm_multiply(add_op, flags)                                           \
{                                                                             \
  arm_decode_multiply();                                                      \
  set_pc(0);                                                                  \
  dest = (reg[rm] * reg[rs]) add_op;                                          \
  arm_multiply_flags_##flags(dest);                                           \
  reg[rd] = dest;                                                             \
  goto arm_next;                                                              \
}                                                                             \

#define arm_multiply_long_addop(type)                                         \
  + ((((u64)reg[rdhi]) << 32) | reg[rdlo])                                    \

#define arm_multiply_long(add_op, flags, type)                                \
{                                                                             \
  u64 product;                                                                \
  arm_decode_multiply_long();                                                 \
  set_pc(0);                                                                  \
  product = (u64)((type##64)((type##32)reg[rm]) *                             \
   (type##64)((type##32)reg[rn])) add_op;                                     \
  _sa = (u32)product;                                                         \
  _sb = (u32)(product >> 32);                                                 \
  arm_multiply_long_flags_##flags(_sa, _sb);                                  \
  reg[rdlo] = _sa;                                                            \
  reg[rdhi] = _sb;                                                            \
  goto arm_next;                                                              \
}                                                                             \

/* Index by PRS fields (1 and 4 only!) and User-Privileged mode
 * In user mode some bits are read only
 * Bit #4 is always set to one (so all modes are 1XXXX)
 * Reserved bits are always zero and cannot be modified */
const u32 cpsr_masks[4][2] =
{
  /* User, Privileged */
  {0x00000000, 0x00000000},
  {0x00000020, 0x000000EF},
  {0xF0000000, 0xF0000000},
  {0xF0000020, 0xF00000EF}
};

/* SPSR is always a privileged instruction */
const u32 spsr_masks[4] = { 0x00000000, 0x000000EF, 0xF0000000, 0xF00000EF };

#define arm_psr_read(dummy, psr_reg)                                          \
  collapse_flags();                                                           \
  reg[rd] = psr_reg                                                           \

#define arm_psr_store_cpsr(source)                                            \
  collapse_flags();                                                           \
  store_mask = cpsr_masks[psr_pfield][PRIVMODE(reg[CPU_MODE])];               \
  reg[REG_CPSR] = (source & store_mask) | (reg[REG_CPSR] & (~store_mask));    \
  extract_flags();                                                            \
  if(store_mask & 0xFF)                                                       \
  {                                                                           \
    set_cpu_mode(cpu_modes[reg[REG_CPSR] & 0xF]);                             \
    check_for_interrupts();                                                   \
  }                                                                           \

#define arm_psr_store_spsr(source)                                            \
  store_mask = spsr_masks[psr_pfield];                                        \
  temp = REG_SPSR(reg[CPU_MODE]);                                             \
  REG_SPSR(reg[CPU_MODE]) = (source & store_mask) | (temp & (~store_mask))    \

#define arm_psr_store(source, psr_reg)                                        \
  arm_psr_store_##psr_reg(source)                                             \

#define arm_psr_src_reg reg[rm]

#define arm_psr_src_imm imm

#define arm_psr(op_type, transfer_type, psr_reg)                              \
{                                                                             \
  arm_decode_psr_##op_type(opcode);                                           \
  set_pc(4);                                                                  \
  arm_psr_##transfer_type(arm_psr_src_##op_type, psr_reg);                    \
}                                                                             \

#define arm_data_trans_reg()                                                  \
  arm_decode_data_trans_reg();                                                \
  reg_offset = reg[rm];                                                       \
  if(opcode & 0xFE0)                                                          \
  {                                                                           \
    calculate_reg_offset()                                                    \
  }                                                                           \

#define arm_data_trans_imm()                                                  \
  arm_decode_data_trans_imm()                                                 \

#define arm_data_trans_half_reg()                                             \
  arm_decode_half_trans_r()                                                   \

#define arm_data_trans_half_imm()                                             \
  arm_decode_half_trans_of()                                                  \

#define aligned_address_mask8  0xF0000000
#define aligned_address_mask16 0xF0000001
#define aligned_address_mask32 0xF0000003

/* Most I/O registers can be read from the memory map. These have a handler, a bit
 * for each halfword: the write-only ones and those that have bits that do not
 * read back, of the video (0x10-0x5E), sound (0x62-0xA6), DMA (0xB0-0xDE), and
 * those between them that do not exist. Then 0x136, 0x142, 0x15A, 0x206, 0x20A
 * and 0x302. What is past 0x3FF is not a mirror of the registers. */
static const u32 io_read_handlers[16] =
{
  0xffffff00, 0xbefefccf, 0xffff00ec, 0xffffffff,
  0x08000000, 0x00002002, 0x00000000, 0x00000000,
  0x00000028, 0x00000000, 0x00000000, 0x00000000,
  0x00000002, 0x00000000, 0x00000000, 0x00000000
};

static INLINE bool io_read_requires_handler(u32 address)
{
  const u32 offset = address & 0x00FFFFFF;
  return offset >= 0x400 ||
   ((io_read_handlers[offset >> 6] >> ((offset >> 1) & 0x1F)) & 1);
}

/* Whether a load can read the memory map: of the regions in it, reads of the
 * BIOS depend on the PC and some of the I/O registers have a handler. These two
 * are the ones that only have bit 26 or none. */
#define load_is_mapped(address, pc)                                           \
  (((address) & 0xFB000000) ||                                                \
   (((address) >> 24) ? !io_read_requires_handler(address) :                  \
                        ((pc) < 0x4000)))                                     \

/* read_open* expects the PC of the instruction, like the dynarec stubs. (The
 * destination can be the PC) */
#define slow_read_memory(address, dest, type, readfn)                         \
{                                                                             \
  set_pc(0);                                                                  \
  dest = (type)(readfn)(address);                                             \
}                                                                             \

/* The same in a function for block transfers, where the PC was advanced */
#define slow_read_block(address, dest)                                        \
{                                                                             \
  const u32 _saved_pc = reg[REG_PC];                                          \
  u32 _value;                                                                 \
  reg[REG_PC] -= (reg[REG_CPSR] & 0x20) ? 2 : 4;                              \
  _value = read_memory32(address);                                            \
  reg[REG_PC] = _saved_pc;                                                    \
  dest = _value;  /* (it can be the PC) */                                    \
}                                                                             \

#define fast_read_memory(size, type, addr, dest, readfn)                      \
{                                                                             \
  const u8 *map;                                                              \
  const u32 _address = addr;                                                  \
                                                                              \
  if(!(_address & aligned_address_mask##size) &&                              \
     load_is_mapped(_address, pc) &&                                          \
     (map = memory_map_read[_address >> 15]) != NULL)                         \
  {                                                                           \
    cycles_remaining -= ws_cyc_nseq[_address >> 24][(size - 8) / 16];         \
    STATS_MEMORY_ACCESS(read, type, _address >> 24);                          \
    dest = (type)readaddress##size(map, (_address & 0x7FFF));                 \
  }                                                                           \
  else                                                                        \
  {                                                                           \
    if(_address < 0x10000000)                                                 \
    {                                                                         \
      cycles_remaining -= ws_cyc_nseq[_address >> 24][(size - 8) / 16];       \
      STATS_MEMORY_ACCESS(read, type, _address >> 24);                        \
    }                                                                         \
    slow_read_memory(_address, dest, type, readfn);                           \
  }                                                                           \
}                                                                             \

/* Work RAM and VRAM are in the memory map as they are, and a store to them has no
 * effect other than that. But bytes are not stored as such to VRAM. The rest is
 * up to write_memory*, which can depend on the PC. */
#define address_is_ram(size, address)                                         \
  (((address) >> 25) == (0x02000000 >> 25) ||                                 \
   (size != 8 && ((address) >> 24) == 0x06))                                  \

#define ram_pointer(address)                                                  \
  ((u8 *)memory_map_read[(address) >> 15] + ((address) & 0x7FFF))             \

#define fast_write_memory(size, type, addr, value, step)                      \
{                                                                             \
  const u32 _address = (addr) & ~(aligned_address_mask##size & 0x03);         \
  if(address_is_ram(size, _address))                                          \
  {                                                                           \
    cycles_remaining -= ws_cyc_nseq[_address >> 24][(size - 8) / 16];         \
    STATS_MEMORY_ACCESS(write, type, _address >> 24);                         \
    if((_address >> 24) == 0x06)                                              \
      keep_fetched(size, _address, step)                                      \
    address##size(ram_pointer(_address), 0) = eswap##size((type)(value));     \
    cpu_alert = CPU_ALERT_NONE;                                               \
  }                                                                           \
  else                                                                        \
  {                                                                           \
    if(_address < 0x10000000)                                                 \
    {                                                                         \
      cycles_remaining -= ws_cyc_nseq[_address >> 24][(size - 8) / 16];       \
      STATS_MEMORY_ACCESS(write, type, _address >> 24);                       \
    }                                                                         \
    set_pc(step);                                                             \
    cpu_alert = write_memory##size(_address, value);                          \
  }                                                                           \
}                                                                             \

/* For the words of block transfers, which are aligned */
#define load_aligned32(address, dest)                                         \
{                                                                             \
  const u8 *map;                                                              \
  const u32 _address = address;                                               \
                                                                              \
  if(_address < 0x10000000 && load_is_mapped(_address, reg[REG_PC]) &&        \
     (map = memory_map_read[_address >> 15]) != NULL)                         \
  {                                                                           \
    cycles_remaining -= ws_cyc_seq[_address >> 24][1];                        \
    STATS_MEMORY_ACCESS(read, u32, _address >> 24);                           \
    dest = readaddress32(map, _address & 0x7FFF);                             \
  }                                                                           \
  else                                                                        \
  {                                                                           \
    if(_address < 0x10000000)                                                 \
    {                                                                         \
      cycles_remaining -= ws_cyc_seq[_address >> 24][1];                      \
      STATS_MEMORY_ACCESS(read, u32, _address >> 24);                         \
    }                                                                         \
    slow_read_block(_address, dest);                                          \
  }                                                                           \
}                                                                             \

#define store_aligned32(address, value)                                       \
{                                                                             \
  const u32 _address = address;                                               \
  if(_address < 0x10000000)                                                   \
  {                                                                           \
    cycles_remaining -= ws_cyc_seq[_address >> 24][1];                        \
    STATS_MEMORY_ACCESS(write, u32, _address >> 24);                          \
  }                                                                           \
  cpu_alert |= write_memory32(_address, value);                               \
}                                                                             \

/* An instruction that stores ends with this: the store may have enabled an
 * interrupt that is pending, or stopped the CPU. */
#define check_alert_load(set)                                                 \

#define check_alert_store(set)                                                \
  if(cpu_alert & (CPU_ALERT_HALT | CPU_ALERT_IRQ))                            \
    goto set##_alert                                                          \

#define load_memory_u8(address, dest, step)                                   \
  fast_read_memory(8, u8, address, dest, read_memory8)                        \

/* (u32: an odd address reads the halfword rotated, ROR 8, see read_memory16) */
#define load_memory_u16(address, dest, step)                                  \
  fast_read_memory(16, u32, address, dest, read_memory16)                     \

#define load_memory_u32(address, dest, step)                                  \
  fast_read_memory(32, u32, address, dest, read_memory32)                     \

#define load_memory_s8(address, dest, step)                                   \
  fast_read_memory(8, s8, address, dest, read_memory8)                        \

#define load_memory_s16(address, dest, step)                                  \
  fast_read_memory(16, s16, address, dest, read_memory16_signed)              \

#define store_memory_u8(address, value, step)                                 \
  fast_write_memory(8, u8, address, value, step)                              \

#define store_memory_u16(address, value, step)                                \
  fast_write_memory(16, u16, address, value, step)                            \

#define store_memory_u32(address, value, step)                                \
  fast_write_memory(32, u32, address, value, step)                            \

/* (Not empty, C89 has no empty macro arguments) */
#define no_op + 0                                                             \

#define arm_access_memory_writeback_yes(off_op)                               \
  reg[rn] = address off_op                                                    \

#define arm_access_memory_writeback_no(off_op)                                \

#define arm_access_memory_pc_preadjust_load()                                 \

#define arm_access_memory_pc_preadjust_store()                                \
  reg_op = reg[rd];                                                           \
  if(rd == 15)                                                                \
    reg_op += 4                                                               \

#define load_reg_op reg[rd]                                                   \

#define store_reg_op reg_op                                                   \

#define arm_access_memory(access_type, off_op, off_type, mem_type,            \
 wb, wb_off_op)                                                               \
{                                                                             \
  set_pc(8);                                                                  \
  arm_data_trans_##off_type();                                                \
  address = reg[rn] off_op;                                                   \
  arm_access_memory_pc_preadjust_##access_type();                             \
                                                                              \
  arm_access_memory_writeback_##wb(wb_off_op);                                \
  access_type##_memory_##mem_type(address, access_type##_reg_op, 4);          \
  check_alert_##access_type(arm);                                             \
  arm_end_##access_type();                                                    \
}                                                                             \

/* LDM/STM, PUSH and POP. These are functions, which return the alerts of their
 * stores in the lower 8 bits, and the cycles that they took above that. */
#define block_result()                                                        \
  (cpu_alert | ((u32)-cycles_remaining << 8))                                 \

/* What the P, U, S and W bits say: where the block is, and what the base
 * register has at the end. */
#define arm_block_address()                                                   \
  end_address = reg[rn] + ((opcode & 0x00800000) ? size : (0 - size));        \
  address = (opcode & 0x00800000) ? reg[rn] : end_address;                    \
  if(!(((opcode >> 24) ^ (opcode >> 23)) & 0x01))                             \
    address += 4;                                                             \
  address &= ~3U                                                              \

#define arm_block_size(reg_list)                                              \
  ((bit_count[(reg_list) >> 8] + bit_count[(reg_list) & 0xFF]) * 4)           \

/* The first register of a list that is not empty */
#if defined(__GNUC__)
#define first_register(reg_list) ((u32)__builtin_ctz(reg_list))
#elif defined(_MSC_VER) && _MSC_VER >= 1400 &&                                \
      (defined(_M_IX86) || defined(_M_X64))
#include <intrin.h>
static INLINE u32 first_register(u32 reg_list)
{
  unsigned long index;
  _BitScanForward(&index, reg_list);
  return (u32)index;
}
#else
static INLINE u32 first_register(u32 reg_list)
{
  const u32 lower = (reg_list & (0 - reg_list)) - 1;
  return bit_count[(lower >> 8) & 0xFF] + bit_count[lower & 0xFF];
}
#endif

/* So that the general functions for blocks do not take registers from others */
#if defined(_MSC_VER) && _MSC_VER >= 1400
#define NO_INLINE __declspec(noinline)
#elif defined(__GNUC__)
#define NO_INLINE __attribute__((noinline))
#else
#define NO_INLINE
#endif

/* The memory of the words of a block, when they are in the same 32KB page and
 * nothing but the memory map is needed to read them. */
static INLINE const u32 *block_load_ptr(u32 address, u32 size)
{
  const u8 *map;

  if(address >= 0x10000000 || !(address & 0xFB000000) ||
     (address & 0x7FFF) + size > 0x8000)
    return NULL;

  map = memory_map_read[address >> 15];
  return map ? (const u32 *)(map + (address & 0x7FFF)) : NULL;
}

/* The same for a store: only work RAM and VRAM */
static INLINE u32 *block_store_ptr(u32 address, u32 size)
{
  if(!address_is_ram(32, address) || (address & 0x7FFF) + size > 0x8000)
    return NULL;
  return (u32 *)ram_pointer(address);
}

static NO_INLINE u32 exec_arm_block_load_any(u32 opcode)
{
  const u32 rn = (opcode >> 16) & 0x0F;
  const u32 old_cpsr = reg[REG_CPSR];
  u32 reg_list = opcode & 0xFFFF;
  const u32 size = arm_block_size(reg_list);
  /* With the S bit it is the user registers that are loaded. With the PC in the
   * list it restores the CPSR from the SPSR instead, see arm_spsr_restore. */
  const bool user_regs = (opcode & 0x00408000) == 0x00400000;
  const u32 cpu_alert = CPU_ALERT_NONE;
  s32 cycles_remaining = 0;
  u32 address, end_address, i;
  const u32 *src;

  using_register(arm, rn, memory_base);
  using_register_list(arm, reg_list, 16);

  arm_block_address();
  if(user_regs)
    set_cpu_mode(MODE_USER);

  /* (Loaded data takes precedence over the writeback) */
  if(opcode & 0x00200000)
    reg[rn] = end_address;

  reg[REG_PC] += 4;

  src = block_load_ptr(address, size);
  if(src)
  {
    cycles_remaining -= (size / 4) * ws_cyc_seq[address >> 24][1];
    for(; reg_list; reg_list &= reg_list - 1)
    {
      STATS_MEMORY_ACCESS(read, u32, address >> 24);
      reg[first_register(reg_list)] = eswap32(*src++);
    }
  }
  else
  {
    for(i = 0; reg_list; i++, reg_list >>= 1)
    {
      if(reg_list & 0x01)
      {
        load_aligned32(address, reg[i]);
        address += 4;
      }
    }
  }

  if(user_regs)
    set_cpu_mode(cpu_modes[old_cpsr & 0xF]);

  return block_result();
}

static NO_INLINE u32 exec_arm_block_store_any(u32 opcode)
{
  const u32 rn = (opcode >> 16) & 0x0F;
  const u32 old_cpsr = reg[REG_CPSR];
  u32 reg_list = opcode & 0xFFFF;
  const u32 size = arm_block_size(reg_list);
  /* The written value of the base register depends on the write cycle (ARM7TDM
   * manual 4.11.6). If the register is the first, it is the original value,
   * otherwise it is the updated one. */
  const bool base_first = (reg_list & ((2 << rn) - 1)) == (1U << rn);
  u32 cpu_alert = CPU_ALERT_NONE;
  s32 cycles_remaining = 0;
  u32 address, end_address, i;
  u32 *dest;

  using_register(arm, rn, memory_base);
  using_register_list(arm, reg_list, 16);

  arm_block_address();
  if(opcode & 0x00400000)
    set_cpu_mode(MODE_USER);

  if((opcode & 0x00200000) && !base_first)
    reg[rn] = end_address;

  reg[REG_PC] += 4;

  dest = block_store_ptr(address, size);
  if(dest)
  {
    cycles_remaining -= (size / 4) * ws_cyc_seq[address >> 24][1];
    for(; reg_list; reg_list &= reg_list - 1)
    {
      STATS_MEMORY_ACCESS(write, u32, address >> 24);
      *dest++ = eswap32(reg[first_register(reg_list)]);
    }
    if(opcode & 0x8000)
      dest[-1] = eswap32(reg[REG_PC] + 8);
  }
  else
  {
    for(i = 0; reg_list; i++, reg_list >>= 1)
    {
      if(reg_list & 0x01)
      {
        /* (PC was advanced above: a stored PC is the STM's address + 12) */
        store_aligned32(address, (i == REG_PC) ? reg[REG_PC] + 8 : reg[i]);
        address += 4;
      }
    }
  }

  if((opcode & 0x00200000) && base_first)
    reg[rn] = end_address;

  if(opcode & 0x00400000)
    set_cpu_mode(cpu_modes[old_cpsr & 0xF]);

  return block_result();
}

/* Most blocks are in memory that has a pointer, as the stack does, and are of the
 * registers of the current mode. These functions only do that. There are no
 * alerts then: only the cycles are returned, see block_result. */
#define block_cycles(size, address)                                           \
  (((size) / 4 * ws_cyc_seq[(address) >> 24][1]) << 8)                        \

static NO_INLINE u32 exec_arm_block_load(u32 opcode)
{
  const u32 rn = (opcode >> 16) & 0x0F;
  u32 reg_list = opcode & 0xFFFF;
  const u32 size = arm_block_size(reg_list);
  u32 address, end_address;
  const u32 *src;

  arm_block_address();
  src = block_load_ptr(address, size);
  if(!src || !reg_list || (opcode & 0x00400000))
    return exec_arm_block_load_any(opcode);

  /* (Loaded data takes precedence over the writeback) */
  if(opcode & 0x00200000)
    reg[rn] = end_address;
  reg[REG_PC] += 4;

  do
  {
    STATS_MEMORY_ACCESS(read, u32, address >> 24);
    reg[first_register(reg_list)] = eswap32(*src);
    src++;
    reg_list &= reg_list - 1;
  } while(reg_list);
  return block_cycles(size, address);
}

static NO_INLINE u32 exec_arm_block_store(u32 opcode)
{
  const u32 rn = (opcode >> 16) & 0x0F;
  u32 reg_list = opcode & 0xFFFF;
  const u32 size = arm_block_size(reg_list);
  u32 address, end_address;
  u32 *dest;

  arm_block_address();
  dest = block_store_ptr(address, size);
  if(!dest || !reg_list || (opcode & 0x00408000))
    return exec_arm_block_store_any(opcode);

  /* The base register is only stored as it was if it is the first one. */
  STATS_MEMORY_ACCESS(write, u32, address >> 24);
  *dest = eswap32(reg[first_register(reg_list)]);
  if(opcode & 0x00200000)
    reg[rn] = end_address;
  reg[REG_PC] += 4;

  while((reg_list &= reg_list - 1) != 0)
  {
    STATS_MEMORY_ACCESS(write, u32, address >> 24);
    dest++;
    *dest = eswap32(reg[first_register(reg_list)]);
  }
  return block_cycles(size, address);
}

/* (see cpu.h) The memory accesses' alerts (an IRQ, SMC) are not acted on:
   these instructions are only found in exception handlers. */
void function_cc execute_arm_block_user(u32 opcode, u32 pc)
{
  reg[REG_PC] = pc;
  opcode |= 0x00400000;
  if(opcode & 0x00100000)
    exec_arm_block_load(opcode);
  else
    exec_arm_block_store(opcode);
}

/* LDMIA and POP. extra is the PC, or 0. */
static NO_INLINE u32 exec_thumb_block_load_any(u32 rn, u32 reg_list, u32 extra)
{
  const u32 cpu_alert = CPU_ALERT_NONE;
  s32 cycles_remaining = 0;
  const u32 size = (bit_count[reg_list] + (extra ? 1 : 0)) * 4;
  u32 address = reg[rn];
  const u32 *src;
  u32 i;

  using_register(thumb, rn, memory_base);
  using_register_list(thumb, reg_list, 8);

  reg[rn] = address + size;
  address &= ~3U;
  reg[REG_PC] += 2;

  src = block_load_ptr(address, size);
  if(src)
  {
    cycles_remaining -= (size / 4) * ws_cyc_seq[address >> 24][1];
    for(; reg_list; reg_list &= reg_list - 1)
    {
      STATS_MEMORY_ACCESS(read, u32, address >> 24);
      reg[first_register(reg_list)] = eswap32(*src++);
    }
    if(extra)
      reg[REG_PC] = eswap32(*src) & ~0x01;

    return block_result();
  }

  for(i = 0; reg_list; i++, reg_list >>= 1)
  {
    if(reg_list & 0x01)
    {
      load_aligned32(address, reg[i]);
      address += 4;
    }
  }
  if(extra)
  {
    load_aligned32(address, reg[REG_PC]);
    reg[REG_PC] &= ~0x01;
  }

  return block_result();
}

/* STMIA (up) and PUSH. extra is the LR, or 0. */
static NO_INLINE u32 exec_thumb_block_store_any(u32 rn, u32 reg_list, u32 extra, u32 up)
{
  /* See exec_arm_block_store */
  const bool base_first = (reg_list & ((2 << rn) - 1)) == (1U << rn);
  const u32 size = (bit_count[reg_list] + (extra ? 1 : 0)) * 4;
  const u32 end_address = up ? reg[rn] + size : reg[rn] - size;
  u32 address = (up ? reg[rn] : end_address) & ~3U;
  u32 cpu_alert = CPU_ALERT_NONE;
  s32 cycles_remaining = 0;
  u32 i;
  u32 *dest;

  using_register(thumb, rn, memory_base);
  using_register_list(thumb, reg_list, 8);

  if(!base_first)
    reg[rn] = end_address;
  reg[REG_PC] += 2;

  dest = block_store_ptr(address, size);
  if(dest)
  {
    cycles_remaining -= (size / 4) * ws_cyc_seq[address >> 24][1];
    for(; reg_list; reg_list &= reg_list - 1)
    {
      STATS_MEMORY_ACCESS(write, u32, address >> 24);
      *dest++ = eswap32(reg[first_register(reg_list)]);
    }
    if(extra)
      *dest = eswap32(reg[REG_LR]);
    if(base_first)
      reg[rn] = end_address;

    return block_result();
  }

  for(i = 0; reg_list; i++, reg_list >>= 1)
  {
    if(reg_list & 0x01)
    {
      store_aligned32(address, reg[i]);
      address += 4;
    }
  }
  if(extra)
    store_aligned32(address, reg[REG_LR]);

  if(base_first)
    reg[rn] = end_address;

  return block_result();
}

/* Those for most blocks, see exec_arm_block_load. */
static NO_INLINE u32 exec_thumb_block_load(u32 rn, u32 reg_list, u32 extra)
{
  const u32 size = (bit_count[reg_list] + (extra ? 1 : 0)) * 4;
  const u32 address = reg[rn] & ~3U;
  const u32 *src = block_load_ptr(address, size);

  if(!src || !reg_list)
    return exec_thumb_block_load_any(rn, reg_list, extra);

  reg[rn] += size;
  reg[REG_PC] += 2;
  do
  {
    STATS_MEMORY_ACCESS(read, u32, address >> 24);
    reg[first_register(reg_list)] = eswap32(*src);
    src++;
    reg_list &= reg_list - 1;
  } while(reg_list);
  if(extra)
    reg[REG_PC] = eswap32(*src) & ~0x01;
  return block_cycles(size, address);
}

static NO_INLINE u32 exec_thumb_block_store(u32 rn, u32 reg_list, u32 extra, u32 up)
{
  const u32 size = (bit_count[reg_list] + (extra ? 1 : 0)) * 4;
  const u32 end_address = up ? reg[rn] + size : reg[rn] - size;
  const u32 address = (up ? reg[rn] : end_address) & ~3U;
  u32 *dest = block_store_ptr(address, size);

  if(!dest || !reg_list)
    return exec_thumb_block_store_any(rn, reg_list, extra, up);

  if(extra)
    reg_list |= 1 << REG_LR;
  STATS_MEMORY_ACCESS(write, u32, address >> 24);
  *dest = eswap32(reg[first_register(reg_list)]);
  reg[rn] = end_address;
  reg[REG_PC] += 2;
  while((reg_list &= reg_list - 1) != 0)
  {
    STATS_MEMORY_ACCESS(write, u32, address >> 24);
    dest++;
    *dest = eswap32(reg[first_register(reg_list)]);
  }
  return block_cycles(size, address);
}

#define arm_swap(type)                                                        \
{                                                                             \
  arm_decode_swap();                                                          \
  set_pc(4);                                                                  \
  load_memory_##type(reg[rn], temp, 4);                                       \
  set_pc(4);                                                                  \
  store_memory_##type(reg[rn], reg[rm], 4);                                   \
  reg[rd] = temp;                                                             \
  check_alert_store(arm);                                                     \
}                                                                             \

/* Types: add_sub, add_sub_imm, alu_op, imm
 * Affects N/Z/C/V flags */

#define thumb_add(type, dest_reg, src_a, src_b, src_c)                        \
{                                                                             \
  _sc = src_c;                                                                \
  thumb_decode_##type();                                                      \
  _sa = src_a;                                                                \
  _sb = src_b;                                                                \
  dest = _sa + _sb;                                                           \
  c_flag = (dest < _sb);                                                      \
  dest += _sc;                                                                \
  c_flag |= (dest < _sc);                                                     \
  calculate_flags_add(dest, _sa, _sb);                                        \
  reg[dest_reg] = dest;                                                       \
  goto thumb_next;                                                            \
}                                                                             \

#define thumb_add_noflags(type, dest_reg, src_a, src_b)                       \
{                                                                             \
  thumb_decode_##type();                                                      \
  dest = (src_a) + (src_b);                                                   \
  reg[dest_reg] = dest;                                                       \
  goto thumb_next;                                                            \
}                                                                             \

#define thumb_sub(type, dest_reg, src_a, src_b, src_c)                        \
{                                                                             \
  thumb_decode_##type();                                                      \
  _sa = src_a;                                                                \
  _sb = src_b;                                                                \
  _sc = src_c;                                                                \
  dest = _sa + (~_sb) + _sc;                                                  \
  calculate_flags_sub(dest, _sa, _sb, _sc);                                   \
  reg[dest_reg] = dest;                                                       \
  goto thumb_next;                                                            \
}                                                                             \

/* Affects N/Z flags */

#define thumb_logic(type, dest_reg, expr)                                     \
{                                                                             \
  thumb_decode_##type();                                                      \
  dest = expr;                                                                \
  calculate_flags_logic(dest);                                                \
  reg[dest_reg] = dest;                                                       \
  goto thumb_next;                                                            \
}                                                                             \

/* Decode types: shift, alu_op
 * Operation types: lsl, lsr, asr, ror
 * Affects N/Z/C flags */

#define thumb_shift_lsl_reg()                                                 \
  shift = reg[rs] & 0xFF;   /* (only the bottom byte counts) */               \
  dest = reg[rd];                                                             \
  if(shift != 0)                                                              \
  {                                                                           \
    if(shift > 31)                                                            \
    {                                                                         \
      if(shift == 32)                                                         \
        c_flag = dest & 0x01;                                                 \
      else                                                                    \
        c_flag = 0;                                                           \
      dest = 0;                                                               \
    }                                                                         \
    else                                                                      \
    {                                                                         \
      c_flag = (dest >> (32 - shift)) & 0x01;                                 \
      dest <<= shift;                                                         \
    }                                                                         \
  }                                                                           \

#define thumb_shift_lsr_reg()                                                 \
  shift = reg[rs] & 0xFF;   /* (only the bottom byte counts) */               \
  dest = reg[rd];                                                             \
  if(shift != 0)                                                              \
  {                                                                           \
    if(shift > 31)                                                            \
    {                                                                         \
      if(shift == 32)                                                         \
        c_flag = dest >> 31;                                                  \
      else                                                                    \
        c_flag = 0;                                                           \
      dest = 0;                                                               \
    }                                                                         \
    else                                                                      \
    {                                                                         \
      c_flag = (dest >> (shift - 1)) & 0x01;                                  \
      dest >>= shift;                                                         \
    }                                                                         \
  }                                                                           \

#define thumb_shift_asr_reg()                                                 \
  shift = reg[rs] & 0xFF;   /* (only the bottom byte counts) */               \
  dest = reg[rd];                                                             \
  if(shift != 0)                                                              \
  {                                                                           \
    if(shift > 31)                                                            \
    {                                                                         \
      dest = (s32)dest >> 31;                                                 \
      c_flag = dest & 0x01;                                                   \
    }                                                                         \
    else                                                                      \
    {                                                                         \
      c_flag = (dest >> (shift - 1)) & 0x01;                                  \
      dest = (s32)dest >> shift;                                              \
    }                                                                         \
  }                                                                           \

#define thumb_shift_ror_reg()                                                 \
  shift = reg[rs] & 0xFF;   /* (only the bottom byte counts) */               \
  dest = reg[rd];                                                             \
  if(shift != 0)                                                              \
  {                                                                           \
    /* By 32, 64...: same value, carry is bit 31 */                           \
    c_flag = (dest >> ((shift - 1) & 0x1F)) & 0x01;                           \
    ror(dest, dest, shift & 0x1F);                                            \
  }                                                                           \

#define thumb_shift_lsl_imm()                                                 \
  dest = reg[rs];                                                             \
  if(imm != 0)                                                                \
  {                                                                           \
    c_flag = (dest >> (32 - imm)) & 0x01;                                     \
    dest <<= imm;                                                             \
  }                                                                           \

#define thumb_shift_lsr_imm()                                                 \
  if(imm == 0)                                                                \
  {                                                                           \
    dest = 0;                                                                 \
    c_flag = reg[rs] >> 31;                                                   \
  }                                                                           \
  else                                                                        \
  {                                                                           \
    dest = reg[rs];                                                           \
    c_flag = (dest >> (imm - 1)) & 0x01;                                      \
    dest >>= imm;                                                             \
  }                                                                           \

#define thumb_shift_asr_imm()                                                 \
  if(imm == 0)                                                                \
  {                                                                           \
    dest = (s32)reg[rs] >> 31;                                                \
    c_flag = dest & 0x01;                                                     \
  }                                                                           \
  else                                                                        \
  {                                                                           \
    dest = reg[rs];                                                           \
    c_flag = (dest >> (imm - 1)) & 0x01;                                      \
    dest = (s32)dest >> imm;                                                  \
  }                                                                           \

#define thumb_shift(decode_type, op_type, value_type)                         \
{                                                                             \
  thumb_decode_##decode_type();                                               \
  thumb_shift_##op_type##_##value_type();                                     \
  calculate_flags_logic(dest);                                                \
  reg[rd] = dest;                                                             \
  goto thumb_next;                                                            \
}                                                                             \

#define thumb_test_add(type, src_a, src_b)                                    \
{                                                                             \
  thumb_decode_##type();                                                      \
  _sa = src_a;                                                                \
  _sb = src_b;                                                                \
  dest = _sa + _sb;                                                           \
  c_flag = (dest < _sb);                                                      \
  calculate_flags_add(dest, src_a, src_b);                                    \
  goto thumb_next;                                                            \
}                                                                             \

#define thumb_test_sub(type, src_a, src_b)                                    \
{                                                                             \
  thumb_decode_##type();                                                      \
  _sa = src_a;                                                                \
  _sb = src_b;                                                                \
  dest = _sa - _sb;                                                           \
  calculate_flags_sub(dest, src_a, src_b, 1);                                 \
  goto thumb_next;                                                            \
}                                                                             \

#define thumb_test_logic(type, expr)                                          \
{                                                                             \
  thumb_decode_##type();                                                      \
  dest = expr;                                                                \
  calculate_flags_logic(dest);                                                \
  goto thumb_next;                                                            \
}                                                                             \

#define thumb_hireg_op(expr)                                                  \
{                                                                             \
  set_pc(4);                                                                  \
  thumb_decode_hireg_op();                                                    \
  dest = expr;                                                                \
  if(rd == 15)                                                                \
  {                                                                           \
    reg[REG_PC] = dest & ~0x01;                                               \
  }                                                                           \
  else                                                                        \
  {                                                                           \
    reg[rd] = dest;                                                           \
    goto thumb_next;                                                          \
  }                                                                           \
}                                                                             \

/* Operation types: imm, mem_reg, mem_imm */

#define thumb_access_memory(access_type, op_type, address, reg_op,            \
 mem_type)                                                                    \
{                                                                             \
  thumb_decode_##op_type();                                                   \
  access_type##_memory_##mem_type(address, reg_op, 2);                        \
  check_alert_##access_type(thumb);                                           \
  goto thumb_next;                                                            \
}                                                                             \

#define thumb_conditional_branch(condition)                                   \
{                                                                             \
  thumb_decode_branch_cond();                                                 \
  pc += (condition) ? (u32)(br_offset * 2) + 4 : 2;                           \
  goto thumb_branch;                                                          \
}                                                                             \

/* When a mode change occurs from non-FIQ to non-FIQ retire the current
 * reg[13] and reg[14] into reg_mode[cpu_mode][5] and reg_mode[cpu_mode][6]
 * respectively and load into reg[13] and reg[14] reg_mode[new_mode][5] and
 * reg_mode[new_mode][6]. When swapping to/from FIQ retire/load reg[8]
 * through reg[14] to/from reg_mode[MODE_FIQ][0] through reg_mode[MODE_FIQ][6],
 * and load/retire the reg[8] through reg[12] the other modes share from/to
 * reg_mode[MODE_USER][0] through reg_mode[MODE_USER][4].
 *
 * Modes that do not exist have the registers of the undefined mode: they need an
 * SPSR, and there are six. */

const u32 cpu_modes[16] =
{
  MODE_USER, MODE_FIQ, MODE_IRQ, MODE_SUPERVISOR,
  MODE_INVALID, MODE_INVALID, MODE_INVALID, MODE_ABORT,
  MODE_INVALID, MODE_INVALID, MODE_INVALID, MODE_UNDEFINED,
  MODE_INVALID, MODE_INVALID, MODE_INVALID, MODE_SYSTEM
};

/* ARM/Thumb mode is stored in the flags directly, this is simpler than
 * shadowing it since it has a constant 1bit represenation. */

u32 instruction_count = 0;

void set_cpu_mode(cpu_mode_type new_mode)
{
  cpu_mode_type cpu_mode = reg[CPU_MODE];
  u32 i;

  if(cpu_mode == new_mode)
     return;

  /* r8-r12 have two banks: FIQ's, and the one every other mode shares
     (kept in the user/system slots); r13-r14 have one per mode. Retire
     the current mode's registers, then load the new mode's. */
  if(cpu_mode == MODE_FIQ)
  {
     for (i = 8; i < 15; i++)
        REG_MODE(MODE_FIQ)[i - 8] = reg[i];
  }
  else
  {
     if(new_mode == MODE_FIQ)
     {
        for (i = 8; i < 13; i++)
           REG_MODE(MODE_USER)[i - 8] = reg[i];
     }
     REG_MODE(cpu_mode)[5] = reg[REG_SP];
     REG_MODE(cpu_mode)[6] = reg[REG_LR];
  }

  if(new_mode == MODE_FIQ)
  {
     for (i = 8; i < 15; i++)
        reg[i] = REG_MODE(MODE_FIQ)[i - 8];
  }
  else
  {
     if(cpu_mode == MODE_FIQ)
     {
        for (i = 8; i < 13; i++)
           reg[i] = REG_MODE(MODE_USER)[i - 8];
     }
     reg[REG_SP] = REG_MODE(new_mode)[5];
     reg[REG_LR] = REG_MODE(new_mode)[6];
  }

  reg[CPU_MODE] = new_mode;
}

#define cpu_has_interrupt()                                                   \
  (!(reg[REG_CPSR] & 0x80) && read_ioreg(REG_IME) &&                          \
    (read_ioreg(REG_IE) & read_ioreg(REG_IF)))

/* Returns whether the CPU has a pending interrupt. */
cpu_alert_type check_interrupt(void)
{
  return (cpu_has_interrupt()) ? CPU_ALERT_IRQ : CPU_ALERT_NONE;
}

/* Checks for pending IRQs and raises them. This changes the CPU mode
 * which means that it must be called with a valid CPU state. */
u32 check_and_raise_interrupts(void)
{
  /* Check any IRQ flag pending, IME and CPSR-IRQ enabled */
  if (cpu_has_interrupt())
  {
    /* Value after the FIQ returns, should be improved */
    reg[REG_BUS_VALUE] = 0xe55ec002;

    /* Interrupt handler in BIOS */
    REG_MODE(MODE_IRQ)[6] = reg[REG_PC] + 4;
    REG_SPSR(MODE_IRQ) = reg[REG_CPSR];
    reg[REG_CPSR] = 0xD2;
    reg[REG_PC] = 0x00000018;

    set_cpu_mode(MODE_IRQ);

    /* Wake up CPU if it is stopped/sleeping. */
    if (reg[CPU_HALT_STATE] == CPU_STOP ||
        reg[CPU_HALT_STATE] == CPU_HALT)
      reg[CPU_HALT_STATE] = CPU_ACTIVE;

    return 1;
  }
  return 0;
}

/* This function marks a pending interrupt but does not raise it.
 * It simply updates IF register and returns whether the IRQ needs
 * to be raised (that is, IE/IME/CPSR enable the IRQ).
 * Safe to call via dynarec without proper registers saved. */
cpu_alert_type flag_interrupt(irq_type irq_raised)
{
  /* Flag interrupt */
  write_ioreg(REG_IF, read_ioreg(REG_IF) | irq_raised);

  return check_interrupt();
}

#ifndef HAVE_DYNAREC

/* When switching modes set spsr[new_mode] to cpsr. Modifying PC as the
 * target of a data proc instruction will set cpsr to spsr[cpu_mode]. */
u32 reg[64];
u32 spsr[6];
u32 reg_mode[7][7];

u8 *memory_map_read [8 * 1024];
u16 oam_ram[512];
u16 palette_ram[512];
u16 palette_ram_converted[512];
u8 ewram[1024 * 256 * 2];
u8 iwram[1024 * 32 * 2];
u8 vram[1024 * 96];
u16 io_registers[512];
#endif

/* The cases of a switch, for ranges of 8 and 16 values */
#define case_8(n)                                                             \
  case (n) + 0: case (n) + 1: case (n) + 2: case (n) + 3:                     \
  case (n) + 4: case (n) + 5: case (n) + 6: case (n) + 7                      \

#define case_16(n)                                                            \
  case_8(n): case_8((n) + 8)                                                  \

/* THUMB instructions by their upper eight bits. There are ten in the index, which
 * the ALU operations need. */
#define thumb_case(n)                                                         \
  case ((n) * 4) + 0: case ((n) * 4) + 1:                                     \
  case ((n) * 4) + 2: case ((n) * 4) + 3                                      \

#define thumb_case_8(n)                                                       \
  case_16((n) * 4): case_16(((n) * 4) + 16)                                   \

#define cond_hi()  (c_flag && z_value != 0)
#define cond_ge()  ((s32)(n_value ^ v_value) >= 0)
#define cond_gt()  (z_value != 0 && cond_ge())

/* Loops that wait for something to change, like a flag of an interrupt handler or
 * VCOUNT. Between two calls of update_gba nothing changes what they read. So if a
 * round of one leaves all registers as they were, the others until the next call do
 * the same, and only their time matters.
 *
 * This is looked for after update_gba, when a program that waits is in its loop. It
 * works on what is left to run: with most of that set aside, the interpreter comes
 * back after an instruction, and the dynarec at the next branch. So they run a
 * round themselves, which takes as long as it always does. */
#define IDLE_MAX_STEPS  24      /* Instructions of a round */
#define IDLE_MAX_LOADS  4
#define IDLE_LOOK_AGAIN 256     /* Cycles */

typedef enum
{
  IDLE_OFF,
  IDLE_LATER,         /* Look for a loop when the cycles to run now are over */
  IDLE_ENTER,         /* Get to the start of the loop */
  IDLE_ROUND          /* Do a round */
} idle_state_type;

static struct
{
  idle_state_type state;
  bool running;       /* Whether nothing but the loop ran since the last call */
  s32 aside;          /* Cycles that are left, other than those to run now */
  s32 round_cycles;   /* What was left at the start of the round */
  u32 rounds, steps;
  u32 pause;          /* How many calls of update_gba not to look after */
  u32 misses;         /* How often no loop was found, in a row */

  /* The loop, and what it loads: in words, with a mask for the bytes */
  bool checked;       /* Whether it is one that can wait, with ... */
  bool thumb;
  u32 start, end;     /* First and last instruction */
  u32 code_size;
  u32 code[IDLE_MAX_STEPS];
  u32 needs;          /* The registers at its start that addresses depend on */
  u32 loads;
  u32 load_address[IDLE_MAX_LOADS];
  u32 load_mask[IDLE_MAX_LOADS];
  u32 load_value[IDLE_MAX_LOADS];
  u32 regs[16];       /* At its start, with the CPSR instead of the PC */

  /* The cycles of a round that does not change the registers, 0 if there was none,
   * with what they depend on */
  s32 period;
  s32 least;          /* The interpreter and the dynarecs do not have the same */
  s32 last_period;    /* The same for the last one, as an estimate for the next */
  u32 waitcnt;
} idle;

#define IDLE_NO_LOOP 0xFFFFFFFF

/* Looks for a branch that goes back, to a loop that the PC is in or gets to: without
 * calls or stores up to there. Returns the address it is at. */
static u32 idle_find_branch(const u8 *code, u32 pc, u32 *target)
{
  const u32 page = pc >> 15;
  u32 at, opcode;

  if(reg[REG_CPSR] & 0x20)
  {
    for(at = pc; at < pc + IDLE_MAX_STEPS * 2 && (at >> 15) == page; at += 2)
    {
      opcode = readaddress16(code, at & 0x7FFF);
      switch(opcode >> 12)
      {
        case 0xD:
          if((opcode & 0xF00) >= 0xE00)           /* SWI */
            return IDLE_NO_LOOP;
          *target = at + 4 + (u32)((s8)opcode * 2);
          if(*target <= at)
            return at;
          break;
        case 0xE:
          *target = at + 4 + (u32)((s32)(opcode << 21) >> 20);
          return (*target <= at && !(opcode & 0x800)) ? at : IDLE_NO_LOOP;
        case 0x4:
          if((opcode & 0xF00) == 0x700)           /* BX */
            return IDLE_NO_LOOP;
          break;
        case 0x5:
        case 0x6:
        case 0x7:
        case 0x8:
        case 0x9:
          if(!(opcode & 0x800) && ((opcode >> 12) != 5 || (opcode & 0x600) != 0x600))
            return IDLE_NO_LOOP;                  /* Stores */
          break;
        case 0xB:
        case 0xC:
        case 0xF:
          return IDLE_NO_LOOP;
      }
    }
    return IDLE_NO_LOOP;
  }

  for(at = pc; at < pc + IDLE_MAX_STEPS * 4 && (at >> 15) == page; at += 4)
  {
    opcode = readaddress32(code, at & 0x7FFF);
    if(((opcode >> 25) & 7) == 5)
    {
      if(opcode & 0x01000000)                     /* BL */
        return IDLE_NO_LOOP;
      *target = at + 8 + (u32)((s32)(opcode << 8) >> 6);
      if(*target <= at)
        return at;
      if((opcode >> 28) == 0xE)
        return IDLE_NO_LOOP;
    }
    else if(((opcode >> 25) & 7) >= 4 || (opcode & 0x0C100000) == 0x04000000)
      return IDLE_NO_LOOP;                        /* Block transfers, stores, SWI */
  }
  return IDLE_NO_LOOP;
}

/* What an instruction does, of those that such a loop can have */
typedef struct
{
  bool load;
  u32 address, size;  /* Of a load */
  u32 needs;          /* The registers that the address depends on */
  u32 rd;             /* Register that it writes, 16 if none */
  bool known;         /* Whether this is the value it writes */
  u32 value;
  u32 from;           /* The register that depends on, 16 if none */
} idle_op;

/* Reads an instruction with some registers. The bits in known are those that have
 * the right value. Returns whether it only changes registers and flags. */
static bool idle_thumb(u32 opcode, u32 pc, const u32 *r, u32 known, idle_op *op)
{
  const u32 rb = (opcode >> 3) & 7;
  const u32 rd = opcode & 7;
  const u32 rd8 = (opcode >> 8) & 7;
  const u32 imm = (opcode >> 6) & 31;

  op->load = op->known = false;
  op->needs = 1 << rb;
  op->from = 16;
  op->rd = rd;
  switch(opcode >> 11)
  {
    case 0x00:                          /* LSL */
      op->known = (known >> rb) & 1;
      op->from = rb;
      op->value = r[rb] << imm;
      return true;
    case 0x01:
    case 0x02:
    case 0x03:                          /* LSR, ASR, ADD, SUB */
      return true;
    case 0x04:                          /* MOV */
      op->rd = rd8;
      op->known = true;
      op->value = opcode & 0xFF;
      return true;
    case 0x05:                          /* CMP */
      op->rd = 16;
      return true;
    case 0x06:
    case 0x07:                          /* ADD, SUB */
      op->rd = rd8;
      op->known = (known >> rd8) & 1;
      op->from = rd8;
      op->value = (opcode & 0x800) ? r[rd8] - (opcode & 0xFF) :
       r[rd8] + (opcode & 0xFF);
      return true;
    case 0x08:                          /* ALU operations, high registers */
      if(!(opcode & 0x400))
      {
        if(((0xD00 >> ((opcode >> 6) & 15)) & 1))       /* TST, CMP, CMN */
          op->rd = 16;
        return true;
      }
      op->rd = ((opcode & 0x300) == 0x100) ? 16 : (rd | ((opcode >> 4) & 8));
      return op->rd != REG_PC && (opcode & 0x300) != 0x300;
    case 0x14:
    case 0x15:                          /* ADD to the PC or SP */
      op->rd = rd8;
      return true;
    case 0x1A:
    case 0x1B:
    case 0x1C:                          /* Branches */
      op->rd = 16;
      return true;

    case 0x09:                          /* Loads */
      op->needs = 0;
      op->rd = rd8;
      op->address = ((pc + 4) & ~3U) + (opcode & 0xFF) * 4;
      op->size = 4;
      break;
    case 0x0A:
    case 0x0B:
      if(((opcode >> 9) & 7) < 3)
        return false;
      op->needs |= 1 << (imm & 7);
      op->address = r[rb] + r[imm & 7];
      /* LDRSB, LDR, LDRH, LDRB, LDRSH */
      op->size = (0x21241 >> ((((opcode >> 9) & 7) - 3) * 4)) & 7;
      break;
    case 0x0D:
      op->address = r[rb] + imm * 4;
      op->size = 4;
      break;
    case 0x0F:
      op->address = r[rb] + imm;
      op->size = 1;
      break;
    case 0x11:
      op->address = r[rb] + imm * 2;
      op->size = 2;
      break;
    case 0x13:
      op->needs = 1 << REG_SP;
      op->rd = rd8;
      op->address = r[REG_SP] + (opcode & 0xFF) * 4;
      op->size = 4;
      break;
    default:
      return false;
  }
  return op->load = true;
}

static bool idle_arm(u32 opcode, u32 pc, const u32 *r, idle_op *op)
{
  const u32 rn = (opcode >> 16) & 15;
  const u32 rm = opcode & 15;
  const bool always = (opcode >> 28) == 0xE;
  const u32 alu = (opcode >> 21) & 15;
  u32 offset;

  op->load = op->known = false;
  op->from = 16;
  op->rd = (opcode >> 12) & 15;
  op->needs = (rn == REG_PC) ? 0 : 1 << rn;
  switch((opcode >> 25) & 7)
  {
    case 0:
      if((opcode & 0x90) == 0x90)
      {
        /* LDRH, LDRSB and LDRSH without writeback */
        if((opcode & 0x01300000) != 0x01100000 || !(opcode & 0x60))
          return false;
        if(opcode & 0x00400000)
          offset = ((opcode >> 4) & 0xF0) | rm;
        else
        {
          offset = r[rm];
          op->needs |= 1 << rm;
        }
        op->size = (opcode & 0x20) ? 2 : 1;
        break;
      }
      /* fallthrough */
    case 1:
      /* Data processing, but not MRS, MSR and BX */
      if((opcode & 0x01900000) == 0x01000000 || op->rd == REG_PC)
        return false;
      if(alu >= 8 && alu < 12)                    /* TST, TEQ, CMP, CMN */
        op->rd = 16;
      else if(always && alu == 13 && (opcode & 0x02000000))
      {
        op->known = true;                         /* MOV */
        ror(op->value, opcode & 0xFF, (opcode >> 7) & 30);
      }
      return true;
    case 3:
      if((opcode & 0xFF0))                        /* Shifts */
        return false;
      /* fallthrough */
    case 2:
      /* LDR and LDRB without writeback */
      if((opcode & 0x01300000) != 0x01100000)
        return false;
      offset = opcode & 0xFFF;
      if(opcode & 0x02000000)
      {
        offset = r[rm];
        op->needs |= 1 << rm;
      }
      op->size = (opcode & 0x00400000) ? 1 : 4;
      break;
    case 5:                                       /* B, not BL */
      op->rd = 16;
      return !(opcode & 0x01000000);
    default:
      return false;
  }
  if(op->rd == REG_PC)
    return false;
  op->address = ((rn == REG_PC) ? pc + 8 : r[rn]) +
   ((opcode & 0x00800000) ? offset : 0 - offset);
  return op->load = true;
}

/* Whether what is at an address only changes in update_gba, or if the program
 * writes to it. The devices of cartridges may do so when they are read. */
static bool idle_address(u32 address)
{
  switch(address >> 24)
  {
    case 0x02: case 0x03: case 0x05: case 0x06: case 0x07:
    case 0x09: case 0x0A: case 0x0B: case 0x0C:
      return true;
    case 0x04:
      address &= 0xFFFFFC;
      return address <= 0x04 ||                     /* DISPSTAT, VCOUNT */
       (address >= 0x100 && address < 0x110) ||     /* Timers */
       address == 0x130 ||                          /* KEYINPUT */
       address == 0x200 || address == 0x208;        /* IE, IF, IME */
    case 0x08:
      return (address & 0xFFFFFF) >= 0x100;         /* Not the RTC and such */
    default:
      return false;
  }
}

static u32 idle_read(u32 address)
{
  const u8 *memory = memory_map_read[address >> 15];
  return memory ? readaddress32(memory, address & 0x7FFC) : read_memory32(address);
}

/* Goes through the loop with the registers as they are at its start. Returns
 * whether it only changes registers and flags, and all it loads is known not to
 * change by itself. */
static bool idle_check_loop(const u8 *code)
{
  const bool thumb = (reg[REG_CPSR] & 0x20) != 0;
  u32 known = 0x7FFF;
  u32 skipped = 0;        /* What is before this may be jumped over */
  u32 r[17];
  u32 from[17];           /* The registers at the start that these depend on */
  u32 at, i;

  memcpy(r, reg, sizeof(r));
  for(i = 0; i < 16; i++)
    from[i] = 1 << i;
  idle.checked = false;
  idle.thumb = thumb;
  idle.loads = 0;
  idle.needs = 0;
  for(at = idle.start; at <= idle.end; at += thumb ? 2 : 4)
  {
    u32 opcode, target = 0;
    idle_op op = {0};

    if(thumb)
    {
      opcode = readaddress16(code, at & 0x7FFF);
      if(!idle_thumb(opcode, at, r, known, &op))
        return false;
      if((opcode >> 12) == 0xD)
        target = at + 4 + (u32)((s8)opcode * 2);
    }
    else
    {
      opcode = readaddress32(code, at & 0x7FFF);
      if(!idle_arm(opcode, at, r, &op))
        return false;
      if(((opcode >> 25) & 7) == 5)
        target = at + 8 + (u32)((s32)(opcode << 8) >> 6);
    }

    if(target && at != idle.end)
    {
      if(target <= at)
        return false;
      if(target <= idle.end && target > skipped)
        skipped = target;
    }

    if(op.load)
    {
      for(i = 0; i < 15; i++)
      {
        if((op.needs >> i) & 1)
          idle.needs |= from[i];
      }
      if((op.needs & ~known) || !idle_address(op.address))
        return false;
      if(!op.needs && !((op.address ^ at) >> 15) && (at >> 24) >= 8)
      {
        /* A constant next to the code, in the ROM */
        op.known = op.size == 4 && !(op.address & 3) &&
         (thumb || (opcode >> 28) == 0xE);
        op.value = readaddress32(code, op.address & 0x7FFC);
      }
      else
      {
        const u32 shift = (op.address & (4 - op.size)) * 8;
        u32 mask = 0xFFFFFFFF;
        if(op.size != 4 && !(op.address & (op.size - 1)))
          mask = ((1U << (op.size * 8)) - 1) << shift;
        if(idle.loads == IDLE_MAX_LOADS)
          return false;
        i = idle.loads++;
        idle.load_address[i] = op.address & ~3U;
        idle.load_mask[i] = mask;
      }
    }

    if(op.known && at >= skipped)
    {
      r[op.rd] = op.value;
      known |= 1 << op.rd;
      from[op.rd] = (op.from == 16) ? 0 : from[op.from];
    }
    else
      known &= ~(1U << op.rd);
  }
  idle.code_size = at - idle.start;
  memcpy(idle.code, code + (idle.start & 0x7FFF), idle.code_size);
  return idle.checked = true;
}

/* Whether a program is in the same loop, if it is in one there */
static bool idle_same_loop(void)
{
  const u8 *code = memory_map_read[idle.start >> 15];
  return idle.checked && code && idle.thumb == ((reg[REG_CPSR] & 0x20) != 0) &&
   !memcmp(idle.code, code + (idle.start & 0x7FFF), idle.code_size);
}

/* Whether it loads from the same addresses as when it was checked */
static bool idle_same_addresses(void)
{
  u32 i, needs;
  for(i = 0, needs = idle.needs; needs; i++, needs >>= 1)
  {
    if((needs & 1) && reg[i] != idle.regs[i])
      return false;
  }
  return true;
}

/* Whether the registers are the same as at the start of the loop then */
static bool idle_same_regs(void)
{
  return reg[REG_CPSR] == idle.regs[REG_PC] &&
   !memcmp(idle.regs, reg, sizeof(u32) * REG_PC);
}

/* Whether a round would be the same as the one that did not change anything, if it
 * starts with the same registers */
static bool idle_same_inputs(void)
{
  u32 i;
  if(!idle.period || idle.waitcnt != read_ioreg(REG_WAITCNT))
    return false;
  for(i = 0; i < idle.loads; i++)
  {
    if((idle_read(idle.load_address[i]) & idle.load_mask[i]) != idle.load_value[i])
      return false;
  }
  return true;
}

static s32 idle_stop(s32 cycles)
{
  idle.state = IDLE_OFF;
  return cycles;
}

/* Takes off all rounds that fit. (least is the least that something is run for) */
static s32 idle_skip(s32 cycles, s32 least)
{
  idle.pause = idle.misses = 0;
  idle.running = true;
  return idle_stop((cycles - least) % idle.period + least);
}

/* At the start of the loop: do a round, if one was not enough yet */
static s32 idle_at_start(s32 cycles, s32 least)
{
  const u8 *code = memory_map_read[idle.start >> 15];
  u32 i;

  if(idle.state == IDLE_ROUND)
  {
    if(idle_same_regs())
    {
      for(i = 0; i < idle.loads; i++)
        idle.load_value[i] = idle_read(idle.load_address[i]) & idle.load_mask[i];
      idle.period = idle.last_period = idle.round_cycles - cycles;
      idle.waitcnt = read_ioreg(REG_WAITCNT);
      return idle_skip(cycles, least);
    }
    /* What update_gba changed can take a few to get to all registers. */
    if(++idle.rounds == 3)
      return idle_stop(cycles);
  }
  else
  {
    if(idle.checked && idle_same_regs() && idle_same_inputs())
      return idle_skip(cycles, least);
    /* Finding that a loop changes its registers takes longer. */
    if(++idle.misses > 16)
      idle.pause = 14;
    idle.rounds = (idle.misses > 16) ? 1 : 0;
  }

  idle.period = 0;
  if(!code || ((!idle.checked || !idle_same_addresses()) && !idle_check_loop(code)))
    return idle_stop(cycles);
  memcpy(idle.regs, reg, sizeof(u32) * REG_PC);
  idle.regs[REG_PC] = reg[REG_CPSR];
  idle.state = IDLE_ROUND;
  idle.round_cycles = cycles;
  idle.steps = 0;

  /* The interpreter would come back after each instruction. If this turns out to be
   * more than a round, or not all of one, it goes on until it is at the start. */
  if(least && idle.last_period && idle.last_period < cycles)
    least = idle.last_period;
  idle.aside = cycles - least;
  return least;
}

/* Looks for a loop at the PC */
static s32 idle_look(s32 cycles, s32 least)
{
  const u32 pc = reg[REG_PC];

  /* A program that waits mostly is in the same loop as before. */
  if(pc - idle.start > idle.end - idle.start || !idle_same_loop())
  {
    u32 end = IDLE_NO_LOOP, start = 0;

    /* The BIOS stops the CPU to wait, and interrupts start in it. */
    if((pc >> 24) != 0 && (pc >> 24) != 0x04 && idle_address(pc) &&
     memory_map_read[pc >> 15])
      end = idle_find_branch(memory_map_read[pc >> 15], pc, &start);

    if(end == IDLE_NO_LOOP || ((start ^ end) >> 15) ||
     end - start >= IDLE_MAX_STEPS * ((reg[REG_CPSR] & 0x20) ? 2 : 4))
    {
      /* It may get to such a loop before the next call, so look again in a while.
       * But a program that did not wait for some time mostly goes on like that:
       * look less often then. (There are two events in a line, so this is not
       * always the same one.) The dynarec needs less time for the rest. */
      if((pc >> 24) != 0 && ++idle.misses > 16)
        idle.pause = 6;
      else if(least && cycles > IDLE_LOOK_AGAIN)
      {
        idle.state = IDLE_LATER;
        idle.aside = cycles - IDLE_LOOK_AGAIN;
        return IDLE_LOOK_AGAIN;
      }
      return idle_stop(cycles);
    }
    if(start != idle.start || end != idle.end || !idle_same_loop())
    {
      idle.checked = false;
      idle.last_period = 0;
    }
    idle.start = start;
    idle.end = end;
  }

  if(pc == idle.start)
    return idle_at_start(cycles, least);
  idle.state = IDLE_ENTER;
  idle.steps = 0;
  idle.aside = cycles - least;
  return least;
}

/* The same if update_gba has to run now, with the cycles that were set aside */
static INLINE s32 idle_cancel(s32 cycles)
{
  cycles += idle.aside;
  idle.aside = 0;
  idle.running = false;
  return idle_stop(cycles);
}

/* Goes on when the cycles to run now are over, but not those set aside. The PC and
 * the CPSR have to be up to date. Returns the cycles to run now. */
static NO_INLINE s32 idle_continue(s32 cycles, s32 least)
{
  cycles += idle.aside;
  idle.aside = 0;

  if(cycles < least)
    return idle_stop(cycles);
  /* (At the start of an outer loop there can be one that is closer) */
  if(idle.state == IDLE_LATER ||
   (idle.state == IDLE_ENTER && reg[REG_PC] == idle.start && !idle.checked))
    return idle_look(cycles, least);
  if(reg[REG_PC] == idle.start)
    return idle_at_start(cycles, least);
  if(++idle.steps > IDLE_MAX_STEPS || (idle.state == IDLE_ROUND &&
   reg[REG_PC] - idle.start > idle.end - idle.start))
    return idle_stop(cycles);
  idle.aside = cycles - least;
  return least;
}

/* Starts to look for a loop after update_gba. The addresses that the overrides and
 * the cheats have are compared with every PC, so these are left alone. */
static INLINE s32 idle_begin(u32 update_ret, s32 least)
{
  const s32 cycles = cycles_to_run(update_ret);
  const bool running = idle.running && !pc_changed(update_ret);

  idle.running = false;
  if(idle.pause)
  {
    idle.pause--;
    return cycles;
  }
  if(cycles <= 1 || (cheat_master_hook & idle_loop_target_pc) != 0xFFFFFFFF)
    return cycles;
  if(idle.least != least)
  {
    idle.least = least;
    idle.period = idle.last_period = 0;
  }
  /* It is somewhere in the loop, and goes on like that */
  else if(running && idle_same_inputs() && idle_same_loop())
    return idle_skip(cycles, least);
  return idle_look(cycles, least);
}

#ifdef HAVE_DYNAREC
/* The dynarec goes on until its cycles are negative */
u32 function_cc update_gba_dynarec(int remaining_cycles)
{
  u32 result;

  if(idle.state != IDLE_OFF)
  {
    remaining_cycles = idle_continue(remaining_cycles, 0);
    if(remaining_cycles >= 0)
      return remaining_cycles;
  }
  result = update_gba(remaining_cycles);
  if(completed_frame(result) || pc_changed(result))
  {
    idle.running = false;
    return result;
  }
  return idle_begin(result, 0);
}

/* The same after a store that stops the CPU, or changes when the next event is */
u32 function_cc update_gba_halt(int remaining_cycles)
{
  return update_gba(idle_cancel(remaining_cycles));
}
#endif

static u32 execute_arm_internal(u32 cycles, const bool uncached_only)
{
  /* The flags: Z is set if z_value is 0, N and V are the upper bits of n_value
   * and v_value. The upper bits of the CPSR have the flags only after
   * collapse_flags. */
  u32 n_value, z_value, c_flag, v_value;
  s32 cycles_remaining = cycles;
  const u32 cheat_hook = cheat_master_hook;
  const u32 idle_loop = idle_loop_target_pc;
  /* (A mask, as with a condition the compiler makes a second loop for it) */
  const u32 uncached_mask = uncached_only ? 1 : 0;
  /* The 32KB block where the PC is, its memory and its wait states. It starts as
   * one where the PC is not. */
  u32 pc, pc_block = ~reg[REG_PC], pc_base = pc_block;
  const u8 *pc_address_block;
  uintptr_t pc_code = 0;   /* The memory, less the address of the block */
  const u8 *fetch_seq = ws_cyc_seq[0], *fetch_nseq = ws_cyc_nseq[0];
  /* What the CPU fetched before a store changed it, see keep_fetched */
  u32 fetched[2], fetched_pc = 0, fetched_step = 0, fetched_left = 0;
  u32 update_ret, cpu_alert;

  /* The instruction, its operands and temporary values */
  u32 opcode;
  u32 rn, rd, rs, rm, ro, rb, rdhi, rdlo;
  u32 imm, imm_ror, offset, psr_pfield, store_mask;
  u32 shift, reg_sh, reg_offset, reg_op, address;
  u32 _sa, _sb, _sc, src, dest, temp;
  s32 br_offset;

  while(1)
  {
    /* Do not execute until CPU is active */
    if(reg[CPU_HALT_STATE] != CPU_ACTIVE)
    {
       cycles_remaining = idle_cancel(cycles_remaining);
       update_ret = update_gba(cycles_remaining);
       if(completed_frame(update_ret))
          return update_ret;

       cycles_remaining = cycles_to_run(update_ret);
    }

    extract_flags();

    if(reg[REG_CPSR] & 0x20)
      goto thumb_loop;

arm_loop:
    pc = reg[REG_PC] & ~0x03;

    do
    {
       check_pc_region();

arm_fetch:
       /* Execute ARM instruction */
       using_instruction(arm);
       opcode = readaddress32((const u8 *)(pc_code + pc), 0);

       if((opcode >> 28) != 0xE)
       {
          switch(opcode >> 28)
          {
             case 0x0:   /* EQ */
                if(z_value != 0)
                   arm_next_instruction();
                break;
             case 0x1:   /* NE */
                if(z_value == 0)
                   arm_next_instruction();
                break;
             case 0x2:   /* CS */
                if(!c_flag)
                   arm_next_instruction();
                break;
             case 0x3:   /* CC */
                if(c_flag)
                   arm_next_instruction();
                break;
             case 0x4:   /* MI */
                if((s32)n_value >= 0)
                   arm_next_instruction();
                break;
             case 0x5:   /* PL */
                if((s32)n_value < 0)
                   arm_next_instruction();
                break;
             case 0x6:   /* VS */
                if((s32)v_value >= 0)
                   arm_next_instruction();
                break;
             case 0x7:   /* VC */
                if((s32)v_value < 0)
                   arm_next_instruction();
                break;
             case 0x8:   /* HI */
                if(!cond_hi())
                   arm_next_instruction();
                break;
             case 0x9:   /* LS */
                if(cond_hi())
                   arm_next_instruction();
                break;
             case 0xA:   /* GE */
                if(!cond_ge())
                   arm_next_instruction();
                break;
             case 0xB:   /* LT */
                if(cond_ge())
                   arm_next_instruction();
                break;
             case 0xC:   /* GT */
                if(!cond_gt())
                   arm_next_instruction();
                break;
             case 0xD:   /* LE */
                if(cond_gt())
                   arm_next_instruction();
                break;
             default:    /* Reserved - treat as "never" */
                arm_next_instruction();
          }
       }

       #ifdef TRACE_INSTRUCTIONS
       interp_trace_instruction(pc, 1);
       #endif

       switch((opcode >> 20) & 0xFF)
       {
          case 0x00:
             if((opcode & 0x90) == 0x90)
             {
                if(opcode & 0x20)
                {
                   /* STRH rd, [rn], -rm */
                   arm_access_memory(store, no_op, half_reg, u16, yes, - reg[rm]);
                }
                else
                {
                   /* MUL rd, rm, rs */
                   arm_multiply(no_op, no);
                }
             }
             else
             {
                /* AND rd, rn, reg_op */
                arm_data_proc(reg[rn] & reg_sh, reg);
             }
             break;

          case 0x01:
             if((opcode & 0x90) == 0x90)
             {
                switch((opcode >> 5) & 0x03)
                {
                   case 0:
                      /* MULS rd, rm, rs */
                      arm_multiply(no_op, yes);
                      break;

                   case 1:
                      /* LDRH rd, [rn], -rm */
                      arm_access_memory(load, no_op, half_reg, u16, yes, - reg[rm]);
                      break;

                   case 2:
                      /* LDRSB rd, [rn], -rm */
                      arm_access_memory(load, no_op, half_reg, s8, yes, - reg[rm]);
                      break;

                   case 3:
                      /* LDRSH rd, [rn], -rm */
                      arm_access_memory(load, no_op, half_reg, s16, yes, - reg[rm]);
                      break;
                }
             }
             else
             {
                /* ANDS rd, rn, reg_op */
                arm_data_proc_logic_flags(reg[rn] & reg_sh, reg);
             }
             break;

          case 0x02:
             if((opcode & 0x90) == 0x90)
             {
                if(opcode & 0x20)
                {
                   /* STRH rd, [rn], -rm */
                   arm_access_memory(store, no_op, half_reg, u16, yes, - reg[rm]);
                }
                else
                {
                   /* MLA rd, rm, rs, rn */
                   arm_multiply(+ reg[rn], no);
                }
             }
             else
             {
                /* EOR rd, rn, reg_op */
                arm_data_proc(reg[rn] ^ reg_sh, reg);
             }
             break;

          case 0x03:
             if((opcode & 0x90) == 0x90)
             {
                switch((opcode >> 5) & 0x03)
                {
                   case 0:
                      /* MLAS rd, rm, rs, rn */
                      arm_multiply(+ reg[rn], yes);
                      break;

                   case 1:
                      /* LDRH rd, [rn], -rm */
                      arm_access_memory(load, no_op, half_reg, u16, yes, - reg[rm]);
                      break;

                   case 2:
                      /* LDRSB rd, [rn], -rm */
                      arm_access_memory(load, no_op, half_reg, s8, yes, - reg[rm]);
                      break;

                   case 3:
                      /* LDRSH rd, [rn], -rm */
                      arm_access_memory(load, no_op, half_reg, s16, yes, - reg[rm]);
                      break;
                }
             }
             else
             {
                /* EORS rd, rn, reg_op */
                arm_data_proc_logic_flags(reg[rn] ^ reg_sh, reg);
             }
             break;

          case 0x04:
             if((opcode & 0x90) == 0x90)
             {
                /* STRH rd, [rn], -imm */
                arm_access_memory(store, no_op, half_imm, u16, yes, - offset);
             }
             else
             {
                /* SUB rd, rn, reg_op */
                arm_data_proc(reg[rn] - reg_sh, reg);
             }
             break;

          case 0x05:
             if((opcode & 0x90) == 0x90)
             {
                switch((opcode >> 5) & 0x03)
                {
                   case 0:
                      /* Reserved: it stays here */
                      goto arm_cycles;

                   case 1:
                      /* LDRH rd, [rn], -imm */
                      arm_access_memory(load, no_op, half_imm, u16, yes, - offset);
                      break;

                   case 2:
                      /* LDRSB rd, [rn], -imm */
                      arm_access_memory(load, no_op, half_imm, s8, yes, - offset);
                      break;

                   case 3:
                      /* LDRSH rd, [rn], -imm */
                      arm_access_memory(load, no_op, half_imm, s16, yes, - offset);
                      break;
                }
             }
             else
             {
                /* SUBS rd, rn, reg_op */
                arm_data_proc_sub_flags(reg[rn], reg_sh, 1, reg);
             }
             break;

          case 0x06:
             if((opcode & 0x90) == 0x90)
             {
                /* STRH rd, [rn], -imm */
                arm_access_memory(store, no_op, half_imm, u16, yes, - offset);
             }
             else
             {
                /* RSB rd, rn, reg_op */
                arm_data_proc(reg_sh - reg[rn], reg);
             }
             break;

          case 0x07:
             if((opcode & 0x90) == 0x90)
             {
                switch((opcode >> 5) & 0x03)
                {
                   case 0:
                      /* Reserved: it stays here */
                      goto arm_cycles;

                   case 1:
                      /* LDRH rd, [rn], -imm */
                      arm_access_memory(load, no_op, half_imm, u16, yes, - offset);
                      break;

                   case 2:
                      /* LDRSB rd, [rn], -imm */
                      arm_access_memory(load, no_op, half_imm, s8, yes, - offset);
                      break;

                   case 3:
                      /* LDRSH rd, [rn], -imm */
                      arm_access_memory(load, no_op, half_imm, s16, yes, - offset);
                      break;
                }
             }
             else
             {
                /* RSBS rd, rn, reg_op */
                arm_data_proc_sub_flags(reg_sh, reg[rn], 1, reg);
             }
             break;

          case 0x08:
             if((opcode & 0x90) == 0x90)
             {
                if(opcode & 0x20)
                {
                   /* STRH rd, [rn], +rm */
                   arm_access_memory(store, no_op, half_reg, u16, yes, + reg[rm]);
                }
                else
                {
                   /* UMULL rd, rm, rs */
                   arm_multiply_long(no_op, no, u);
                }
             }
             else
             {
                /* ADD rd, rn, reg_op */
                arm_data_proc(reg[rn] + reg_sh, reg);
             }
             break;

          case 0x09:
             if((opcode & 0x90) == 0x90)
             {
                switch((opcode >> 5) & 0x03)
                {
                   case 0:
                      /* UMULLS rdlo, rdhi, rm, rs */
                      arm_multiply_long(no_op, yes, u);
                      break;

                   case 1:
                      /* LDRH rd, [rn], +rm */
                      arm_access_memory(load, no_op, half_reg, u16, yes, + reg[rm]);
                      break;

                   case 2:
                      /* LDRSB rd, [rn], +rm */
                      arm_access_memory(load, no_op, half_reg, s8, yes, + reg[rm]);
                      break;

                   case 3:
                      /* LDRSH rd, [rn], +rm */
                      arm_access_memory(load, no_op, half_reg, s16, yes, + reg[rm]);
                      break;
                }
             }
             else
             {
                /* ADDS rd, rn, reg_op */
                arm_data_proc_add_flags(reg[rn], reg_sh, 0, reg);
             }
             break;

          case 0x0A:
             if((opcode & 0x90) == 0x90)
             {
                if(opcode & 0x20)
                {
                   /* STRH rd, [rn], +rm */
                   arm_access_memory(store, no_op, half_reg, u16, yes, + reg[rm]);
                }
                else
                {
                   /* UMLAL rd, rm, rs */
                   arm_multiply_long(arm_multiply_long_addop(u), no, u);
                }
             }
             else
             {
                /* ADC rd, rn, reg_op */
                arm_data_proc(reg[rn] + reg_sh + c_flag, reg);
             }
             break;

          case 0x0B:
             if((opcode & 0x90) == 0x90)
             {
                switch((opcode >> 5) & 0x03)
                {
                   case 0:
                      /* UMLALS rdlo, rdhi, rm, rs */
                      arm_multiply_long(arm_multiply_long_addop(u), yes, u);
                      break;

                   case 1:
                      /* LDRH rd, [rn], +rm */
                      arm_access_memory(load, no_op, half_reg, u16, yes, + reg[rm]);
                      break;

                   case 2:
                      /* LDRSB rd, [rn], +rm */
                      arm_access_memory(load, no_op, half_reg, s8, yes, + reg[rm]);
                      break;

                   case 3:
                      /* LDRSH rd, [rn], +rm */
                      arm_access_memory(load, no_op, half_reg, s16, yes, + reg[rm]);
                      break;
                }
             }
             else
             {
                /* ADCS rd, rn, reg_op */
                arm_data_proc_add_flags(reg[rn], reg_sh, c_flag, reg);
             }
             break;

          case 0x0C:
             if((opcode & 0x90) == 0x90)
             {
                if(opcode & 0x20)
                {
                   /* STRH rd, [rn], +imm */
                   arm_access_memory(store, no_op, half_imm, u16, yes, + offset);
                }
                else
                {
                   /* SMULL rd, rm, rs */
                   arm_multiply_long(no_op, no, s);
                }
             }
             else
             {
                /* SBC rd, rn, reg_op */
                arm_data_proc(reg[rn] - (reg_sh + (c_flag ^ 1)), reg);
             }
             break;

          case 0x0D:
             if((opcode & 0x90) == 0x90)
             {
                switch((opcode >> 5) & 0x03)
                {
                   case 0:
                      /* SMULLS rdlo, rdhi, rm, rs */
                      arm_multiply_long(no_op, yes, s);
                      break;

                   case 1:
                      /* LDRH rd, [rn], +imm */
                      arm_access_memory(load, no_op, half_imm, u16, yes, + offset);
                      break;

                   case 2:
                      /* LDRSB rd, [rn], +imm */
                      arm_access_memory(load, no_op, half_imm, s8, yes, + offset);
                      break;

                   case 3:
                      /* LDRSH rd, [rn], +imm */
                      arm_access_memory(load, no_op, half_imm, s16, yes, + offset);
                      break;
                }
             }
             else
             {
                /* SBCS rd, rn, reg_op */
                arm_data_proc_sub_flags(reg[rn], reg_sh, c_flag, reg);
             }
             break;

          case 0x0E:
             if((opcode & 0x90) == 0x90)
             {
                if(opcode & 0x20)
                {
                   /* STRH rd, [rn], +imm */
                   arm_access_memory(store, no_op, half_imm, u16, yes, + offset);
                }
                else
                {
                   /* SMLAL rd, rm, rs */
                   arm_multiply_long(arm_multiply_long_addop(s), no, s);
                }
             }
             else
             {
                /* RSC rd, rn, reg_op */
                arm_data_proc(reg_sh - reg[rn] + c_flag - 1, reg);
             }
             break;

          case 0x0F:
             if((opcode & 0x90) == 0x90)
             {
                switch((opcode >> 5) & 0x03)
                {
                   case 0:
                      /* SMLALS rdlo, rdhi, rm, rs */
                      arm_multiply_long(arm_multiply_long_addop(s), yes, s);
                      break;

                   case 1:
                      /* LDRH rd, [rn], +imm */
                      arm_access_memory(load, no_op, half_imm, u16, yes, + offset);
                      break;

                   case 2:
                      /* LDRSB rd, [rn], +imm */
                      arm_access_memory(load, no_op, half_imm, s8, yes, + offset);
                      break;

                   case 3:
                      /* LDRSH rd, [rn], +imm */
                      arm_access_memory(load, no_op, half_imm, s16, yes, + offset);
                      break;
                }
             }
             else
             {
                /* RSCS rd, rn, reg_op */
                arm_data_proc_sub_flags(reg_sh, reg[rn], c_flag, reg);
             }
             break;

          case 0x10:
             if((opcode & 0x90) == 0x90)
             {
                if(opcode & 0x20)
                {
                   /* STRH rd, [rn - rm] */
                   arm_access_memory(store, - reg[rm], half_reg, u16, no, no_op);
                }
                else
                {
                   /* SWP rd, rm, [rn] */
                   arm_swap(u32);
                }
             }
             else
             {
                /* MRS rd, cpsr */
                arm_psr(reg, read, reg[REG_CPSR]);
             }
             break;

          case 0x11:
             if((opcode & 0x90) == 0x90)
             {
                switch((opcode >> 5) & 0x03)
                {
                   case 0:
                      /* Reserved: it stays here */
                      goto arm_cycles;

                   case 1:
                      /* LDRH rd, [rn - rm] */
                      arm_access_memory(load, - reg[rm], half_reg, u16, no, no_op);
                      break;

                   case 2:
                      /* LDRSB rd, [rn - rm] */
                      arm_access_memory(load, - reg[rm], half_reg, s8, no, no_op);
                      break;

                   case 3:
                      /* LDRSH rd, [rn - rm] */
                      arm_access_memory(load, - reg[rm], half_reg, s16, no, no_op);
                      break;
                }
             }
             else
             {
                /* TST rd, rn, reg_op */
                arm_data_proc_test_logic(reg[rn] & reg_sh, reg);
             }
             break;

          case 0x12:
             if((opcode & 0x90) == 0x90)
             {
                /* STRH rd, [rn - rm]! */
                arm_access_memory(store, - reg[rm], half_reg, u16, yes, no_op);
             }
             else
             {
                if(opcode & 0x10)
                {
                   /* BX rn */
                   arm_decode_branchx(opcode);
                   set_pc(8);
                   src = reg[rn];
                   if(src & 0x01)
                   {
                      reg[REG_PC] = src - 1;
                      reg[REG_CPSR] |= 0x20;
                      goto thumb_loop;
                   }
                   pc = src & ~0x03;
                   goto arm_branch;
                }
                else
                {
                   /* MSR cpsr, rm */
                   arm_psr(reg, store, cpsr);
                }
             }
             break;

          case 0x13:
             if((opcode & 0x90) == 0x90)
             {
                switch((opcode >> 5) & 0x03)
                {
                   case 0:
                      /* Reserved: it stays here */
                      goto arm_cycles;

                   case 1:
                      /* LDRH rd, [rn - rm]! */
                      arm_access_memory(load, - reg[rm], half_reg, u16, yes, no_op);
                      break;

                   case 2:
                      /* LDRSB rd, [rn - rm]! */
                      arm_access_memory(load, - reg[rm], half_reg, s8, yes, no_op);
                      break;

                   case 3:
                      /* LDRSH rd, [rn - rm]! */
                      arm_access_memory(load, - reg[rm], half_reg, s16, yes, no_op);
                      break;
                }
             }
             else
             {
                /* TEQ rd, rn, reg_op */
                arm_data_proc_test_logic(reg[rn] ^ reg_sh, reg);
             }
             break;

          case 0x14:
             if((opcode & 0x90) == 0x90)
             {
                if(opcode & 0x20)
                {
                   /* STRH rd, [rn - imm] */
                   arm_access_memory(store, - offset, half_imm, u16, no, no_op);
                }
                else
                {
                   /* SWPB rd, rm, [rn] */
                   arm_swap(u8);
                }
             }
             else
             {
                /* MRS rd, spsr */
                arm_psr(reg, read, REG_SPSR(reg[CPU_MODE]));
             }
             break;

          case 0x15:
             if((opcode & 0x90) == 0x90)
             {
                switch((opcode >> 5) & 0x03)
                {
                   case 0:
                      /* Reserved: it stays here */
                      goto arm_cycles;

                   case 1:
                      /* LDRH rd, [rn - imm] */
                      arm_access_memory(load, - offset, half_imm, u16, no, no_op);
                      break;

                   case 2:
                      /* LDRSB rd, [rn - imm] */
                      arm_access_memory(load, - offset, half_imm, s8, no, no_op);
                      break;

                   case 3:
                      /* LDRSH rd, [rn - imm] */
                      arm_access_memory(load, - offset, half_imm, s16, no, no_op);
                      break;
                }
             }
             else
             {
                /* CMP rn, reg_op */
                arm_data_proc_test_sub(reg[rn], reg_sh, reg);
             }
             break;

          case 0x16:
             if((opcode & 0x90) == 0x90)
             {
                /* STRH rd, [rn - imm]! */
                arm_access_memory(store, - offset, half_imm, u16, yes, no_op);
             }
             else
             {
                /* MSR spsr, rm */
                arm_psr(reg, store, spsr);
             }
             break;

          case 0x17:
             if((opcode & 0x90) == 0x90)
             {
                switch((opcode >> 5) & 0x03)
                {
                   case 0:
                      /* Reserved: it stays here */
                      goto arm_cycles;

                   case 1:
                      /* LDRH rd, [rn - imm]! */
                      arm_access_memory(load, - offset, half_imm, u16, yes, no_op);
                      break;

                   case 2:
                      /* LDRSB rd, [rn - imm]! */
                      arm_access_memory(load, - offset, half_imm, s8, yes, no_op);
                      break;

                   case 3:
                      /* LDRSH rd, [rn - imm]! */
                      arm_access_memory(load, - offset, half_imm, s16, yes, no_op);
                      break;
                }
             }
             else
             {
                /* CMN rd, rn, reg_op */
                arm_data_proc_test_add(reg[rn], reg_sh, reg);
             }
             break;

          case 0x18:
             if((opcode & 0x90) == 0x90)
             {
                /* STRH rd, [rn + rm] */
                arm_access_memory(store, + reg[rm], half_reg, u16, no, no_op);
             }
             else
             {
                /* ORR rd, rn, reg_op */
                arm_data_proc(reg[rn] | reg_sh, reg);
             }
             break;

          case 0x19:
             if((opcode & 0x90) == 0x90)
             {
                switch((opcode >> 5) & 0x03)
                {
                   case 0:
                      /* Reserved: it stays here */
                      goto arm_cycles;

                   case 1:
                      /* LDRH rd, [rn + rm] */
                      arm_access_memory(load, + reg[rm], half_reg, u16, no, no_op);
                      break;

                   case 2:
                      /* LDRSB rd, [rn + rm] */
                      arm_access_memory(load, + reg[rm], half_reg, s8, no, no_op);
                      break;

                   case 3:
                      /* LDRSH rd, [rn + rm] */
                      arm_access_memory(load, + reg[rm], half_reg, s16, no, no_op);
                      break;
                }
             }
             else
             {
                /* ORRS rd, rn, reg_op */
                arm_data_proc_logic_flags(reg[rn] | reg_sh, reg);
             }
             break;

          case 0x1A:
             if((opcode & 0x90) == 0x90)
             {
                /* STRH rd, [rn + rm]! */
                arm_access_memory(store, + reg[rm], half_reg, u16, yes, no_op);
             }
             else
             {
                /* MOV rd, reg_op */
                arm_data_proc(reg_sh, reg);
             }
             break;

          case 0x1B:
             if((opcode & 0x90) == 0x90)
             {
                switch((opcode >> 5) & 0x03)
                {
                   case 0:
                      /* Reserved: it stays here */
                      goto arm_cycles;

                   case 1:
                      /* LDRH rd, [rn + rm]! */
                      arm_access_memory(load, + reg[rm], half_reg, u16, yes, no_op);
                      break;

                   case 2:
                      /* LDRSB rd, [rn + rm]! */
                      arm_access_memory(load, + reg[rm], half_reg, s8, yes, no_op);
                      break;

                   case 3:
                      /* LDRSH rd, [rn + rm]! */
                      arm_access_memory(load, + reg[rm], half_reg, s16, yes, no_op);
                      break;
                }
             }
             else
             {
                /* MOVS rd, reg_op */
                arm_data_proc_logic_flags(reg_sh, reg);
             }
             break;

          case 0x1C:
             if((opcode & 0x90) == 0x90)
             {
                /* STRH rd, [rn + imm] */
                arm_access_memory(store, + offset, half_imm, u16, no, no_op);
             }
             else
             {
                /* BIC rd, rn, reg_op */
                arm_data_proc(reg[rn] & (~reg_sh), reg);
             }
             break;

          case 0x1D:
             if((opcode & 0x90) == 0x90)
             {
                switch((opcode >> 5) & 0x03)
                {
                   case 0:
                      /* Reserved: it stays here */
                      goto arm_cycles;

                   case 1:
                      /* LDRH rd, [rn + imm] */
                      arm_access_memory(load, + offset, half_imm, u16, no, no_op);
                      break;

                   case 2:
                      /* LDRSB rd, [rn + imm] */
                      arm_access_memory(load, + offset, half_imm, s8, no, no_op);
                      break;

                   case 3:
                      /* LDRSH rd, [rn + imm] */
                      arm_access_memory(load, + offset, half_imm, s16, no, no_op);
                      break;
                }
             }
             else
             {
                /* BICS rd, rn, reg_op */
                arm_data_proc_logic_flags(reg[rn] & (~reg_sh), reg);
             }
             break;

          case 0x1E:
             if((opcode & 0x90) == 0x90)
             {
                /* STRH rd, [rn + imm]! */
                arm_access_memory(store, + offset, half_imm, u16, yes, no_op);
             }
             else
             {
                /* MVN rd, reg_op */
                arm_data_proc(~reg_sh, reg);
             }
             break;

          case 0x1F:
             if((opcode & 0x90) == 0x90)
             {
                switch((opcode >> 5) & 0x03)
                {
                   case 0:
                      /* Reserved: it stays here */
                      goto arm_cycles;

                   case 1:
                      /* LDRH rd, [rn + imm]! */
                      arm_access_memory(load, + offset, half_imm, u16, yes, no_op);
                      break;

                   case 2:
                      /* LDRSB rd, [rn + imm]! */
                      arm_access_memory(load, + offset, half_imm, s8, yes, no_op);
                      break;

                   case 3:
                      /* LDRSH rd, [rn + imm]! */
                      arm_access_memory(load, + offset, half_imm, s16, yes, no_op);
                      break;
                }
             }
             else
             {
                /* MVNS rd, rn, reg_op */
                arm_data_proc_logic_flags(~reg_sh, reg);
             }
             break;

          case 0x20:
             /* AND rd, rn, imm */
             arm_data_proc(reg[rn] & imm, imm);
             break;

          case 0x21:
             /* ANDS rd, rn, imm */
             arm_data_proc_logic_flags(reg[rn] & imm, imm);
             break;

          case 0x22:
             /* EOR rd, rn, imm */
             arm_data_proc(reg[rn] ^ imm, imm);
             break;

          case 0x23:
             /* EORS rd, rn, imm */
             arm_data_proc_logic_flags(reg[rn] ^ imm, imm);
             break;

          case 0x24:
             /* SUB rd, rn, imm */
             arm_data_proc(reg[rn] - imm, imm);
             break;

          case 0x25:
             /* SUBS rd, rn, imm */
             arm_data_proc_sub_flags(reg[rn], imm, 1, imm);
             break;

          case 0x26:
             /* RSB rd, rn, imm */
             arm_data_proc(imm - reg[rn], imm);
             break;

          case 0x27:
             /* RSBS rd, rn, imm */
             arm_data_proc_sub_flags(imm, reg[rn], 1, imm);
             break;

          case 0x28:
             /* ADD rd, rn, imm */
             arm_data_proc(reg[rn] + imm, imm);
             break;

          case 0x29:
             /* ADDS rd, rn, imm */
             arm_data_proc_add_flags(reg[rn], imm, 0, imm);
             break;

          case 0x2A:
             /* ADC rd, rn, imm */
             arm_data_proc(reg[rn] + imm + c_flag, imm);
             break;

          case 0x2B:
             /* ADCS rd, rn, imm */
             arm_data_proc_add_flags(reg[rn], imm, c_flag, imm);
             break;

          case 0x2C:
             /* SBC rd, rn, imm */
             arm_data_proc(reg[rn] - imm + c_flag - 1, imm);
             break;

          case 0x2D:
             /* SBCS rd, rn, imm */
             arm_data_proc_sub_flags(reg[rn], imm, c_flag, imm);
             break;

          case 0x2E:
             /* RSC rd, rn, imm */
             arm_data_proc(imm - reg[rn] + c_flag - 1, imm);
             break;

          case 0x2F:
             /* RSCS rd, rn, imm */
             arm_data_proc_sub_flags(imm, reg[rn], c_flag, imm);
             break;

          case 0x30:
          case 0x31:
             /* TST rn, imm */
             arm_data_proc_test_logic(reg[rn] & imm, imm);
             break;

          case 0x32:
             /* MSR cpsr, imm */
             arm_psr(imm, store, cpsr);
             break;

          case 0x33:
             /* TEQ rn, imm */
             arm_data_proc_test_logic(reg[rn] ^ imm, imm);
             break;

          case 0x34:
          case 0x35:
             /* CMP rn, imm */
             arm_data_proc_test_sub(reg[rn], imm, imm);
             break;

          case 0x36:
             /* MSR spsr, imm */
             arm_psr(imm, store, spsr);
             break;

          case 0x37:
             /* CMN rn, imm */
             arm_data_proc_test_add(reg[rn], imm, imm);
             break;

          case 0x38:
             /* ORR rd, rn, imm */
             arm_data_proc(reg[rn] | imm, imm);
             break;

          case 0x39:
             /* ORRS rd, rn, imm */
             arm_data_proc_logic_flags(reg[rn] | imm, imm);
             break;

          case 0x3A:
             /* MOV rd, imm */
             arm_data_proc(imm, imm);
             break;

          case 0x3B:
             /* MOVS rd, imm */
             arm_data_proc_logic_flags(imm, imm);
             break;

          case 0x3C:
             /* BIC rd, rn, imm */
             arm_data_proc(reg[rn] & (~imm), imm);
             break;

          case 0x3D:
             /* BICS rd, rn, imm */
             arm_data_proc_logic_flags(reg[rn] & (~imm), imm);
             break;

          case 0x3E:
             /* MVN rd, imm */
             arm_data_proc(~imm, imm);
             break;

          case 0x3F:
             /* MVNS rd, imm */
             arm_data_proc_logic_flags(~imm, imm);
             break;

          case 0x40:
             /* STR rd, [rn], -imm */
             arm_access_memory(store, no_op, imm, u32, yes, - offset);
             break;

          case 0x41:
             /* LDR rd, [rn], -imm */
             arm_access_memory(load, no_op, imm, u32, yes, - offset);
             break;

          case 0x42:
             /* STRT rd, [rn], -imm */
             arm_access_memory(store, no_op, imm, u32, yes, - offset);
             break;

          case 0x43:
             /* LDRT rd, [rn], -imm */
             arm_access_memory(load, no_op, imm, u32, yes, - offset);
             break;

          case 0x44:
             /* STRB rd, [rn], -imm */
             arm_access_memory(store, no_op, imm, u8, yes, - offset);
             break;

          case 0x45:
             /* LDRB rd, [rn], -imm */
             arm_access_memory(load, no_op, imm, u8, yes, - offset);
             break;

          case 0x46:
             /* STRBT rd, [rn], -imm */
             arm_access_memory(store, no_op, imm, u8, yes, - offset);
             break;

          case 0x47:
             /* LDRBT rd, [rn], -imm */
             arm_access_memory(load, no_op, imm, u8, yes, - offset);
             break;

          case 0x48:
             /* STR rd, [rn], +imm */
             arm_access_memory(store, no_op, imm, u32, yes, + offset);
             break;

          case 0x49:
             /* LDR rd, [rn], +imm */
             arm_access_memory(load, no_op, imm, u32, yes, + offset);
             break;

          case 0x4A:
             /* STRT rd, [rn], +imm */
             arm_access_memory(store, no_op, imm, u32, yes, + offset);
             break;

          case 0x4B:
             /* LDRT rd, [rn], +imm */
             arm_access_memory(load, no_op, imm, u32, yes, + offset);
             break;

          case 0x4C:
             /* STRB rd, [rn], +imm */
             arm_access_memory(store, no_op, imm, u8, yes, + offset);
             break;

          case 0x4D:
             /* LDRB rd, [rn], +imm */
             arm_access_memory(load, no_op, imm, u8, yes, + offset);
             break;

          case 0x4E:
             /* STRBT rd, [rn], +imm */
             arm_access_memory(store, no_op, imm, u8, yes, + offset);
             break;

          case 0x4F:
             /* LDRBT rd, [rn], +imm */
             arm_access_memory(load, no_op, imm, u8, yes, + offset);
             break;

          case 0x50:
             /* STR rd, [rn - imm] */
             arm_access_memory(store, - offset, imm, u32, no, no_op);
             break;

          case 0x51:
             /* LDR rd, [rn - imm] */
             arm_access_memory(load, - offset, imm, u32, no, no_op);
             break;

          case 0x52:
             /* STR rd, [rn - imm]! */
             arm_access_memory(store, - offset, imm, u32, yes, no_op);
             break;

          case 0x53:
             /* LDR rd, [rn - imm]! */
             arm_access_memory(load, - offset, imm, u32, yes, no_op);
             break;

          case 0x54:
             /* STRB rd, [rn - imm] */
             arm_access_memory(store, - offset, imm, u8, no, no_op);
             break;

          case 0x55:
             /* LDRB rd, [rn - imm] */
             arm_access_memory(load, - offset, imm, u8, no, no_op);
             break;

          case 0x56:
             /* STRB rd, [rn - imm]! */
             arm_access_memory(store, - offset, imm, u8, yes, no_op);
             break;

          case 0x57:
             /* LDRB rd, [rn - imm]! */
             arm_access_memory(load, - offset, imm, u8, yes, no_op);
             break;

          case 0x58:
             /* STR rd, [rn + imm] */
             arm_access_memory(store, + offset, imm, u32, no, no_op);
             break;

          case 0x59:
             /* LDR rd, [rn + imm] */
             arm_access_memory(load, + offset, imm, u32, no, no_op);
             break;

          case 0x5A:
             /* STR rd, [rn + imm]! */
             arm_access_memory(store, + offset, imm, u32, yes, no_op);
             break;

          case 0x5B:
             /* LDR rd, [rn + imm]! */
             arm_access_memory(load, + offset, imm, u32, yes, no_op);
             break;

          case 0x5C:
             /* STRB rd, [rn + imm] */
             arm_access_memory(store, + offset, imm, u8, no, no_op);
             break;

          case 0x5D:
             /* LDRB rd, [rn + imm] */
             arm_access_memory(load, + offset, imm, u8, no, no_op);
             break;

          case 0x5E:
             /* STRB rd, [rn + imm]! */
             arm_access_memory(store, + offset, imm, u8, yes, no_op);
             break;

          case 0x5F:
             /* LDRBT rd, [rn + imm]! */
             arm_access_memory(load, + offset, imm, u8, yes, no_op);
             break;

          case 0x60:
             /* STR rd, [rn], -reg_op */
             arm_access_memory(store, no_op, reg, u32, yes, - reg_offset);
             break;

          case 0x61:
             /* LDR rd, [rn], -reg_op */
             arm_access_memory(load, no_op, reg, u32, yes, - reg_offset);
             break;

          case 0x62:
             /* STRT rd, [rn], -reg_op */
             arm_access_memory(store, no_op, reg, u32, yes, - reg_offset);
             break;

          case 0x63:
             /* LDRT rd, [rn], -reg_op */
             arm_access_memory(load, no_op, reg, u32, yes, - reg_offset);
             break;

          case 0x64:
             /* STRB rd, [rn], -reg_op */
             arm_access_memory(store, no_op, reg, u8, yes, - reg_offset);
             break;

          case 0x65:
             /* LDRB rd, [rn], -reg_op */
             arm_access_memory(load, no_op, reg, u8, yes, - reg_offset);
             break;

          case 0x66:
             /* STRBT rd, [rn], -reg_op */
             arm_access_memory(store, no_op, reg, u8, yes, - reg_offset);
             break;

          case 0x67:
             /* LDRBT rd, [rn], -reg_op */
             arm_access_memory(load, no_op, reg, u8, yes, - reg_offset);
             break;

          case 0x68:
             /* STR rd, [rn], +reg_op */
             arm_access_memory(store, no_op, reg, u32, yes, + reg_offset);
             break;

          case 0x69:
             /* LDR rd, [rn], +reg_op */
             arm_access_memory(load, no_op, reg, u32, yes, + reg_offset);
             break;

          case 0x6A:
             /* STRT rd, [rn], +reg_op */
             arm_access_memory(store, no_op, reg, u32, yes, + reg_offset);
             break;

          case 0x6B:
             /* LDRT rd, [rn], +reg_op */
             arm_access_memory(load, no_op, reg, u32, yes, + reg_offset);
             break;

          case 0x6C:
             /* STRB rd, [rn], +reg_op */
             arm_access_memory(store, no_op, reg, u8, yes, + reg_offset);
             break;

          case 0x6D:
             /* LDRB rd, [rn], +reg_op */
             arm_access_memory(load, no_op, reg, u8, yes, + reg_offset);
             break;

          case 0x6E:
             /* STRBT rd, [rn], +reg_op */
             arm_access_memory(store, no_op, reg, u8, yes, + reg_offset);
             break;

          case 0x6F:
             /* LDRBT rd, [rn], +reg_op */
             arm_access_memory(load, no_op, reg, u8, yes, + reg_offset);
             break;

          case 0x70:
             /* STR rd, [rn - reg_op] */
             arm_access_memory(store, - reg_offset, reg, u32, no, no_op);
             break;

          case 0x71:
             /* LDR rd, [rn - reg_op] */
             arm_access_memory(load, - reg_offset, reg, u32, no, no_op);
             break;

          case 0x72:
             /* STR rd, [rn - reg_op]! */
             arm_access_memory(store, - reg_offset, reg, u32, yes, no_op);
             break;

          case 0x73:
             /* LDR rd, [rn - reg_op]! */
             arm_access_memory(load, - reg_offset, reg, u32, yes, no_op);
             break;

          case 0x74:
             /* STRB rd, [rn - reg_op] */
             arm_access_memory(store, - reg_offset, reg, u8, no, no_op);
             break;

          case 0x75:
             /* LDRB rd, [rn - reg_op] */
             arm_access_memory(load, - reg_offset, reg, u8, no, no_op);
             break;

          case 0x76:
             /* STRB rd, [rn - reg_op]! */
             arm_access_memory(store, - reg_offset, reg, u8, yes, no_op);
             break;

          case 0x77:
             /* LDRB rd, [rn - reg_op]! */
             arm_access_memory(load, - reg_offset, reg, u8, yes, no_op);
             break;

          case 0x78:
             /* STR rd, [rn + reg_op] */
             arm_access_memory(store, + reg_offset, reg, u32, no, no_op);
             break;

          case 0x79:
             /* LDR rd, [rn + reg_op] */
             arm_access_memory(load, + reg_offset, reg, u32, no, no_op);
             break;

          case 0x7A:
             /* STR rd, [rn + reg_op]! */
             arm_access_memory(store, + reg_offset, reg, u32, yes, no_op);
             break;

          case 0x7B:
             /* LDR rd, [rn + reg_op]! */
             arm_access_memory(load, + reg_offset, reg, u32, yes, no_op);
             break;

          case 0x7C:
             /* STRB rd, [rn + reg_op] */
             arm_access_memory(store, + reg_offset, reg, u8, no, no_op);
             break;

          case 0x7D:
             /* LDRB rd, [rn + reg_op] */
             arm_access_memory(load, + reg_offset, reg, u8, no, no_op);
             break;

          case 0x7E:
             /* STRB rd, [rn + reg_op]! */
             arm_access_memory(store, + reg_offset, reg, u8, yes, no_op);
             break;

          case 0x7F:
             /* LDRBT rd, [rn + reg_op]! */
             arm_access_memory(load, + reg_offset, reg, u8, yes, no_op);
             break;

          /* STM and LDM: DA, IA, DB and IB, with or without writeback */
          case_16(0x80):
          case_16(0x90):
             set_pc(0);
             if(opcode & 0x00100000)
             {
                temp = exec_arm_block_load(opcode);
                cycles_remaining -= temp >> 8;
                if((opcode & 0x00408000) == 0x00408000)
                   arm_spsr_restore();
             }
             else
             {
                temp = exec_arm_block_store(opcode);
                cpu_alert = temp & 0xFF;
                cycles_remaining -= temp >> 8;
                check_alert_store(arm);
             }
             break;

          case_16(0xA0):
             /* B offset */
             arm_decode_branch();
             pc += br_offset + 8;
             goto arm_branch;

          case_16(0xB0):
             /* BL offset */
             arm_decode_branch();
             reg[REG_LR] = pc + 4;
             pc += br_offset + 8;
             goto arm_branch;

          case_16(0xF0):
            collapse_flags();
            reg[REG_BUS_VALUE] = 0xe3a02004;  /* After SWI, we read bios[0xE4] */
            REG_MODE(MODE_SUPERVISOR)[6] = pc + 4;
            REG_SPSR(MODE_SUPERVISOR) = reg[REG_CPSR];
            reg[REG_PC] = 0x00000008;
            /* Move to ARM mode, Supervisor mode and disable IRQs */
            reg[REG_CPSR] = (reg[REG_CPSR] & ~0x3F) | 0x13 | 0x80;
            set_cpu_mode(MODE_SUPERVISOR);
            break;

          default:
             /* Coprocessor instructions, reserved on GBA: it stays here */
             goto arm_cycles;
       }

arm_done:
       pc = reg[REG_PC] & ~0x03;
       goto arm_cycles;

arm_branch:
       fetch_cycles(arm, 1, true);
       continue;

arm_next:
       pc += 4;

arm_cycles:
       fetch_cycles(arm, 1, false);

    } while(cycles_remaining > 0 || fetched_left);
    goto out_of_cycles;

thumb_loop:
    pc = reg[REG_PC] & ~0x01;

    do
    {
       check_pc_region();

thumb_fetch:
       /* Execute THUMB instruction */
       using_instruction(thumb);
       opcode = readaddress16((const u8 *)(pc_code + pc), 0);

       #ifdef TRACE_INSTRUCTIONS
       interp_trace_instruction(pc, 0);
       #endif

       switch((opcode >> 6) & 0x3FF)
       {
          thumb_case_8(0x00):
             /* LSL rd, rs, offset */
             thumb_shift(shift, lsl, imm);
             break;

          thumb_case_8(0x08):
             /* LSR rd, rs, offset */
             thumb_shift(shift, lsr, imm);
             break;

          thumb_case_8(0x10):
             /* ASR rd, rs, offset */
             thumb_shift(shift, asr, imm);
             break;

          thumb_case(0x18):
          thumb_case(0x19):
             /* ADD rd, rs, rn */
             thumb_add(add_sub, rd, reg[rs], reg[rn], 0);
             break;

          thumb_case(0x1A):
          thumb_case(0x1B):
             /* SUB rd, rs, rn */
             thumb_sub(add_sub, rd, reg[rs], reg[rn], 1);
             break;

          thumb_case(0x1C):
          thumb_case(0x1D):
             /* ADD rd, rs, imm */
             thumb_add(add_sub_imm, rd, reg[rs], imm, 0);
             break;

          thumb_case(0x1E):
          thumb_case(0x1F):
             /* SUB rd, rs, imm */
             thumb_sub(add_sub_imm, rd, reg[rs], imm, 1);
             break;

          thumb_case_8(0x20):
             /* MOV r0..7, imm */
             thumb_logic(imm, ((opcode >> 8) & 7), imm);
             break;

          thumb_case_8(0x28):
             /* CMP r0..7, imm */
             thumb_test_sub(imm, reg[(opcode >> 8) & 7], imm);
             break;

          thumb_case_8(0x30):
             /* ADD r0..7, imm */
             thumb_add(imm, ((opcode >> 8) & 7), reg[(opcode >> 8) & 7], imm, 0);
             break;

          thumb_case_8(0x38):
             /* SUB r0..7, imm */
             thumb_sub(imm, ((opcode >> 8) & 7), reg[(opcode >> 8) & 7], imm, 1);
             break;

          case 0x100:
             /* AND rd, rs */
             thumb_logic(alu_op, rd, reg[rd] & reg[rs]);
             break;

          case 0x101:
             /* EOR rd, rs */
             thumb_logic(alu_op, rd, reg[rd] ^ reg[rs]);
             break;

          case 0x102:
             /* LSL rd, rs */
             thumb_shift(alu_op, lsl, reg);
             break;

          case 0x103:
             /* LSR rd, rs */
             thumb_shift(alu_op, lsr, reg);
             break;

          case 0x104:
             /* ASR rd, rs */
             thumb_shift(alu_op, asr, reg);
             break;

          case 0x105:
             /* ADC rd, rs */
             thumb_add(alu_op, rd, reg[rd], reg[rs], c_flag);
             break;

          case 0x106:
             /* SBC rd, rs */
             thumb_sub(alu_op, rd, reg[rd], reg[rs], c_flag);
             break;

          case 0x107:
             /* ROR rd, rs */
             thumb_shift(alu_op, ror, reg);
             break;

          case 0x108:
             /* TST rd, rs */
             thumb_test_logic(alu_op, reg[rd] & reg[rs]);
             break;

          case 0x109:
             /* NEG rd, rs */
             thumb_sub(alu_op, rd, 0, reg[rs], 1);
             break;

          case 0x10A:
             /* CMP rd, rs */
             thumb_test_sub(alu_op, reg[rd], reg[rs]);
             break;

          case 0x10B:
             /* CMN rd, rs */
             thumb_test_add(alu_op, reg[rd], reg[rs]);
             break;

          case 0x10C:
             /* ORR rd, rs */
             thumb_logic(alu_op, rd, reg[rd] | reg[rs]);
             break;

          case 0x10D:
             /* MUL rd, rs */
             thumb_logic(alu_op, rd, reg[rd] * reg[rs]);
             break;

          case 0x10E:
             /* BIC rd, rs */
             thumb_logic(alu_op, rd, reg[rd] & (~reg[rs]));
             break;

          case 0x10F:
             /* MVN rd, rs */
             thumb_logic(alu_op, rd, ~reg[rs]);
             break;

          thumb_case(0x44):
             /* ADD rd, rs */
             thumb_hireg_op(reg[rd] + reg[rs]);
             break;

          thumb_case(0x45):
             /* CMP rd, rs */
             {
                set_pc(4);
                thumb_decode_hireg_op();
                _sa = reg[rd];
                _sb = reg[rs];
                dest = _sa - _sb;
                calculate_flags_sub(dest, _sa, _sb, 1);
             }
             goto thumb_next;

          thumb_case(0x46):
             /* MOV rd, rs */
             thumb_hireg_op(reg[rs]);
             break;

          thumb_case(0x47):
             /* BX rs */
             {
                thumb_decode_hireg_op();
                set_pc(4);
                src = reg[rs];
                if(src & 0x01)
                {
                   reg[REG_PC] = src - 1;
                }
                else
                {
                   /* Switch to ARM mode */
                   reg[REG_PC] = src;
                   reg[REG_CPSR] &= ~0x20;
                   goto arm_loop;
                }
             }
             break;

          thumb_case_8(0x48):
             /* LDR r0..7, [pc + imm] */
             thumb_access_memory(load, imm, (pc & ~2) + (imm * 4) + 4, reg[(opcode >> 8) & 7], u32);
             break;

          thumb_case(0x50):
          thumb_case(0x51):
             /* STR rd, [rb + ro] */
             thumb_access_memory(store, mem_reg, reg[rb] + reg[ro], reg[rd], u32);
             break;

          thumb_case(0x52):
          thumb_case(0x53):
             /* STRH rd, [rb + ro] */
             thumb_access_memory(store, mem_reg, reg[rb] + reg[ro], reg[rd], u16);
             break;

          thumb_case(0x54):
          thumb_case(0x55):
             /* STRB rd, [rb + ro] */
             thumb_access_memory(store, mem_reg, reg[rb] + reg[ro], reg[rd], u8);
             break;

          thumb_case(0x56):
          thumb_case(0x57):
             /* LDSB rd, [rb + ro] */
             thumb_access_memory(load, mem_reg, reg[rb] + reg[ro], reg[rd], s8);
             break;

          thumb_case(0x58):
          thumb_case(0x59):
             /* LDR rd, [rb + ro] */
             thumb_access_memory(load, mem_reg, reg[rb] + reg[ro], reg[rd], u32);
             break;

          thumb_case(0x5A):
          thumb_case(0x5B):
             /* LDRH rd, [rb + ro] */
             thumb_access_memory(load, mem_reg, reg[rb] + reg[ro], reg[rd], u16);
             break;

          thumb_case(0x5C):
          thumb_case(0x5D):
             /* LDRB rd, [rb + ro] */
             thumb_access_memory(load, mem_reg, reg[rb] + reg[ro], reg[rd], u8);
             break;

          thumb_case(0x5E):
          thumb_case(0x5F):
             /* LDSH rd, [rb + ro] */
             thumb_access_memory(load, mem_reg, reg[rb] + reg[ro], reg[rd], s16);
             break;

          thumb_case_8(0x60):
             /* STR rd, [rb + imm] */
             thumb_access_memory(store, mem_imm, reg[rb] + (imm * 4), reg[rd], u32);
             break;

          thumb_case_8(0x68):
             /* LDR rd, [rb + imm] */
             thumb_access_memory(load, mem_imm, reg[rb] + (imm * 4), reg[rd], u32);
             break;

          thumb_case_8(0x70):
             /* STRB rd, [rb + imm] */
             thumb_access_memory(store, mem_imm, reg[rb] + imm, reg[rd], u8);
             break;

          thumb_case_8(0x78):
             /* LDRB rd, [rb + imm] */
             thumb_access_memory(load, mem_imm, reg[rb] + imm, reg[rd], u8);
             break;

          thumb_case_8(0x80):
             /* STRH rd, [rb + imm] */
             thumb_access_memory(store, mem_imm, reg[rb] + (imm * 2), reg[rd], u16);
             break;

          thumb_case_8(0x88):
             /* LDRH rd, [rb + imm] */
             thumb_access_memory(load, mem_imm, reg[rb] + (imm * 2), reg[rd], u16);
             break;

          thumb_case_8(0x90):
             /* STR r0..7, [sp + imm] */
             thumb_access_memory(store, imm, reg[REG_SP] + (imm * 4), reg[(opcode >> 8) & 7], u32);
             break;

          thumb_case_8(0x98):
             /* LDR r0..7, [sp + imm] */
             thumb_access_memory(load, imm, reg[REG_SP] + (imm * 4), reg[(opcode >> 8) & 7], u32);
             break;

          thumb_case_8(0xA0):
             /* ADD r0..7, pc, +imm */
             thumb_add_noflags(imm, ((opcode >> 8) & 7), (pc & ~2) + 4, (imm * 4));
             break;

          thumb_case_8(0xA8):
             /* ADD r0..7, sp, +imm */
             thumb_add_noflags(imm, ((opcode >> 8) & 7), reg[REG_SP], (imm * 4));
             break;

          thumb_case(0xB0):
          thumb_case(0xB1):
          thumb_case(0xB2):
          thumb_case(0xB3):
             if((opcode >> 7) & 0x01)
             {
                /* ADD sp, -imm */
                thumb_add_noflags(add_sp, 13, reg[REG_SP], -(imm * 4));
             }
             else
             {
                /* ADD sp, +imm */
                thumb_add_noflags(add_sp, 13, reg[REG_SP], (imm * 4));
             }
             break;

          thumb_case(0xB4):  /* PUSH rlist */
          thumb_case(0xB5):  /* PUSH rlist, lr */
             set_pc(0);
             temp = exec_thumb_block_store(REG_SP, opcode & 0xFF,
              opcode & 0x100, 0);
             cpu_alert = temp & 0xFF;
             cycles_remaining -= temp >> 8;
             check_alert_store(thumb);
             break;

          thumb_case(0xBC):  /* POP rlist */
          thumb_case(0xBD):  /* POP rlist, pc */
             set_pc(0);
             temp = exec_thumb_block_load(REG_SP, opcode & 0xFF,
              opcode & 0x100);
             cycles_remaining -= temp >> 8;
             break;

          thumb_case_8(0xC0):    /* STMIA r0..7!, rlist */
             set_pc(0);
             temp = exec_thumb_block_store((opcode >> 8) & 7, opcode & 0xFF,
              0, 1);
             cpu_alert = temp & 0xFF;
             cycles_remaining -= temp >> 8;
             check_alert_store(thumb);
             break;

          thumb_case_8(0xC8):    /* LDMIA r0..7!, rlist */
             set_pc(0);
             temp = exec_thumb_block_load((opcode >> 8) & 7, opcode & 0xFF, 0);
             cycles_remaining -= temp >> 8;
             break;

          thumb_case(0xD0):   /* BEQ label */
             thumb_conditional_branch(z_value == 0);
             break;
          thumb_case(0xD1):   /* BNE label */
             thumb_conditional_branch(z_value != 0);
             break;
          thumb_case(0xD2):   /* BCS label */
             thumb_conditional_branch(c_flag);
             break;
          thumb_case(0xD3):   /* BCC label */
             thumb_conditional_branch(!c_flag);
             break;
          thumb_case(0xD4):   /* BMI label */
             thumb_conditional_branch((s32)n_value < 0);
             break;
          thumb_case(0xD5):   /* BPL label */
             thumb_conditional_branch((s32)n_value >= 0);
             break;
          thumb_case(0xD6):   /* BVS label */
             thumb_conditional_branch((s32)v_value < 0);
             break;
          thumb_case(0xD7):   /* BVC label */
             thumb_conditional_branch((s32)v_value >= 0);
             break;
          thumb_case(0xD8):   /* BHI label */
             thumb_conditional_branch(cond_hi());
             break;
          thumb_case(0xD9):   /* BLS label */
             thumb_conditional_branch(!cond_hi());
             break;
          thumb_case(0xDA):   /* BGE label */
             thumb_conditional_branch(cond_ge());
             break;
          thumb_case(0xDB):   /* BLT label */
             thumb_conditional_branch(!cond_ge());
             break;
          thumb_case(0xDC):   /* BGT label */
             thumb_conditional_branch(cond_gt());
             break;
          thumb_case(0xDD):   /* BLE label */
             thumb_conditional_branch(!cond_gt());
             break;

          thumb_case(0xDF):
             collapse_flags();
             REG_MODE(MODE_SUPERVISOR)[6] = pc + 2;
             REG_SPSR(MODE_SUPERVISOR) = reg[REG_CPSR];
             reg[REG_PC] = 0x00000008;
             /* Move to ARM mode, Supervisor mode and disable IRQs */
             reg[REG_CPSR] = (reg[REG_CPSR] & ~0x3F) | 0x13 | 0x80;
             set_cpu_mode(MODE_SUPERVISOR);
             reg[REG_BUS_VALUE] = 0xe3a02004;  /* After SWI, we read bios[0xE4] */
             goto arm_loop;
             break;

          thumb_case_8(0xE0):
             /* B label */
             thumb_decode_branch();
             br_offset = ((s32)(offset << 21) >> 20) + 4;
             pc += br_offset;
             goto thumb_branch;

          thumb_case_8(0xF0):
             /* (low word) BL label */
             thumb_decode_branch();
             reg[REG_LR] = pc + 4 + ((s32)(offset << 21) >> 9);
             goto thumb_next;

          thumb_case_8(0xF8):
             /* (high word) BL label */
             thumb_decode_branch();
             temp = (pc + 2) | 0x01;
             pc = (reg[REG_LR] + (offset * 2)) & ~0x01;
             reg[REG_LR] = temp;
             goto thumb_branch;

          default:
             /* Reserved: it stays here */
             goto thumb_cycles;
       }

       pc = reg[REG_PC] & ~0x01;
       goto thumb_cycles;

thumb_branch:
       fetch_cycles(thumb, 0, true);
       continue;

thumb_next:
       pc += 2;

thumb_cycles:
       fetch_cycles(thumb, 0, false);

    } while(cycles_remaining > 0 || fetched_left);

out_of_cycles:
    reg[REG_PC] = pc;
    collapse_flags();
    if(!uncached_only && idle.state != IDLE_OFF)
    {
       cycles_remaining = idle_continue(cycles_remaining, 1);
       if(cycles_remaining > 0)
          continue;
    }
    update_ret = update_gba(cycles_remaining);
    if (completed_frame(update_ret))
    {
       idle.running = false;
       return update_ret;
    }
    cycles_remaining = uncached_only ? cycles_to_run(update_ret) :
     idle_begin(update_ret, 1);
    continue;

leave_uncached:
    reg[REG_PC] = pc;
    collapse_flags();
    if(cycles_remaining > 0)
       return cycles_remaining;
    return update_gba(cycles_remaining);

    /* A store enabled a pending interrupt, or stopped the CPU (or asked for its
     * next event to be recomputed) */
arm_alert:
    pc = reg[REG_PC];
    cycles_remaining -= ws_cyc_seq[(pc >> 24) & 0xF][1];
    goto alert;

thumb_alert:
    pc = reg[REG_PC];
    cycles_remaining -= ws_cyc_seq[(pc >> 24) & 0xF][0];

alert:
    if(pc == idle_loop && cycles_remaining > 0)
       cycles_remaining = 0;

    collapse_flags();
    if(cpu_alert & CPU_ALERT_IRQ)
       check_and_raise_interrupts();
    if(cpu_alert & CPU_ALERT_HALT)
    {
       cycles_remaining = idle_cancel(cycles_remaining);
       update_ret = update_gba(cycles_remaining);
       if (completed_frame(update_ret))
          return update_ret;
       cycles_remaining = cycles_to_run(update_ret);
    }
  }
}

void execute_arm(u32 cycles)
{
  execute_arm_internal(cycles, false);
}

u32 function_cc execute_arm_uncached(u32 cycles)
{
  /* Code in VRAM is never cached, which covers what is rewritten by stores, DMA
   * and mirrored addresses. Neither is what a program finds in the palette, OAM,
   * the I/O registers or where there is no memory. */
  u32 result;
  cycles = idle_cancel(cycles);
  if ((s32)cycles <= 0) {
    result = update_gba(cycles);
    if (!completed_frame(result) && !pc_has_blocks(reg[REG_PC]))
      result = execute_arm_internal(cycles_to_run(result), true);
  } else {
    result = execute_arm_internal(cycles, true);
  }
#ifdef HAVE_DYNAREC
  /* Interpreted routines may write I/EWRAM without the JIT's SMC handlers.
   * Discard those translations before returning to compiled execution. */
  if(block_regions & BLOCK_REGIONS_RAM)
    clear_translation_cache_ram();
#endif
  return result;
}

void init_cpu(void)
{
  bool force_game_boot = false;
  u32 i;

  /* Initialize CPU registers */
  memset(reg, 0, REG_USERDEF * sizeof(u32));
  memset(reg_mode, 0, sizeof(reg_mode));
  for (i = 0; i < sizeof(spsr)/sizeof(spsr[0]); i++)
    spsr[i] = 0x00000010;

  reg[CPU_HALT_STATE] = CPU_ACTIVE;
  reg[REG_SLEEP_CYCLES] = 0;
  memset(&idle, 0, sizeof(idle));

  if (selected_boot_mode == boot_bios)
  {
    u8 *rom0 = memory_map_read[0x8000000 / (32 * 1024)];
    if (!rom0 || memcmp(&rom0[0x04], gba_header_logo, sizeof(gba_header_logo)) != 0)
      force_game_boot = true;

  }

  if (selected_boot_mode == boot_game || force_game_boot) {
    reg[REG_SP] = 0x03007F00;
    reg[REG_PC] = 0x08000000;
    reg[REG_CPSR] = 0x0000001F;  /* system mode */
    reg[CPU_MODE] = MODE_SYSTEM;
  } else {
    reg[REG_SP] = 0x03007F00;
    reg[REG_PC] = 0x00000000;
    reg[REG_CPSR] = 0x00000013 | 0xC0;  /* supervisor */
    reg[CPU_MODE] = MODE_SUPERVISOR;
  }

  /* Stack pointers are set by BIOS, we set them
   * nevertheless, should we not boot from BIOS */
  REG_MODE(MODE_USER)[5] = 0x03007F00;
  REG_MODE(MODE_IRQ)[5] = 0x03007FA0;
  REG_MODE(MODE_FIQ)[5] = 0x03007FA0;
  REG_MODE(MODE_SUPERVISOR)[5] = 0x03007FE0;
}

bool cpu_check_savestate(const u8 *src)
{
  const u8 *cpudoc = bson_find_key(src, "cpu");
  if (!cpudoc)
    return false;

  return bson_contains_key(cpudoc, "bus-value", BSON_TYPE_INT32) &&
         bson_contains_key(cpudoc, "regs", BSON_TYPE_ARR) &&
         bson_contains_key(cpudoc, "spsr", BSON_TYPE_ARR) &&
         bson_contains_key(cpudoc, "regmod", BSON_TYPE_ARR);
}


bool cpu_read_savestate(const u8 *src)
{
  const u8 *cpudoc = bson_find_key(src, "cpu");
  if (!(bson_read_int32(cpudoc, "bus-value", &reg[REG_BUS_VALUE]) &&
        bson_read_int32_array(cpudoc, "regs", reg, REG_ARCH_COUNT) &&
        bson_read_int32_array(cpudoc, "spsr", spsr, 6) &&
        bson_read_int32_array(cpudoc, "regmod", (u32*)reg_mode, 7*7)))
    return false;

  /* The mode is an index. (Invalid modes had one past the last SPSR) */
  if ((reg[CPU_MODE] & ~0x10U) > (MODE_INVALID & 0x0F))
    reg[CPU_MODE] = MODE_INVALID;
  return true;
}

unsigned cpu_write_savestate(u8 *dst)
{
  u8 *wbptr, *startp = dst;
  bson_start_document(dst, "cpu", wbptr);
  bson_write_int32array(dst, "regs", reg, REG_ARCH_COUNT);
  bson_write_int32array(dst, "spsr", spsr, 6);
  bson_write_int32array(dst, "regmod", reg_mode, 7*7);
  bson_write_int32(dst, "bus-value", reg[REG_BUS_VALUE]);

  bson_finish_document(dst, wbptr);
  return (unsigned int)(dst - startp);
}
