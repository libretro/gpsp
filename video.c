/* gameplaySP
 *
 * Copyright (C) 2006 Exophase <exophase@gmail.com>
 * Copyright (C) 2023 David Guillen Fandos <david@davidgf.net>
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

/* The renderers are written once, as functions that take what they are
 * specialized for (pixel mode, color depth, mosaic...) as their first
 * arguments. These functions are always inlined into small functions that
 * pass constants, which leaves one specialized renderer for each. RESOLVE is
 * the exception: it is seldom used, so it has a single renderer. */
#if defined(_MSC_VER)
  #define SPECIALIZE static __forceinline
#elif defined(__GNUC__)
  #define SPECIALIZE static __inline__ __attribute__((always_inline))
#else
  #define SPECIALIZE static INLINE
#endif

/* Object blending modes */
#define OBJ_MOD_NORMAL     0
#define OBJ_MOD_SEMITRAN   1
#define OBJ_MOD_WINDOW     2
#define OBJ_MOD_INVALID    3

/* BLDCNT color effect modes */
#define COL_EFFECT_NONE    0
#define COL_EFFECT_BLEND   1
#define COL_EFFECT_BRIGHT  2
#define COL_EFFECT_DARK    3

/* Byte length of a complete tile row in 4bpp and 8bpp. */
#define TILE_WIDTH(is8bpp) ((is8bpp) ?  8 :  4)
#define TILE_SIZE(is8bpp)  ((is8bpp) ? 64 : 32)

/* Sprite rendering cycles */
#define REND_CYC_MAX          32768   /* Theoretical max is 17920 */
#define REND_CYC_SCANLINE      1210
#define REND_CYC_REDUCED        954

/* What a renderer writes for a pixel.
 * An index has the palette index in bits 0-8 (so bit 8 is set for objects), bit
 * 9 is set if the pixel belongs to a 1st target layer, bit 10 if it belongs to
 * a 2nd target layer and bit 11 if it belongs to a semi-transparent object. */
typedef enum
{
  FULLCOLOR,  /* 16 bit: the color */
  INDEX16,    /* 16 bit: the index, to apply dark/bright later */
  INDEX32,    /* 32 bit: the index */
  STACK32,    /* 32 bit: the index, with the one that was there above it */
  FRONT,      /* 16 bit: the color, if nothing was rendered there before */
  PIXCOPY,    /* 16 bit: the pixel one line below. For the object window */
  RESOLVE     /* 32 bit: the index and the priority. For all objects at once */
} pixmode;

#define PIX_IS32(mode) \
  ((mode) == INDEX32 || (mode) == STACK32 || (mode) == RESOLVE)

/* RESOLVE has the priority in bits 16-18 (4 where there is no object yet), and
 * objects that are for the object window have a flag.
 *
 * For mosaic, bits 12-13 have the priority of the last object that wrote the
 * pixel, also if that was transparent and there is no other, and bit 15 tells
 * whether it has mosaic. */
#define RESOLVE_PRIO       0x00070000
#define RESOLVE_LAST       0x00003000
#define RESOLVE_MOSAIC     0x00008000
#define RESOLVE_EMPTY      0x00040000
#define RESOLVE_WINDOW     0x80000000

/* The line has a margin on each side of it, as wide as a regular object: that
 * way none of those needs to be clipped. */
#define RESOLVE_MARGIN     64

/* An index with the one that it covers above it. It is a sum so that compilers
 * do not mix it with the bits of the index, which go together best. */
#define STACK_PIXEL(index, below)  ((index) + ((below) << 16))

/* Pixels are addressed by position, from the pointer to the first one. */
#define PIX16(dst, x)   (((u16*)(dst))[x])
#define PIX32(dst, x)   (((u32*)(dst))[x])
#define PIX_AT(mode, dst, x) \
  ((void*)((u8*)(dst) + (x) * (PIX_IS32(mode) ? 4 : 2)))

/* How a bitmap or an object maps to the scanline */
typedef enum
{
  BLIT,     /* No scaling nor rotation on the X axis */
  SCALED,   /* Some scaling (on the X axis) but no rotation */
  ROTATED   /* Rotation (and perhaps scaling too) */
} bm_rendmode;

/* Masks to work on the three channels of a color at once, spread to 32 bits as
 * 0G0R0B: the channels, and the bits that they overflow into. Factors are at
 * most 16, so a channel can not reach the next one. */
#ifdef USE_XBGR1555_FORMAT
  #define OVFG_MSK 0x04000000
  #define OVFR_MSK 0x00008000
  #define OVFB_MSK 0x00000020
  #define SATG_MSK 0x03E00000
  #define SATR_MSK 0x00007C00
  #define SATB_MSK 0x0000001F
#else
  #define OVFG_MSK 0x08000000
  #define OVFR_MSK 0x00010000
  #define OVFB_MSK 0x00000020
  #define SATG_MSK 0x07E00000
  #define SATR_MSK 0x0000F800
  #define SATB_MSK 0x0000001F
#endif

#define BLND_MSK (SATR_MSK | SATG_MSK | SATB_MSK)
#define OVF_MSK  (OVFR_MSK | OVFG_MSK | OVFB_MSK)

/* A one in each channel. The hardware rounds: to add 8 of these before results
 * are divided by 16 does so to the nearest value. */
#define BLND_ONE ((SATR_MSK | SATG_MSK | SATB_MSK) & \
                  ~((SATR_MSK | SATG_MSK | SATB_MSK) << 1))

#define SPREAD_COLOR(c)  (((c) | ((c) << 16)) & BLND_MSK)

typedef struct {
  u16 attr0, attr1, attr2, attr3;
} t_oam;

typedef struct {
  u16 pad0[3];
  u16 dx;
  u16 pad1[3];
  u16 dmx;
  u16 pad2[3];
  u16 dy;
  u16 pad3[3];
  u16 dmy;
} t_affp;

typedef struct {
  s32 obj_x, obj_y;
  s32 obj_w, obj_h;
  s32 row;             /* The line of the object to draw, before any flip */
  u32 attr1, attr2;
  u32 px_comb;
  bool is_double;
} t_sprite;

/* A palette, or a sub-palette of it, which has 16 colors. As an array in a
 * struct its address is worked out once, not again for each pixel. */
typedef struct {
  u16 color[256];
} t_palette;

#define SUB_PALETTE(pal, offset) \
  ((const t_palette*)&(pal)->color[offset])
#define FULL_PALETTE  ((const t_palette*)palette_ram_converted)

/* The place in the map and the tiles where a line starts */
typedef struct {
  const u16 *map_ptr;        /* The first tile */
  const u16 *second_ptr;     /* The tile after the block's right border */
  const u8 *tile_base;       /* Tile data, at the row within the tile */
  s32 vflip_off;             /* From a row to its vertical mirror */
  u32 tile_limit;            /* The first tile that is past background VRAM */
  u32 hoffset;               /* Horizontal offset within the block */
} t_textpos;

/* What objects need to know of the registers */
typedef struct {
  u32 px_comb;         /* Bits for the index of all of them */
  u32 semitran;        /* and for semi-transparent ones */
  u32 mosv;            /* Lines since the last vertical mosaic step */
} t_objstate;

/* The area of an object, clipped to the lines of the screen */
typedef struct {
  s16 left, right;
  u8 top, bottom;
} t_objbox;

typedef void (*bitmap_render_function)(
  u32 start, u32 end, void *scanline, const t_palette *pal);
typedef void (*tile_render_function)(
  u32 layer, u32 start, u32 end, void *scanline, const t_palette *pal);
typedef void (*affine_render_function)(
  u32 layer, u32 x, u32 end, const u8 *map_base, u32 map_size,
  const u8 *tile_base, void *scanline, const t_palette *pal);
typedef void (*layers_render_function)(
  u32 start, u32 end, void *scanline, u32 enable_flags);

typedef struct
{
  layers_render_function fullcolor;
  layers_render_function indexed_u16;
  layers_render_function indexed_u32;
  layers_render_function stacked;
} layer_render_struct;

u16 *gba_screen_pixels = NULL;

s32 affine_reference_x[2];
s32 affine_reference_y[2];

static const u32 map_widths[] = { 256, 512, 256, 512 };

static const u8 obj_dim_table[3][4][2] = {
  { {8, 8}, {16, 16}, {32, 32}, {64, 64} },
  { {16, 8}, {32, 8}, {32, 16}, {64, 32} },
  { {8, 16}, {8, 32}, {16, 32}, {32, 64} }
};

static const u8 active_layers[] = {
  0x1F,   /* Mode 0, Tile BG0-3 and OBJ */
  0x17,   /* Mode 1, Tile BG0-2 and OBJ */
  0x1C,   /* Mode 2, Tile BG2-3 and OBJ */
  0x14,   /* Mode 3, BMP  BG2 and OBJ */
  0x14,   /* Mode 4, BMP  BG2 and OBJ */
  0x14,   /* Mode 5, BMP  BG2 and OBJ */
  0,      /* Unused */
  0
};

/* Objects of each line by priority (4 for the object window) */
static u8 obj_priority_list[5][160][128];
static u8 obj_priority_count[5][160];
/* The part of each line that the semi-transparent objects are in, if any */
static u8 obj_alpha_left[160], obj_alpha_right[160];

/* The objects of some lines are resolved into obj_line when the line is drawn:
 * those where an object overlaps a previous one with a worse priority, and
 * those with objects that have mosaic, if the mosaic register is set. */
static u8 obj_resolve[160];
static u8 obj_mosaic[160];
static u32 obj_line[RESOLVE_MARGIN + 240 + RESOLVE_MARGIN];
static bool obj_line_ready;
/* Where each priority can be in the line: a bit for every 8 pixels of the screen */
static u32 obj_line_blocks[4];

/* When a line is rendered from front to back, this has the pixels that are done
 * already. It has 4 bits for each, which is as much as they have in a tile, and 8
 * more pixels at both sides of the screen, that count as done. */
static u32 front_done[1 + 240 / 8 + 1];
static const u16 *front_line;

/* Active layers, back to front. Bit 2 is set for objects. */
static u32 layer_order[8];
static u32 layer_count;
static u32 layer_mask;   /* The layers in there: bits 0 to 3 BGs, bit 4 OBJ */

/* Brighten/darken work through a palette of 1024 colors, indexed by the
 * color index plus the 1st target bit: the lower half is the palette itself
 * and the upper half is the same palette with the effect applied. It is
 * rebuilt when the effect changes, and palette stores (PAL_UPDATED) refresh
 * just the 32 color groups they touch. */
static u16 palette_fade[1024];
static u32 palette_fade_key = ~0U;

static void render_scanline_conditional(
  u32 start, u32 end, u16 *scanline, u32 enable_flags);

/* Bits 9 and 10 of an index for a layer (4 for objects, 5 for the backdrop) */
SPECIALIZE u32 color_flags(u32 layer) {
  u32 bldcnt = read_ioreg(REG_BLDCNT);
  return (
    ((bldcnt >> layer) & 0x01) |            /* 1st target */
    ((bldcnt >> (layer + 7)) & 0x02)        /* 2nd target */
  ) << 9;
}

/* Sign extends the 28 bit reference points */
#define signext28(value)  (((s32)((value) << 4)) >> 4)

void video_reload_counters(void)
{
  /* This happens every Vblank */
  affine_reference_x[0] = signext28(read_ioreg32(REG_BG2X_L));
  affine_reference_y[0] = signext28(read_ioreg32(REG_BG2Y_L));
  affine_reference_x[1] = signext28(read_ioreg32(REG_BG3X_L));
  affine_reference_y[1] = signext28(read_ioreg32(REG_BG3Y_L));
}

/* Writes a background pixel.
 * pval is the pixel, 0 is transparent. attr has the bits to combine with it for
 * an index, and pal is the palette for a color, or with is8bpp not set the
 * sub-palette. backdrop is what the backdrop looks like in this mode: the base
 * layer, which is the first one to be drawn, draws it where it is transparent.
 * That is color 0 of the palette, so a full palette has it in place. */
SPECIALIZE void write_bg_pixel(
  const pixmode mode, const int isbase, const int is8bpp,
  void *dst, u32 x, u32 pval, u32 attr, const t_palette *pal, u32 backdrop)
{
  if (isbase) {
    u32 pix = (mode == FULLCOLOR) ? pal->color[pval] :
              (mode == STACK32)   ? STACK_PIXEL(attr | pval, backdrop) :
                                    (attr | pval);
    if (!pval && !(mode == FULLCOLOR && is8bpp))
      pix = backdrop;
    if (PIX_IS32(mode))
      PIX32(dst, x) = pix;
    else
      PIX16(dst, x) = pix;
  }
  else if (pval) {
    if (mode == FULLCOLOR)
      PIX16(dst, x) = pal->color[pval];
    else if (mode == INDEX16)
      PIX16(dst, x) = attr | pval;
    else if (mode == INDEX32)
      PIX32(dst, x) = attr | pval;
    else
      PIX32(dst, x) = STACK_PIXEL(attr | pval, PIX32(dst, x));
  }
}

/* Writes the same background pixel from x to end, for mosaic. What it looks
 * like is worked out once. */
SPECIALIZE void write_bg_run(
  const pixmode mode, const int isbase,
  void *dst, u32 x, u32 end, u32 pval, u32 attr, const t_palette *pal,
  u32 backdrop)
{
  const u32 pix = (mode == FULLCOLOR) ? pal->color[pval] : (attr | pval);

  if (!pval) {
    if (isbase)
      for (; x < end; x++) {
        if (PIX_IS32(mode))
          PIX32(dst, x) = backdrop;
        else
          PIX16(dst, x) = backdrop;
      }
    return;
  }
  for (; x < end; x++) {
    if (mode == STACK32)
      PIX32(dst, x) = STACK_PIXEL(pix, isbase ? backdrop : PIX32(dst, x));
    else if (PIX_IS32(mode))
      PIX32(dst, x) = pix;
    else
      PIX16(dst, x) = pix;
  }
}

/* Writes a pixel for FRONT, dst is where it is. */
SPECIALIZE void write_front_pixel(u16 *dst, u32 color)
{
  const u32 x = (u32)(dst - front_line) + 8;
  const u32 bits = 0xFU << ((x % 8) * 4);
  if (!(front_done[x / 8] & bits)) {
    front_done[x / 8] |= bits;
    *dst = color;
  }
}

/* Renders 8 pixels of 4 bits each for FRONT: all of them take part in one operation,
 * to find those that are seen. shift is where the first one is in done. If this is
 * the last layer, at the bottom, nothing has to know what it covers. */
SPECIALIZE void write_front_pixels(
  const int last, u16 *dst, u32 *done, u32 shift, u32 pixels, bool flip,
  const t_palette *pal)
{
  const u32 above = (done[0] >> shift) | ((done[1] << 1) << (31 - shift));
  u32 i;

  if (above == ~0U)
    return;
  if (flip) {
    pixels = ((pixels >> 4) & 0x0F0F0F0F) | ((pixels & 0x0F0F0F0F) << 4);
    pixels = ((pixels >> 8) & 0x00FF00FF) | ((pixels & 0x00FF00FF) << 8);
    pixels = (pixels >> 16) | (pixels << 16);
  }
  if (!last) {
    u32 opaque = pixels | (pixels >> 1);
    opaque = ((opaque | (opaque >> 2)) & 0x11111111) * 0xF;
    done[0] |= opaque << shift;
    done[1] |= (opaque >> 1) >> (31 - shift);
    if ((opaque & ~above) == ~0U) {
      for (i = 0; i < 8; i++)
        dst[i] = pal->color[(pixels >> (i*4)) & 0xF];
      return;
    }
  }
  /* Often only one side of it is seen. */
  pixels &= ~above;
  if (pixels & 0xFFFF)
    for (i = 0; i < 4; i++) {
      const u32 pval = (pixels >> (i*4)) & 0xF;
      if (pval)
        dst[i] = pal->color[pval];
    }
  if (pixels >> 16)
    for (i = 4; i < 8; i++) {
      const u32 pval = (pixels >> (i*4)) & 0xF;
      if (pval)
        dst[i] = pal->color[pval];
    }
}

/* The bits that FRONT has for 4 pixels of 8 bits. Mostly all or none are opaque. */
SPECIALIZE u32 opaque_bytes(u32 bytes)
{
  if (!bytes)
    return 0;
  if (!((bytes - 0x01010101) & ~bytes & 0x80808080))
    return 0xFFFF;
  return ((bytes & 0x000000FF) ? 0x000F : 0) |
         ((bytes & 0x0000FF00) ? 0x00F0 : 0) |
         ((bytes & 0x00FF0000) ? 0x0F00 : 0) |
         ((bytes & 0xFF000000) ? 0xF000 : 0);
}

/* The same for pixels of 8 bits */
SPECIALIZE void write_front_pixels8(
  const int last, u16 *dst, u32 *done, u32 shift, const u8 *tile_ptr, bool flip,
  const t_palette *pal)
{
  u32 left  = eswap32(((const u32*)tile_ptr)[0]);
  u32 right = eswap32(((const u32*)tile_ptr)[1]);
  u32 above, opaque, i;

  if (!(left | right))
    return;
  above = (done[0] >> shift) | ((done[1] << 1) << (31 - shift));
  if (above == ~0U)
    return;
  if (flip) {
    const u32 pixels = left;
    left  = (right >> 24) | ((right >> 8) & 0xFF00) |
            ((right & 0xFF00) << 8) | (right << 24);
    right = (pixels >> 24) | ((pixels >> 8) & 0xFF00) |
            ((pixels & 0xFF00) << 8) | (pixels << 24);
  }

  opaque = opaque_bytes(left) | (opaque_bytes(right) << 16);
  if (!last) {
    done[0] |= opaque << shift;
    done[1] |= (opaque >> 1) >> (31 - shift);
  }
  opaque &= ~above;
  if (opaque == ~0U) {
    for (i = 0; i < 4; i++)
      dst[i] = pal->color[(u8)(left >> (i*8))];
    for (i = 0; i < 4; i++)
      dst[i + 4] = pal->color[(u8)(right >> (i*8))];
    return;
  }
  if (opaque & 0xFFFF)
    for (i = 0; i < 4; i++)
      if (opaque & (1U << (i*4)))
        dst[i] = pal->color[(u8)(left >> (i*8))];
  if (opaque >> 16)
    for (i = 0; i < 4; i++)
      if (opaque & (0x10000U << (i*4)))
        dst[i + 4] = pal->color[(u8)(right >> (i*8))];
}

/* Same for an object. An object that covers another one replaces it.
 *
 * To resolve them, objects are written from the first to the last one. The one
 * with the best priority stays, but a transparent pixel gives its priority to
 * the pixel of the previous objects. */
SPECIALIZE void write_obj_pixel(const pixmode mode,
  void *dst, u32 x, u32 pval, u32 attr, const t_palette *pal)
{
  if (mode == RESOLVE) {
    const u32 current = PIX32(dst, x);
    const u32 prio = attr & RESOLVE_PRIO;
    if (current >= prio + 0x10000) {
      if (pval) {
        if (!(attr & RESOLVE_WINDOW))
          PIX32(dst, x) = attr | pval;
      }
      else if (current < RESOLVE_EMPTY)
        PIX32(dst, x) = (current & 0xFFF) |
          (attr & (RESOLVE_PRIO | RESOLVE_LAST | RESOLVE_MOSAIC));
      else
        PIX32(dst, x) = RESOLVE_EMPTY |
          (attr & (RESOLVE_LAST | RESOLVE_MOSAIC));
    }
  }
  else if (pval) {
    if (mode == FULLCOLOR)
      PIX16(dst, x) = pal->color[pval];
    else if (mode == INDEX16)
      PIX16(dst, x) = attr | pval;
    else if (mode == INDEX32)
      PIX32(dst, x) = attr | pval;
    else if (mode == FRONT)
      write_front_pixel(&PIX16(dst, x), pal->color[pval]);
    else if (mode == PIXCOPY)
      PIX16(dst, x) = PIX16(dst, x + GBA_SCREEN_PITCH);
    else {
      u32 below = PIX32(dst, x);
      below = (below & 0x100) ? (below & 0xFFFF0000) : (below << 16);
      PIX32(dst, x) = (attr | pval) + below;
    }
  }
}

SPECIALIZE void write_backdrop(
  const pixmode mode, void *dst, u32 x, u32 backdrop)
{
  if (PIX_IS32(mode))
    PIX32(dst, x) = backdrop;
  else
    PIX16(dst, x) = backdrop;
}

/* What the backdrop looks like in a mode */
#define BACKDROP(mode) \
  ((mode) == FULLCOLOR ? (u32)palette_ram_converted[0] : color_flags(5))

/* Fills a segment with the backdrop. */
SPECIALIZE void fill_backdrop(
  const pixmode mode, u32 start, u32 end, void *scanline)
{
  const u32 backdrop = BACKDROP(mode);

  for (; start < end; start++)
    write_backdrop(mode, scanline, start, backdrop);
}

/* Regular (non-affine) tiled backgrounds */

/* Renders pixels "start" to "end" (within 0..8) of a tile row. */
SPECIALIZE void render_tile_part(
  const pixmode mode, const int isbase, const int is8bpp,
  void *dst, u32 start, u32 end, u32 tile, const u8 *tile_base,
  s32 vflip_off, u32 px_comb, const t_palette *pal, u32 backdrop)
{
  const u8 *tile_ptr = &tile_base[(tile & 0x3FF) * TILE_SIZE(is8bpp)];
  u32 cnt = end - start;
  u32 i;

  /* On vertical flip, apply the mirror offset */
  if (tile & 0x800)
    tile_ptr += vflip_off;

  if (is8bpp) {
    /* On horizontal flip, select the bytes in reverse order */
    const u32 flip = (tile & 0x400) ? 7 : 0;
    for (i = 0; i < cnt; i++)
      write_bg_pixel(mode, isbase, is8bpp, dst, i, tile_ptr[(start + i) ^ flip],
                     px_comb, pal, backdrop);
  } else {
    /* Bits 12-15 have the sub-palette number */
    const u32 tilepal = (tile >> 12) << 4;
    u32 tilepix = eswap32(*(const u32*)tile_ptr);
    pal = SUB_PALETTE(pal, tilepal);
    if (tile & 0x400) {
      tilepix <<= start * 4;
      for (i = 0; i < cnt; i++, tilepix <<= 4)
        write_bg_pixel(mode, isbase, is8bpp, dst, i, tilepix >> 28,
                       px_comb | tilepal, pal, backdrop);
    } else {
      tilepix >>= start * 4;
      for (i = 0; i < cnt; i++, tilepix >>= 4)
        write_bg_pixel(mode, isbase, is8bpp, dst, i, tilepix & 0xF,
                       px_comb | tilepal, pal, backdrop);
    }
  }
}

/* Renders a full tile row. */
SPECIALIZE void render_tile(
  const pixmode mode, const int isbase, const int is8bpp, const int hflip,
  void *dst, u32 tile, const u8 *tile_base,
  s32 vflip_off, u32 px_comb, const t_palette *pal, u32 backdrop)
{
  const u8 *tile_ptr = &tile_base[(tile & 0x3FF) * TILE_SIZE(is8bpp)];
  u32 i, j;

  if (tile & 0x800)
    tile_ptr += vflip_off;

  if (is8bpp) {
    for (j = 0; j < 8; j += 4) {
      u32 tilepix = eswap32(*(const u32*)&tile_ptr[hflip ? 4 - j : j]);
      if (tilepix) {
        for (i = 0; i < 4; i++)
          write_bg_pixel(mode, isbase, is8bpp, dst, j + i,
                         (u8)(tilepix >> (hflip ? 24 - i*8 : i*8)),
                         px_comb, pal, backdrop);
      }
      else if (isbase) {
        for (i = 0; i < 4; i++)
          write_backdrop(mode, dst, j + i, backdrop);
      }
    }
  } else {
    u32 tilepix = eswap32(*(const u32*)tile_ptr);
    if (tilepix) {  /* We can skip it all if the row is transparent */
      const u32 tilepal = (tile >> 12) << 4;
      const u32 attr = px_comb | tilepal;
      pal = SUB_PALETTE(pal, tilepal);
      for (i = 0; i < 8; i++)
        write_bg_pixel(mode, isbase, is8bpp, dst, i,
                       (tilepix >> (hflip ? 28 - i*4 : i*4)) & 0xF,
                       attr, pal, backdrop);
    }
    else if (isbase) {
      for (i = 0; i < 8; i++)
        write_backdrop(mode, dst, i, backdrop);
    }
  }
}

SPECIALIZE void locate_text_line(const int is8bpp,
  t_textpos *pos, u32 layer, u32 start, u32 vcount)
{
  u32 bg_control = read_ioreg(REG_BGxCNT(layer));
  u32 map_size = (bg_control >> 14) & 0x03;
  u32 hoffset = (start + read_ioreg(REG_BGxHOFS(layer))) % 512;
  u32 voffset = (vcount + read_ioreg(REG_BGxVOFS(layer))) % 512;
  u32 row_offset = (voffset % 8) * TILE_WIDTH(is8bpp);

  /* Background map data is in vram, at an offset specified in 2K blocks.
   * (each map data block is 32x32 tiles, at 16bpp, so 2KB) */
  const u16 *map_base =
    (const u16*)&vram[((bg_control >> 8) & 0x1F) * 2048];

  /* Skip the top one/two block(s) if using the bottom half */
  if ((map_size & 0x02) && (voffset >= 256))
    map_base += (map_widths[map_size] / 8) * 32;

  /* Skip the top tiles within the block */
  map_base += ((voffset % 256) / 8) * 32;

  /* We might need to render from two blocks, store a second pointer. */
  pos->second_ptr = map_base;
  if (map_size & 0x01) {    /* If background is 512 pixels wide */
    if (hoffset >= 256)
      map_base += 32 * 32;          /* Right block, might wrap to the left */
    else
      pos->second_ptr += 32 * 32;   /* Left block, might reach the right one */
  }
  hoffset %= 256;

  /* Skip the left tiles within the block */
  pos->map_ptr = map_base + hoffset / 8;
  pos->hoffset = hoffset;

  /* The tile base is selected via bgcnt (16KiB chunks) */
  pos->tile_base = &vram[((bg_control >> 2) & 0x03) * 16*1024 + row_offset];
  pos->tile_limit =
    (0x10000 - ((bg_control >> 2) & 0x03) * 16*1024) / TILE_SIZE(is8bpp);
  pos->vflip_off = TILE_SIZE(is8bpp) - TILE_WIDTH(is8bpp) - 2 * row_offset;
}

SPECIALIZE void render_text_fast(
  const pixmode mode, const int isbase, const int is8bpp,
  u32 layer, u32 start, u32 end, void *scanline, const t_palette *pal)
{
  void *dst = PIX_AT(mode, scanline, start);
  const u32 px_comb = (mode == FULLCOLOR) ? 0 : color_flags(layer);
  const u32 backdrop = isbase ? BACKDROP(mode) : 0;
  u32 cnt = end - start;
  u32 tile_hoff, pixel_run, tiles;
  t_textpos pos;

  locate_text_line(is8bpp, &pos, layer, start, read_ioreg(REG_VCOUNT));

  /* Number of pixels available until the end of the map block */
  pixel_run = 256 - pos.hoffset;

  tile_hoff = pos.hoffset % 8;
  if (tile_hoff) {
    /* First partial tile, only right side is visible. */
    u32 todraw = MIN(cnt, 8 - tile_hoff);
    render_tile_part(mode, isbase, is8bpp, dst, tile_hoff, tile_hoff + todraw,
                     eswap16(*pos.map_ptr), pos.tile_base, pos.vflip_off,
                     px_comb, pal, backdrop);
    pos.map_ptr++;
    dst = PIX_AT(mode, dst, todraw);
    cnt -= todraw;
    pixel_run -= todraw;
  }

  /* Now render full tiles, from one or two map blocks */
  tiles = MIN(cnt, pixel_run) / 8;
  cnt -= tiles * 8;
  pixel_run -= tiles * 8;

  for (;;) {
    const u16 *map_end = pos.map_ptr + tiles;
    while (pos.map_ptr != map_end) {
      u32 tile = eswap16(*pos.map_ptr);
      pos.map_ptr++;
      if (tile & 0x400)   /* Tile horizontal flip */
        render_tile(mode, isbase, is8bpp, 1, dst, tile, pos.tile_base,
                    pos.vflip_off, px_comb, pal, backdrop);
      else
        render_tile(mode, isbase, is8bpp, 0, dst, tile, pos.tile_base,
                    pos.vflip_off, px_comb, pal, backdrop);
      dst = PIX_AT(mode, dst, 8);
    }

    /* Switch to the next map block if we ran out of tiles */
    if (!pixel_run) {
      pos.map_ptr = pos.second_ptr;
      pixel_run = 256;
    }
    if (cnt < 8)
      break;
    tiles = cnt / 8;
    cnt %= 8;
  }

  /* Finalize with the left side of a tile (from 0 up to "cnt"). */
  if (cnt)
    render_tile_part(mode, isbase, is8bpp, dst, 0, cnt, eswap16(*pos.map_ptr),
                     pos.tile_base, pos.vflip_off, px_comb, pal, backdrop);
}

/* Renders a full tile row of a background for FRONT. */
SPECIALIZE void render_front_tile(
  const int last, const int is8bpp, u16 *dst, u32 *done, u32 shift,
  u32 tile, const t_textpos *pos, const t_palette *pal)
{
  const u8 *tile_ptr = &pos->tile_base[(tile & 0x3FF) * TILE_SIZE(is8bpp)];
  const bool hflip = (tile & 0x400) != 0;

  if (tile & 0x800)
    tile_ptr += pos->vflip_off;
  if (is8bpp)
    write_front_pixels8(last, dst, done, shift, tile_ptr, hflip, pal);
  else {
    const u32 tilepix = eswap32(*(const u32*)tile_ptr);
    if (tilepix)
      write_front_pixels(last, dst, done, shift, tilepix, hflip,
                         SUB_PALETTE(pal, (tile >> 12) << 4));
  }
}

SPECIALIZE void render_text_front(
  const int last, const int is8bpp,
  u32 layer, u16 *scanline, const t_palette *pal)
{
  t_textpos pos;
  const u16 *map_ptr, *map_end;
  u32 *done;
  u32 shift, tiles;

  locate_text_line(is8bpp, &pos, layer, 0, read_ioreg(REG_VCOUNT));

  /* The first tile can start up to 7 pixels before the screen. */
  shift    = ((8 - pos.hoffset % 8) % 8) * 4;
  done     = &front_done[shift ? 0 : 1];
  tiles    = shift ? 31 : 30;
  scanline -= pos.hoffset % 8;
  map_ptr  = pos.map_ptr;
  map_end  = map_ptr + MIN(tiles, 32 - pos.hoffset / 8);
  tiles   -= map_end - map_ptr;

  for (;;) {
    for (; map_ptr != map_end; map_ptr++, done++, scanline += 8)
      render_front_tile(last, is8bpp, scanline, done, shift,
                        eswap16(*map_ptr), &pos, pal);
    if (!tiles)
      break;
    /* Continue from the next map block */
    map_ptr = pos.second_ptr;
    map_end = map_ptr + tiles;
    tiles   = 0;
  }
}

#define text_front_renderer(last, bpp8)                                        \
static void text_front_##last##bpp8(                                          \
  u32 layer, u16 *scanline, const t_palette *pal)                             \
{                                                                             \
  render_text_front(last, bpp8, layer, scanline, pal);                        \
}

text_front_renderer(0, 0)
text_front_renderer(0, 1)
text_front_renderer(1, 0)
text_front_renderer(1, 1)

/* By whether it is the last one, then by color depth */
static void (*const text_front_renderers[2][2])(
  u32 layer, u16 *scanline, const t_palette *pal) = {
  { text_front_00, text_front_01 }, { text_front_10, text_front_11 }
};

/* Looks up a pixel of a tile row. */
SPECIALIZE u32 tile_pixel(
  const int is8bpp, const u8 *tile_ptr, u32 x, bool hflip)
{
  x = hflip ? 7 - x % 8 : x % 8;
  if (is8bpp)
    return tile_ptr[x];
  return (tile_ptr[x >> 1] >> ((x & 1) * 4)) & 0xF;
}

/* Backgrounds only get to the first 64KB of VRAM, and what a tile would have
 * past that is transparent. Tells if the line has such a tile, with a mask of
 * bits 8 and 9 of the tile numbers of its map rows: it has to be the pixel by
 * pixel renderer that draws it then. Tile numbers go up to 1023, so with most
 * settings no tile gets that far. */
static bool text_line_overruns(u32 layer, u32 bg_control)
{
  const u32 tile_block = (bg_control >> 2) & 0x03;
  const u32 is8bpp = bg_control & 0x80;
  const u32 *row, *second_row;
  t_textpos pos;
  u32 mask, i, tiles = 0;

  if (is8bpp ? tile_block == 0 : tile_block != 3)
    return false;

  /* The rows are the same for both color depths */
  locate_text_line(0, &pos, layer, 0, read_ioreg(REG_VCOUNT));
  row = (const u32*)(pos.map_ptr - pos.hoffset / 8);
  second_row = (const u32*)pos.second_ptr;

  /* Two tiles at a time */
  if (is8bpp && tile_block == 1) {
    for (i = 0; i < 16; i++) {      /* From 768: both bits */
      u32 a = eswap32(row[i]);
      u32 b = eswap32(second_row[i]);
      tiles |= (a & (a << 1)) | (b & (b << 1));
    }
    mask = 0x02000200;
  } else {
    for (i = 0; i < 16; i++)
      tiles |= eswap32(row[i]) | eswap32(second_row[i]);
    /* From 256: any of the bits. From 512: the upper one */
    mask = (is8bpp && tile_block == 3) ? 0x03000300 : 0x02000200;
  }
  return (tiles & mask) != 0;
}

/* A slow version of render_text_fast that allows for mosaic effects, and for
 * tiles that are past background VRAM */
SPECIALIZE void render_text_mosaic(
  const pixmode mode, const int isbase, const int is8bpp,
  u32 layer, u32 start, u32 end, void *scanline, const t_palette *pal)
{
  const u32 mosaic =
    (read_ioreg(REG_BGxCNT(layer)) & 0x40) ? read_ioreg(REG_MOSAIC) : 0;
  const u32 mosh = (mosaic & 0xF) + 1;
  const u32 mosv = ((mosaic >> 4) & 0xF) + 1;
  const u32 px_comb = (mode == FULLCOLOR) ? 0 : color_flags(layer);
  const u32 backdrop = isbase ? BACKDROP(mode) : 0;
  const u32 vcount = read_ioreg(REG_VCOUNT);
  const u16 *map_row;
  t_textpos pos;
  u32 x = start - start % mosh;     /* Steps count from the screen's border */

  locate_text_line(is8bpp, &pos, layer, x, vcount - vcount % mosv);
  map_row = pos.map_ptr - pos.hoffset / 8;

  /* Look up a pixel, and its palette, for every "mosh" of them. */
  while (x < end) {
    const u32 tile = eswap16(map_row[pos.hoffset / 8]);
    const u32 tilepal = is8bpp ? 0 : (tile >> 12) << 4;
    const t_palette *subpal = SUB_PALETTE(pal, tilepal);
    const u32 stop = MIN(x + mosh, end);
    u32 pval = 0;

    if ((tile & 0x3FF) < pos.tile_limit) {
      const u8 *tile_ptr = &pos.tile_base[(tile & 0x3FF) * TILE_SIZE(is8bpp)];
      if (tile & 0x800)
        tile_ptr += pos.vflip_off;
      pval = tile_pixel(is8bpp, tile_ptr, pos.hoffset, (tile & 0x400) != 0);
    }

    write_bg_run(mode, isbase, scanline, start, stop, pval,
                 px_comb | tilepal, subpal, backdrop);
    start = stop;

    /* Continue from the next map block after the last tile */
    x += mosh;
    pos.hoffset += mosh;
    if (pos.hoffset >= 256) {
      pos.hoffset -= 256;
      map_row = pos.second_ptr;
    }
  }
}

/* Affine backgrounds. Coordinates have 8 fractional bits. */

/* Whether a segment is completely within a background. If both ends of it are,
 * then all that is between them is. */
static bool affine_within(s32 source_x, s32 source_y, s32 dx, s32 dy,
  u32 width, u32 height, u32 x, u32 end)
{
  const s32 last = (s32)end - 1;
  return (u32)(source_x + (s32)x * dx) < (width << 8) &&
         (u32)(source_y + (s32)x * dy) < (height << 8) &&
         (u32)(source_x + last * dx) < (width << 8) &&
         (u32)(source_y + last * dy) < (height << 8);
}

/* Clips a segment to the part that is within a size, in one direction. */
static void clip_affine_axis(s32 source, s32 step, s32 size, s32 *x, s32 *end)
{
  s32 first = 0, stop = 240;

  if (step > 0) {
    if (source < 0)
      first = (step - 1 - source) / step;
    stop = (source < size) ? (size - 1 - source) / step + 1 : 0;
  }
  else if (step < 0) {
    if (source >= size)
      first = (source - size) / -step + 1;
    stop = (source >= 0) ? source / -step + 1 : 0;
  }
  else if (source < 0 || source >= size)
    stop = 0;

  *x   = MAX(*x, first);
  *end = MIN(*end, stop);
}

/* Clips a segment to the part that is within a background, which has no gaps: so
 * none of its pixels has to be checked. source_x and source_y are for the first
 * pixel of the screen. */
static void clip_affine(s32 source_x, s32 source_y, s32 dx, s32 dy,
  u32 width, u32 height, u32 *x, u32 *end)
{
  s32 first = *x, stop = *end;

  if (affine_within(source_x, source_y, dx, dy, width, height, *x, *end))
    return;
  clip_affine_axis(source_x, dx, width << 8, &first, &stop);
  clip_affine_axis(source_y, dy, height << 8, &first, &stop);
  *x   = MIN((u32)first, *end);
  *end = MAX(stop, (s32)*x);
}

/* Affine tiled backgrounds */

/* Affine background rendering logic, from x to end.
 * wrap extends the background infinitely, otherwise transparent/backdrop fill
 * rotate indicates if there's any rotation (optimized version for no-rotation)
 * (vertical mosaic is adjusted via affine ref) */
SPECIALIZE void render_affine_line(
  const pixmode mode, const int isbase, const int wrap, const int rotate,
  u32 layer, u32 x, u32 end, const u8 *map_base, u32 map_size,
  const u8 *tile_base, void *scanline, const t_palette *pal)
{
  const u32 px_comb = (mode == FULLCOLOR) ? 0 : color_flags(layer);
  const u32 backdrop = isbase ? BACKDROP(mode) : 0;

  const s32 dx = (s16)read_ioreg(REG_BGxPA(layer));
  const s32 dy = (s16)read_ioreg(REG_BGxPC(layer));

  u32 source_x, source_y;

  /* Maps are squared, four sizes available (128x128 to 1024x1024). The pitch
   * is the log2 of the tiles per row (from 16 to 128) */
  const u32 map_dim = 128 << map_size;
  const u32 map_pitch = map_size + 4;

  if (!wrap) {
    /* What is outside of the background only matters for the base layer. */
    u32 first = x, stop = end;
    clip_affine(affine_reference_x[layer - 2], affine_reference_y[layer - 2],
                dx, dy, map_dim, map_dim, &first, &stop);
    if (isbase) {
      fill_backdrop(mode, x, first, scanline);
      fill_backdrop(mode, stop, end, scanline);
    }
    x   = first;
    end = stop;
    if (x >= end)
      return;
  }
  source_x = affine_reference_x[layer - 2] + (x * dx);
  source_y = affine_reference_y[layer - 2] + (x * dy);

  /* Without rotation the row in the map and in its tiles is always the same */
  if (!rotate) {
    const u32 pix_y = (source_y >> 8) & (map_dim - 1);
    map_base  += (pix_y / 8) << map_pitch;
    tile_base += (pix_y % 8) * 8;
  }

  for (; x < end; x++) {
    u32 pix_x = source_x >> 8;
    u32 pix_y = source_y >> 8;
    u32 pval;

    if (wrap) {
      pix_x &= map_dim - 1;
      pix_y &= map_dim - 1;
    }

    /* Find the 8x8 tile in the map, then the 8 bit color within the tile */
    if (rotate) {
      u32 tile = map_base[(pix_x / 8) + ((pix_y / 8) << map_pitch)];
      pval = tile_base[(tile << 6) | ((pix_y % 8) << 3) | (pix_x % 8)];
    }
    else
      pval = tile_base[map_base[pix_x / 8] * 64 + (pix_x % 8)];

    write_bg_pixel(mode, isbase, 1, scanline, x, pval, px_comb, pal, backdrop);

    source_x += dx;
    if (rotate)
      source_y += dy;
  }
}

/* The same with horizontal mosaic. The first pixel of each step is seen in all
 * of it, also when that is outside of the background. */
SPECIALIZE void render_affine_mosaic(
  const pixmode mode, const int isbase,
  u32 layer, u32 start, u32 end, const u8 *map_base, u32 map_size,
  const u8 *tile_base, void *scanline, const t_palette *pal)
{
  const u32 px_comb = (mode == FULLCOLOR) ? 0 : color_flags(layer);
  const u32 backdrop = isbase ? BACKDROP(mode) : 0;
  const bool wrap = (read_ioreg(REG_BGxCNT(layer)) & 0x2000) != 0;
  const u32 map_dim = 128 << map_size;
  const u32 map_pitch = map_size + 4;
  const u32 mosh = (read_ioreg(REG_MOSAIC) & 0xF) + 1;
  const s32 dx = (s16)read_ioreg(REG_BGxPA(layer));
  const s32 dy = (s16)read_ioreg(REG_BGxPC(layer));
  u32 x = start - start % mosh;     /* Steps count from the screen's border */
  u32 source_x = affine_reference_x[layer - 2] + (x * dx);
  u32 source_y = affine_reference_y[layer - 2] + (x * dy);

  while (x < end) {
    const u32 stop = MIN(x + mosh, end);
    u32 pix_x = source_x >> 8;
    u32 pix_y = source_y >> 8;
    u32 pval = 0;

    if (wrap) {
      pix_x &= map_dim - 1;
      pix_y &= map_dim - 1;
    }
    if (pix_x < map_dim && pix_y < map_dim) {
      const u32 tile = map_base[(pix_x / 8) + ((pix_y / 8) << map_pitch)];
      pval = tile_base[(tile << 6) | ((pix_y % 8) << 3) | (pix_x % 8)];
    }

    write_bg_run(mode, isbase, scanline, start, stop, pval,
                 px_comb, pal, backdrop);
    start = stop;

    x += mosh;
    source_x += dx * mosh;
    source_y += dy * mosh;
  }
}

/* Renders affine backgrounds. These differ substantially from non-affine
 * ones. Tile maps are byte arrays (instead of 16 bit), limiting the map to
 * 256 different tiles (with no flip bits and just one single 256 color pal). */
static void render_affine(const affine_render_function *renderers,
  u32 layer, u32 start, u32 end, void *scanline, const t_palette *pal)
{
  u32 bg_control = read_ioreg(REG_BGxCNT(layer));
  bool has_mosaic = (bg_control & 0x40) && (read_ioreg(REG_MOSAIC) & 0xF);
  bool has_rotation = read_ioreg(REG_BGxPC(layer)) != 0;
  const u32 map_dim = 128 << ((bg_control >> 14) & 0x03);

  /* It can be set to wrap around, but not do that in this segment. */
  const bool wraps = (bg_control & 0x2000) && !has_mosaic &&
    !affine_within(affine_reference_x[layer - 2], affine_reference_y[layer - 2],
                   (s16)read_ioreg(REG_BGxPA(layer)),
                   (s16)read_ioreg(REG_BGxPC(layer)),
                   map_dim, map_dim, start, end);

  u32 fidx = has_mosaic ? 4 : (wraps ? 0x2 : 0) | (has_rotation ? 0x1 : 0);

  renderers[fidx](layer, start, end,
    &vram[((bg_control >> 8) & 0x1F) * 2048], (bg_control >> 14) & 0x03,
    &vram[((bg_control >> 2) & 0x03) * 16*1024], scanline, pal);
}

/* The renderers of tiled layers, for each mode as base layer and on top */
#define affine_renderer(mode, base, wrap, rotate)                             \
static void affine_##mode##_##base##wrap##rotate(                             \
  u32 layer, u32 x, u32 end, const u8 *map_base, u32 map_size,                \
  const u8 *tile_base, void *scanline, const t_palette *pal)                  \
{                                                                             \
  render_affine_line(mode, base, wrap, rotate, layer, x, end,                 \
                     map_base, map_size, tile_base, scanline, pal);           \
}

#define affine_mosaic_renderer(mode, base)                                    \
static void affine_mosaic_##mode##_##base(                                    \
  u32 layer, u32 x, u32 end, const u8 *map_base, u32 map_size,                \
  const u8 *tile_base, void *scanline, const t_palette *pal)                  \
{                                                                             \
  render_affine_mosaic(mode, base, layer, x, end,                             \
                       map_base, map_size, tile_base, scanline, pal);         \
}

#define text_renderer(name, mode, base, bpp8)                                 \
static void name##_##mode##_##base##bpp8(                                     \
  u32 layer, u32 start, u32 end, void *scanline, const t_palette *pal)        \
{                                                                             \
  render_##name(mode, base, bpp8, layer, start, end, scanline, pal);          \
}

#define tile_layer_renderers(mode, base)                                      \
affine_renderer(mode, base, 0, 0)                                             \
affine_renderer(mode, base, 0, 1)                                             \
affine_renderer(mode, base, 1, 0)                                             \
affine_renderer(mode, base, 1, 1)                                             \
affine_mosaic_renderer(mode, base)                                            \
static const affine_render_function affine_##mode##_##base[5] = {             \
  affine_##mode##_##base##00, affine_##mode##_##base##01,                     \
  affine_##mode##_##base##10, affine_##mode##_##base##11,                     \
  affine_mosaic_##mode##_##base                                               \
};                                                                            \
text_renderer(text_fast,   mode, base, 0)                                     \
text_renderer(text_fast,   mode, base, 1)                                     \
text_renderer(text_mosaic, mode, base, 0)                                     \
text_renderer(text_mosaic, mode, base, 1)                                     \
static const tile_render_function text_##mode##_##base[4] = {                 \
  text_fast_##mode##_##base##0,   text_fast_##mode##_##base##1,               \
  text_mosaic_##mode##_##base##0, text_mosaic_##mode##_##base##1              \
};

tile_layer_renderers(FULLCOLOR, 0)
tile_layer_renderers(FULLCOLOR, 1)
tile_layer_renderers(INDEX16, 0)
tile_layer_renderers(INDEX16, 1)
tile_layer_renderers(INDEX32, 0)
tile_layer_renderers(INDEX32, 1)
tile_layer_renderers(STACK32, 0)
tile_layer_renderers(STACK32, 1)

/* By mode, then on top or as base layer */
static const tile_render_function *const text_renderers[4][2] = {
  { text_FULLCOLOR_0, text_FULLCOLOR_1 },
  { text_INDEX16_0,   text_INDEX16_1 },
  { text_INDEX32_0,   text_INDEX32_1 },
  { text_STACK32_0,   text_STACK32_1 }
};
static const affine_render_function *const affine_renderers[4][2] = {
  { affine_FULLCOLOR_0, affine_FULLCOLOR_1 },
  { affine_INDEX16_0,   affine_INDEX16_1 },
  { affine_INDEX32_0,   affine_INDEX32_1 },
  { affine_STACK32_0,   affine_STACK32_1 }
};

/* Bitmap backgrounds */

/* Modes 3 and 5 have colors in the bitmap, not indices. For effects, their
 * pixels get an index that nothing else uses in those modes, as they have no
 * backgrounds with a palette, and the colors are left here. */
#define BITMAP_INDEX  1
static u16 bitmap_line[240];

/* Renders a bitmap honoring the pixel mode and any affine transformations.
 * There's optimized versions for bitmaps without scaling / rotation. Only mode
 * 4 has a palette, so there are no indices for the others. */
SPECIALIZE void render_bitmap(
  const pixmode mode, const int video_mode, const bm_rendmode rendmode,
  u32 start, u32 end, void *scanline, const t_palette *pal)
{
  const bool colors = (video_mode != 4 && mode != FULLCOLOR);

  /* Bitmap size (not screen!) */
  const u32 width  = (video_mode == 5) ? 160 : 240;
  const u32 height = (video_mode == 5) ? 128 : 160;

  const s32 dx = (s16)read_ioreg(REG_BG2PA);
  const s32 dy = (s16)read_ioreg(REG_BG2PC);
  u32 source_x = affine_reference_x[0] + (start * dx);
  u32 source_y = affine_reference_y[0] + (start * dy);

  /* Modes 4 and 5 feature double buffering. */
  const bool second_frame =
    (video_mode >= 4) && (read_ioreg(REG_DISPCNT) & 0x10);
  const u8 *bitmap = &vram[second_frame ? 0xA000 : 0x0000];
  const u32 px_attr = (mode == FULLCOLOR) ? 0 : color_flags(2);
  u32 cnt;

  /* The bitmap is out of the screen for this line. */
  if (rendmode != ROTATED && (source_y >> 8) >= height)
    return;

  if (rendmode == BLIT) {
    /* We just copy pixels: find where the first and last ones are. */
    if ((s32)source_x < 0) {
      u32 delta = (0 - source_x + 255) >> 8;
      if (start >= end || delta >= end - start)
        return;
      start += delta;
      source_x = 0;
    }
    source_x >>= 8;
    if (start >= end || source_x >= width)
      return;
    cnt = MIN(end - start, width - source_x);
  } else {
    /* Find the "inside" of the bitmap */
    clip_affine(affine_reference_x[0], affine_reference_y[0], dx, dy,
                width, height, &start, &end);
    if (start >= end)
      return;
    source_x = affine_reference_x[0] + (start * dx);
    source_y = affine_reference_y[0] + (start * dy);
    cnt = end - start;
  }

  scanline = PIX_AT(mode, scanline, start);
  if (rendmode != ROTATED)
    bitmap += (source_y >> 8) * width * (video_mode == 4 ? 1 : 2);
  if (rendmode == BLIT)
    bitmap += source_x * (video_mode == 4 ? 1 : 2);

  for (; cnt; cnt--) {
    u32 pixel = 0;

    if (rendmode != BLIT) {
      const u32 pixel_x = source_x >> 8;
      const u32 pixel_y = source_y >> 8;
      pixel = (rendmode == ROTATED ? pixel_y * width : 0) + pixel_x;
    }

    if (video_mode == 4)
      write_bg_pixel(mode, 0, 1, scanline, 0, bitmap[pixel], px_attr, pal, 0);
    else {
      const u32 val = eswap16(((const u16*)bitmap)[pixel]);
      if (colors) {
        bitmap_line[start++] = convert_palette(val);
        write_bg_pixel(mode, 0, 1, scanline, 0, BITMAP_INDEX, px_attr, pal, 0);
      }
      else
        PIX16(scanline, 0) = convert_palette(val);
    }
    scanline = PIX_AT(mode, scanline, 1);

    if (rendmode == BLIT)
      bitmap += (video_mode == 4) ? 1 : 2;
    else
      source_x += dx;
    if (rendmode == ROTATED)
      source_y += dy;
  }
}

/* The same with horizontal mosaic, for any transformation. The first pixel of
 * each step is seen in all of it, also when that is outside of the bitmap. */
SPECIALIZE void render_bitmap_mosaic(
  const pixmode mode, const int video_mode,
  u32 start, u32 end, void *scanline, const t_palette *pal)
{
  const u32 width  = (video_mode == 5) ? 160 : 240;
  const u32 height = (video_mode == 5) ? 128 : 160;
  const bool second_frame =
    (video_mode >= 4) && (read_ioreg(REG_DISPCNT) & 0x10);
  const u8 *bitmap = &vram[second_frame ? 0xA000 : 0x0000];
  const u32 px_attr = (mode == FULLCOLOR) ? 0 : color_flags(2);
  const u32 mosh = (read_ioreg(REG_MOSAIC) & 0xF) + 1;
  const s32 dx = (s16)read_ioreg(REG_BG2PA);
  const s32 dy = (s16)read_ioreg(REG_BG2PC);
  u32 x = start - start % mosh;     /* Steps count from the screen's border */
  u32 source_x = affine_reference_x[0] + (x * dx);
  u32 source_y = affine_reference_y[0] + (x * dy);

  while (x < end) {
    const u32 stop = MIN(x + mosh, end);

    if ((source_x >> 8) < width && (source_y >> 8) < height) {
      const u32 pixel = (source_y >> 8) * width + (source_x >> 8);
      if (video_mode == 4)
        write_bg_run(mode, 0, scanline, start, stop, bitmap[pixel],
                     px_attr, pal, 0);
      else {
        const u32 val = eswap16(((const u16*)bitmap)[pixel]);
        if (mode != FULLCOLOR)
          write_bg_run(mode, 0, scanline, start, stop, BITMAP_INDEX,
                       px_attr, pal, 0);
        for (; start < stop; start++)
          PIX16(mode == FULLCOLOR ? scanline : (void*)bitmap_line, start) =
            convert_palette(val);
      }
    }

    start = stop;
    x += mosh;
    source_x += dx * mosh;
    source_y += dy * mosh;
  }
}

#define bitmap_renderer(mode, video_mode, rendmode)                           \
static void bitmap_##mode##_##video_mode##_##rendmode(                        \
  u32 start, u32 end, void *scanline, const t_palette *pal)                   \
{                                                                             \
  render_bitmap(mode, video_mode, rendmode, start, end, scanline, pal);       \
}

#define bitmap_layer_renderers(mode, video_mode)                              \
bitmap_renderer(mode, video_mode, BLIT)                                       \
bitmap_renderer(mode, video_mode, SCALED)                                     \
bitmap_renderer(mode, video_mode, ROTATED)                                    \
static void bitmap_##mode##_##video_mode##_mosaic(                            \
  u32 start, u32 end, void *scanline, const t_palette *pal)                   \
{                                                                             \
  render_bitmap_mosaic(mode, video_mode, start, end, scanline, pal);          \
}                                                                             \
static const bitmap_render_function bitmap_##mode##_##video_mode[4] = {       \
  bitmap_##mode##_##video_mode##_BLIT,                                        \
  bitmap_##mode##_##video_mode##_SCALED,                                      \
  bitmap_##mode##_##video_mode##_ROTATED,                                     \
  bitmap_##mode##_##video_mode##_mosaic                                       \
};

bitmap_layer_renderers(FULLCOLOR, 3)
bitmap_layer_renderers(FULLCOLOR, 4)
bitmap_layer_renderers(FULLCOLOR, 5)
bitmap_layer_renderers(INDEX16, 4)
bitmap_layer_renderers(INDEX32, 4)
bitmap_layer_renderers(STACK32, 4)
bitmap_layer_renderers(STACK32, 3)
bitmap_layer_renderers(STACK32, 5)

/* Object/Sprite rendering logic */

/* Renders pixels "start" to "end" (within 0..8) of a tile row of a regular
 * (non-affine) object. tile_offset is where the row is in the object VRAM. */
SPECIALIZE void render_obj_tile_part(
  const pixmode mode, const int is8bpp, const int hflip,
  void *dst, u32 start, u32 end,
  u32 tile_offset, u32 attr, const t_palette *pal)
{
  /* Note that the last VRAM bank wrap around, hence the offset aliasing */
  const u8 *tile_ptr = &vram[0x10000 + (tile_offset & 0x7FFF)];
  u32 cnt = end - start;
  u32 i;

  if (is8bpp) {
    for (i = 0; i < cnt; i++)
      write_obj_pixel(mode, dst, i,
                      tile_ptr[hflip ? 7 - start - i : start + i], attr, pal);
  } else {
    u32 tilepix = eswap32(*(const u32*)tile_ptr);
    if (hflip) tilepix <<= start * 4;
    else       tilepix >>= start * 4;
    for (i = 0; i < cnt; i++) {
      write_obj_pixel(mode, dst, i,
                      hflip ? tilepix >> 28 : tilepix & 0xF, attr, pal);
      if (hflip) tilepix <<= 4;
      else       tilepix >>= 4;
    }
  }
}

/* Same as above but optimized for full tiles */
SPECIALIZE void render_obj_tile(
  const pixmode mode, const int is8bpp, const int hflip,
  void *dst, u32 tile_offset, u32 attr, const t_palette *pal)
{
  const u8 *tile_ptr = &vram[0x10000 + (tile_offset & 0x7FFF)];
  u32 i, j;

  if (is8bpp) {
    for (j = 0; j < 8; j += 4) {
      u32 tilepix = eswap32(*(const u32*)&tile_ptr[hflip ? 4 - j : j]);
      if (tilepix || mode == RESOLVE)
        for (i = 0; i < 4; i++)
          write_obj_pixel(mode, dst, j + i,
                          (u8)(tilepix >> (hflip ? 24 - i*8 : i*8)), attr, pal);
    }
  } else {
    u32 tilepix = eswap32(*(const u32*)tile_ptr);
    /* Can skip all pixels if the row is just transparent */
    if (tilepix || mode == RESOLVE)
      for (i = 0; i < 8; i++)
        write_obj_pixel(mode, dst, i,
                        (tilepix >> (hflip ? 28 - i*4 : i*4)) & 0xF, attr, pal);
  }
}

/* Renders a regular sprite (non-affine) row to screen.
 * delta_x is the object X coordinate referenced from the window start.
 * cnt is the maximum number of pixels to draw, honoring window, width, etc. */
SPECIALIZE void render_object(
  const pixmode mode, const int is8bpp, const int hflip,
  s32 delta_x, u32 cnt, void *dst,
  u32 tile_offset, u32 attr, const t_palette *pal)
{
  /* Number of bytes to advance (or rewind) on the tile map */
  const s32 tile_size_off = hflip ? -TILE_SIZE(is8bpp) : TILE_SIZE(is8bpp);
  s32 num_tiles;

  if (mode != RESOLVE && delta_x < 0) {
    /* Left part is outside of the screen/window. */
    u32 offx = -delta_x;  /* How many pixels did we skip from the object? */
    u32 tile_off = offx % 8;

    /* Skip the first object tiles (skips in the flip direction) */
    tile_offset += (offx / 8) * tile_size_off;

    /* Render a partial tile to the left */
    if (tile_off) {
      u32 maxpix = MIN(8 - tile_off, cnt);
      render_obj_tile_part(mode, is8bpp, hflip, dst,
        tile_off, tile_off + maxpix, tile_offset, attr, pal);

      tile_offset += tile_size_off;
      cnt -= maxpix;
      dst = PIX_AT(mode, dst, maxpix);
    }
  } else {
    /* Render object completely from the left. Skip the space before it */
    dst = PIX_AT(mode, dst, delta_x);
  }

  /* Render full tiles to the scan line. */
  for (num_tiles = cnt / 8; num_tiles; num_tiles--) {
    render_obj_tile(mode, is8bpp, hflip, dst, tile_offset, attr, pal);
    tile_offset += tile_size_off;
    dst = PIX_AT(mode, dst, 8);
  }

  /* Render any partial tile on the end */
  cnt = cnt % 8;
  if (mode != RESOLVE && cnt)
    render_obj_tile_part(mode, is8bpp, hflip, dst, 0, cnt,
                         tile_offset, attr, pal);
}

/* The same for FRONT, to all of the line. Tiles that are partly out of the screen
 * need nothing else, as that counts as done. */
SPECIALIZE void render_object_front(
  const int is8bpp, const int hflip, s32 x, u32 width, u16 *scanline,
  u32 tile_offset, const t_palette *pal)
{
  const s32 tile_size_off = hflip ? -TILE_SIZE(is8bpp) : TILE_SIZE(is8bpp);
  const s32 end = MIN(x + (s32)width, 240);
  const u32 shift = (x & 7) * 4;
  u32 *done;

  if (x < 0) {
    const s32 tiles = -x / 8;
    tile_offset += tiles * tile_size_off;
    x += tiles * 8;
  }
  done = &front_done[(x + 8) / 8];
  scanline += x;

  for (; x < end; x += 8, done++, scanline += 8, tile_offset += tile_size_off) {
    const u8 *tile_ptr = &vram[0x10000 + (tile_offset & 0x7FFF)];
    if (is8bpp)
      write_front_pixels8(0, scanline, done, shift, tile_ptr, hflip, pal);
    else {
      const u32 tilepix = eswap32(*(const u32*)tile_ptr);
      if (tilepix)
        write_front_pixels(0, scanline, done, shift, tilepix, hflip, pal);
    }
  }
}

/* Renders an affine sprite row to screen.
 * They support 4bpp and 8bpp modes. 1D and 2D tile mapping modes.
 * Their render area is limited to their size (and optionally double size) */
SPECIALIZE void render_affine_object(
  const pixmode mode, const int is8bpp, const int rotate,
  const t_sprite *obji, const t_affp *affp, u32 start, u32 end, void *scanline,
  u32 base_tile, u32 attr, const t_palette *pal)
{
  const s32 dx = (s16)eswap16(affp->dx);
  const s32 dy = (s16)eswap16(affp->dy);
  const s32 dmx = (s16)eswap16(affp->dmx);
  const s32 dmy = (s16)eswap16(affp->dmy);

  /* Object dimensions and boundaries */
  const u32 obj_dimw = obji->obj_w;
  const u32 obj_dimh = obji->obj_h;
  const s32 obj_width  = obji->is_double ? obji->obj_w * 2 : obji->obj_w;
  const s32 obj_height = obji->is_double ? obji->obj_h * 2 : obji->obj_h;
  s32 middle_x = obj_width / 2;

  const bool obj1dmap = (read_ioreg(REG_DISPCNT) & 0x40) != 0;
  const u32 tile_pitch =
    obj1dmap ? (obj_dimw / 8) * TILE_SIZE(is8bpp) : 1024;

  const s32 y_delta = obji->row - obj_height / 2;
  u32 source_x, source_y, x;

  if (obji->obj_x < (s32)start)
    middle_x -= (start - obji->obj_x);
  source_x = (obj_dimw << 7) + (y_delta * dmx) - (middle_x * dx);
  source_y = (obj_dimh << 7) + (y_delta * dmy) - (middle_x * dy);

  /* Early optimization if Y-coord is out completely for this line.
   * (if there's no rotation Y coord remains identical through the line). */
  if (!rotate && (source_y >> 8) >= obj_dimh)
    return;

  x   = MAX((s32)start, obji->obj_x);
  end = MIN((s32)end,   obji->obj_x + obj_width);

  /* Skip pixels outside of the sprite area, until we reach the "inside" */
  for (; x < end; x++) {
    if ((source_x >> 8) < obj_dimw && (!rotate || (source_y >> 8) < obj_dimh))
      break;
    source_x += dx;
    if (rotate)
      source_y += dy;
  }

  /* The same from the other side: what is inside has no gaps */
  if (x < end) {
    u32 last_x = source_x + (end - 1 - x) * dx;
    u32 last_y = source_y + (end - 1 - x) * dy;
    while ((last_x >> 8) >= obj_dimw || (rotate && (last_y >> 8) >= obj_dimh)) {
      last_x -= dx;
      last_y -= dy;
      end--;
    }
  }

  /* Draw sprite pixels by looking them up first. Lookup address is tricky! */
  for (; x < end; x++) {
    u32 pixel_x = source_x >> 8;
    u32 pixel_y = source_y >> 8;
    u32 row_offset, tile_offset, pval;

    row_offset =
      base_tile +                               /* Character base */
      (pixel_y / 8) * tile_pitch +              /* Skip vertical blocks */
      (pixel_y % 8) * TILE_WIDTH(is8bpp);       /* Skip rows in the tile */
    tile_offset = row_offset +
      (pixel_x / 8) * TILE_SIZE(is8bpp);        /* Skip horizontal blocks */

    if (is8bpp)
      pval = vram[0x10000 + ((tile_offset + pixel_x % 8) & 0x7FFF)];
    else {
      /* Read two pixels at 4bpp */
      pval = vram[0x10000 + ((tile_offset + (pixel_x % 8) / 2) & 0x7FFF)];
      pval = (pixel_x & 1) ? pval >> 4 : pval & 0xF;
    }

    write_obj_pixel(mode, scanline, x, pval, attr, pal);

    /* Move to the next pixel, update coords accordingly */
    source_x += dx;
    if (rotate)
      source_y += dy;
  }
}

/* Renders a single sprite on the current scanline.
 * This function calls the affine or regular renderer depending on the sprite.
 * Will calculate whether sprite has certain effects (flip, rotation ...) to
 * use an optimized renderer function. */
SPECIALIZE void render_sprite(
  const pixmode mode, const int is8bpp,
  const t_sprite *obji, bool is_affine,
  u32 start, u32 end, void *scanline, const t_palette *pal)
{
  const bool obj1dmap = (read_ioreg(REG_DISPCNT) & 0x40) != 0;
  const u32 msk = is8bpp && !obj1dmap ? 0x3FE : 0x3FF;
  const u32 base_tile = (obji->attr2 & msk) * 32;

  /* Objects use the higher palette part (in 4bpp mode a sub-palette of it) */
  const u32 palnum = 0x100 | (is8bpp ? 0 : (obji->attr2 >> 8) & 0xF0);
  const u32 attr = palnum | obji->px_comb;

  pal = SUB_PALETTE(pal, palnum);

  if (is_affine) {
    const t_affp *affp = &((const t_affp*)oam_ram)[(obji->attr1 >> 9) & 0x1F];

    if (mode == RESOLVE)
      render_affine_object(mode, is8bpp, 1, obji, affp,
        start, end, scanline, base_tile, attr, pal);
    else if (affp->dy == 0)     /* No rotation happening (just scale) */
      render_affine_object(mode, is8bpp, 0, obji, affp,
        start, end, scanline, base_tile, attr, pal);
    else                   /* Full rotation and scaling */
      render_affine_object(mode, is8bpp, 1, obji, affp,
        start, end, scanline, base_tile, attr, pal);
  } else {
    /* Non-affine objects can be flipped on both edges. */
    const bool hflip = (obji->attr1 & 0x1000) != 0;
    const bool vflip = (obji->attr1 & 0x2000) != 0;
    const u32 obj_pitch =
      obj1dmap ? (obji->obj_w / 8) * TILE_SIZE(is8bpp) : 1024;

    /* Calulate the vertical offset (row) to be displayed. */
    u32 voffset = obji->row;
    u32 tile_offset, max_draw;
    s32 delta_x;

    if (vflip)
      voffset = obji->obj_h - 1 - voffset;

    /* Calculate the offset of the tile. */
    tile_offset =
      base_tile +                               /* Char offset */
      (voffset / 8) * obj_pitch +               /* Select tile row offset */
      (voffset % 8) * TILE_WIDTH(is8bpp);       /* Skip tile rows */
    if (hflip)
      tile_offset += (obji->obj_w / 8 - 1) * TILE_SIZE(is8bpp);

    if (mode == RESOLVE) {
      if (is8bpp)
        render_object(mode, 1, hflip, obji->obj_x, obji->obj_w,
                      scanline, tile_offset, attr, pal);
      else
        render_object(mode, 0, hflip, obji->obj_x, obji->obj_w,
                      scanline, tile_offset, attr, pal);
      return;
    }

    if (mode == FRONT) {
      if (hflip)
        render_object_front(is8bpp, 1, obji->obj_x, obji->obj_w,
                            (u16*)scanline, tile_offset, pal);
      else
        render_object_front(is8bpp, 0, obji->obj_x, obji->obj_w,
                            (u16*)scanline, tile_offset, pal);
      return;
    }

    /* Make everything relative to start */
    delta_x = obji->obj_x - start;
    if (delta_x >= 0)
      max_draw = MIN(end - obji->obj_x, (u32)obji->obj_w);
    else
      max_draw = MIN(end - start, (u32)(obji->obj_w + delta_x));

    scanline = PIX_AT(mode, scanline, start);
    if (hflip)
      render_object(mode, is8bpp, 1, delta_x, max_draw, scanline,
                    tile_offset, attr, pal);
    else
      render_object(mode, is8bpp, 0, delta_x, max_draw, scanline,
                    tile_offset, attr, pal);
  }
}

SPECIALIZE void read_obj_state(const pixmode mode, t_objstate *state)
{
  state->px_comb =
    (mode == FULLCOLOR || mode == PIXCOPY || mode == FRONT) ? 0 : color_flags(4);
  /* Semi-transparent objects have an extra bit, to always blend. If the effect
   * is blending they are a 1st target too, so that one bit tells it for all. */
  state->semitran =
    ((read_ioreg(REG_BLDCNT) >> 6) & 0x03) == COL_EFFECT_BLEND ? 0xA00 : 0x800;
  if (mode == RESOLVE)
    state->mosv =
      read_ioreg(REG_VCOUNT) % ((read_ioreg(REG_MOSAIC) >> 12) + 1);
}

/* Renders an object, which order_obj has put in the list for this line.
 *
 * In PIXCOPY mode the area outside of the object window is there already. For
 * each object, the area with what is inside is rendered on the next scanline,
 * and its pixels copy (merge) from there. */
SPECIALIZE void render_obj(
  const pixmode mode, u32 obj_num, const t_objstate *state,
  u32 start, u32 end, void *scanline, const t_palette *pal)
{
  const t_oam *oamentry = &((const t_oam*)oam_ram)[obj_num];
  const u32 attr0 = eswap16(oamentry->attr0);
  const u32 attr1 = eswap16(oamentry->attr1);
  const u32 obj_mode = (attr0 >> 10) & 0x3;
  const u8 *obj_dim = obj_dim_table[attr0 >> 14][attr1 >> 14];
  const bool is_affine = (attr0 & 0x100) != 0;
  t_sprite obji;
  s32 obj_maxw;

  obji.obj_x = ((s32)(attr1 << 23)) >> 23;
  if (mode == RESOLVE)
    obji.obj_x += RESOLVE_MARGIN;
  obji.obj_w = obj_dim[0];
  obji.is_double = (attr0 & 0x200) != 0;
  obj_maxw = obji.is_double ? obji.obj_w * 2 : obji.obj_w;

  /* The object could be out of the window, check and skip. */
  if (obji.obj_x >= (s32)end || obji.obj_x + obj_maxw <= (s32)start)
    return;

  obji.obj_y = attr0 & 0xFF;
  if (obji.obj_y > 160)
    obji.obj_y -= 256;
  obji.obj_h = obj_dim[1];
  obji.row = read_ioreg(REG_VCOUNT) - obji.obj_y;
  obji.attr1 = attr1;
  obji.attr2 = eswap16(oamentry->attr2);
  obji.px_comb = state->px_comb;

  if (mode != FULLCOLOR && mode != PIXCOPY && obj_mode == OBJ_MOD_SEMITRAN)
    obji.px_comb |= state->semitran;

  if (mode == RESOLVE) {
    const u32 prio = (obji.attr2 >> 10) & 0x03;
    /* With mosaic, a pixel can stay for the rest of a step. */
    const s32 left  = obji.obj_x - RESOLVE_MARGIN;
    const s32 right = left + obj_maxw + ((attr0 & 0x1000) ? 15 : 0);
    obj_line_blocks[prio] |= (2U << (MIN(right - 1, 239) / 8)) -
                             (1U << (MAX(left, 0) / 8));
    obji.px_comb |= (prio << 16) | (prio << 12);
    if (obj_mode == OBJ_MOD_WINDOW)
      obji.px_comb |= RESOLVE_WINDOW;
    else if (attr0 & 0x1000) {
      /* The lines of a step are the first one, or the object's first one if
       * that is within the step. */
      obji.px_comb |= RESOLVE_MOSAIC;
      obji.row = MAX(obji.row - (s32)state->mosv, 0);
    }
  }

  if (mode == PIXCOPY)
    render_scanline_conditional(
      MAX((s32)start, obji.obj_x), MIN((s32)end, obji.obj_x + obj_maxw),
      &PIX16(scanline, GBA_SCREEN_PITCH), read_ioreg(REG_WINOUT) >> 8);

  if (mode == RESOLVE)
    render_sprite(mode, (attr0 & 0x2000) != 0, &obji, is_affine,
                  start, end, scanline, pal);
  else if (attr0 & 0x2000)
    render_sprite(mode, 1, &obji, is_affine, start, end, scanline, pal);
  else
    render_sprite(mode, 0, &obji, is_affine, start, end, scanline, pal);
}

/* Renders the objects of a line that have a given priority (back to front, other
 * than for FRONT). */
SPECIALIZE void render_objs(
  const pixmode mode,
  u32 priority, u32 start, u32 end, void *scanline, const t_palette *pal)
{
  const u32 vcount = read_ioreg(REG_VCOUNT);
  const u8 *objlist = obj_priority_list[priority][vcount];
  s32 objn = obj_priority_count[priority][vcount];
  t_objstate state;

  read_obj_state(mode, &state);
  if (mode == FRONT) {
    s32 i;
    for (i = 0; i < objn; i++)
      render_obj(mode, objlist[i], &state, start, end, scanline, pal);
    return;
  }
  while (--objn >= 0)
    render_obj(mode, objlist[objn], &state, start, end, scanline, pal);
}

/* Applies horizontal mosaic to the resolved line: a pixel stays until the next
 * step, unless it or the one that is there does not have mosaic, or that one
 * has a better priority. */
static void mosaic_objs(u32 mosh)
{
  /* There are no objects out of this part, so nothing changes there. Steps count
   * from the screen's border. */
  u32 blocks = obj_line_blocks[0] | obj_line_blocks[1] |
               obj_line_blocks[2] | obj_line_blocks[3];
  u32 x = 0, end;

  for (; blocks && !(blocks & 1); blocks >>= 1)
    x += 8;
  for (end = x; blocks; blocks >>= 1)
    end += 8;
  x -= x % mosh;

  while (x < end) {
    const u32 stop = MIN(x + mosh, 240);
    u32 held = obj_line[RESOLVE_MARGIN + x];
    while (++x < stop) {
      const u32 pix = obj_line[RESOLVE_MARGIN + x];
      if (!(pix & held & RESOLVE_MOSAIC) ||
          (pix & RESOLVE_LAST) < (held & RESOLVE_LAST))
        held = pix;
      else
        obj_line[RESOLVE_MARGIN + x] = held;
    }
  }
}

/* Works out which object is seen in each pixel of the line, and with which
 * priority, from the objects of all priorities and those of the window. */
static void resolve_objs(void)
{
  const u32 vcount = read_ioreg(REG_VCOUNT);
  u32 next[5];
  t_objstate state;
  u32 i;

  /* What is in the margins is not seen, so that does not matter. */
  for (i = 0; i < 240; i++)
    obj_line[RESOLVE_MARGIN + i] = RESOLVE_EMPTY;
  for (i = 0; i < 5; i++)
    next[i] = 0;
  for (i = 0; i < 4; i++)
    obj_line_blocks[i] = 0;

  read_obj_state(RESOLVE, &state);
  for (;;) {
    /* The first object that is left in any of the lists */
    u32 obj_num = 128, list = 0;
    for (i = 0; i < 5; i++) {
      if (next[i] < obj_priority_count[i][vcount] &&
          obj_priority_list[i][vcount][next[i]] < obj_num) {
        obj_num = obj_priority_list[i][vcount][next[i]];
        list = i;
      }
    }
    if (obj_num == 128)
      break;
    next[list]++;
    render_obj(RESOLVE, obj_num, &state, RESOLVE_MARGIN, RESOLVE_MARGIN + 240,
               obj_line, FULL_PALETTE);
  }
  if (obj_mosaic[vcount] && (read_ioreg(REG_MOSAIC) & 0x0F00))
    mosaic_objs(((read_ioreg(REG_MOSAIC) >> 8) & 0xF) + 1);
  obj_line_ready = true;
}

/* Renders the pixels of the resolved objects that have a given priority. */
SPECIALIZE void render_resolved_objs(const pixmode mode,
  u32 priority, u32 start, u32 end, void *scanline, const t_palette *pal)
{
  u32 blocks = obj_line_blocks[priority];
  u32 left = 0;

  if (mode == FRONT) {
    /* The pixels of a block are in one place of front_done. */
    u32 *done = &front_done[1];
    for (; blocks; blocks >>= 1, done++, left += 8) {
      const u32 above = *done;
      u32 bits, x;
      if (!(blocks & 1) || above == ~0U)
        continue;
      for (x = left, bits = 0xF; x < left + 8; x++, bits <<= 4) {
        const u32 pix = obj_line[RESOLVE_MARGIN + x];
        if ((pix >> 16) == priority && !(above & bits)) {
          *done |= bits;
          PIX16(scanline, x) = pal->color[pix & 0x1FF];
        }
      }
    }
    return;
  }

  while (blocks) {
    u32 right, x, last;
    for (; !(blocks & 0xF); blocks >>= 4)
      left += 32;
    for (; !(blocks & 1); blocks >>= 1)
      left += 8;
    for (right = left; blocks & 1; blocks >>= 1)
      right += 8;
    last = MIN(right, end);
    for (x = MAX(left, start); x < last; x++) {
      const u32 pix = obj_line[RESOLVE_MARGIN + x];
      if ((pix >> 16) == priority)
        write_obj_pixel(mode, scanline, x, pix & 0x1FF, pix & 0xE00, pal);
    }
    left = right;
  }
}

#define objs_renderer(mode)                                                   \
static void objs_##mode(                                                      \
  u32 priority, u32 start, u32 end, void *scanline, const t_palette *pal)     \
{                                                                             \
  render_objs(mode, priority, start, end, scanline, pal);                     \
}

#define resolved_objs_renderer(mode)                                          \
static void resolved_objs_##mode(                                             \
  u32 priority, u32 start, u32 end, void *scanline, const t_palette *pal)     \
{                                                                             \
  render_resolved_objs(mode, priority, start, end, scanline, pal);            \
}

objs_renderer(FULLCOLOR)
objs_renderer(INDEX16)
objs_renderer(INDEX32)
objs_renderer(STACK32)
objs_renderer(FRONT)
objs_renderer(PIXCOPY)

resolved_objs_renderer(FULLCOLOR)
resolved_objs_renderer(INDEX16)
resolved_objs_renderer(INDEX32)
resolved_objs_renderer(STACK32)
resolved_objs_renderer(FRONT)

/* Regular ones, then those for lines that have to be resolved */
static const tile_render_function objs_renderers[2][5] = {
  { objs_FULLCOLOR, objs_INDEX16, objs_INDEX32, objs_STACK32, objs_FRONT },
  { resolved_objs_FULLCOLOR, resolved_objs_INDEX16,
    resolved_objs_INDEX32, resolved_objs_STACK32, resolved_objs_FRONT }
};

/* Renders the objects of a line that have a given priority, or show with it. */
static void render_objs_layer(
  pixmode mode, u32 priority, u32 start, u32 end, void *scanline)
{
  const u32 vcount = read_ioreg(REG_VCOUNT);
  /* Some games enable mosaic but set it to size 0 (1), so ignore. */
  const bool resolve = obj_resolve[vcount] ||
    (obj_mosaic[vcount] && (read_ioreg(REG_MOSAIC) & 0xFF00));
  if (resolve && !obj_line_ready)
    resolve_objs();
  objs_renderers[resolve ? 1 : 0][mode](
    priority, start, end, scanline, FULL_PALETTE);
}

/* Goes through the object list in the OAM (from #0 to #127) and adds objects
 * into a sorted list by priority for the current row.
 * Invisible objects are discarded. ST-objects are flagged. Cycle counting is
 * performed to discard excessive objects (to match HW capabilities). */
static void order_obj(u32 video_mode)
{
  const t_oam *oam_ptr = (const t_oam*)oam_ram;
  const u32 hblank_free = read_ioreg(REG_DISPCNT) & 0x20;
  const u32 max_rend_cycles = !sprite_limit ? REND_CYC_MAX :
                              hblank_free   ? REND_CYC_REDUCED :
                                              REND_CYC_SCANLINE;
  u16 rend_cycles[160];
  t_objbox boxes[3][128];       /* By priority, from 1 on */
  u32 box_count[3];
  u32 obj_num;

  box_count[0] = box_count[1] = box_count[2] = 0;
  memset(obj_resolve, 0, sizeof(obj_resolve));
  memset(obj_mosaic, 0, sizeof(obj_mosaic));
  memset(obj_priority_count, 0, sizeof(obj_priority_count));
  memset(obj_alpha_left, 240, sizeof(obj_alpha_left));
  memset(obj_alpha_right, 0, sizeof(obj_alpha_right));
  memset(rend_cycles, 0, sizeof(rend_cycles));

  for (obj_num = 0; obj_num < 128; obj_num++, oam_ptr++) {
    const u32 attr0 = eswap16(oam_ptr->attr0);
    const u32 obj_shape = attr0 >> 14;
    const u32 obj_mode = (attr0 >> 10) & 0x03;
    u32 attr1, attr2, priority, cycles, row, endy, i;
    s32 left, right;
    const u8 *obj_dim;
    s32 obj_x, obj_y, obj_width, obj_height;

    /* Bit 9 disables regular sprites (that is, non-affine ones). */
    if ((attr0 & 0x0300) == 0x0200)
      continue;

    /* Prohibited shape and mode */
    if (obj_shape == 0x3 || obj_mode == OBJ_MOD_INVALID)
      continue;

    /* On bitmap modes, objs 0-511 are not usable, ingore them. */
    attr2 = eswap16(oam_ptr->attr2);
    if (video_mode >= 3 && !(attr2 & 0x200))
      continue;

    /* Object size, doubled for affine sprites with the double bit set */
    attr1 = eswap16(oam_ptr->attr1);
    obj_dim = obj_dim_table[obj_shape][attr1 >> 14];
    obj_width  = obj_dim[0];
    obj_height = obj_dim[1];
    if (attr0 & 0x200) {
      obj_width  *= 2;
      obj_height *= 2;
    }

    obj_y = attr0 & 0xFF;
    if (obj_y > 160)
      obj_y -= 256;
    obj_x = ((s32)(attr1 << 23)) >> 23;

    if (obj_y + obj_height <= 0 || obj_y >= 160 ||
        obj_x + obj_width  <= 0 || obj_x >= 240)
      continue;

    /* Clip Y coord and height to the 0..159 interval */
    row  = MAX(obj_y, 0);
    endy = MIN(obj_y + obj_height, 160);

    /* Calculate needed cycles to render the sprite */
    cycles = (attr0 & 0x100) ? 10 + obj_width * 2 : obj_width;

    /* Find the previous objects that it overlaps with a better priority */
    priority = (attr2 >> 10) & 0x03;
    for (i = priority; i < 3; i++) {
      const t_objbox *box = boxes[i];
      const t_objbox *last = box + box_count[i];
      for (; box != last; box++)
        if (obj_x < box->right && obj_x + obj_width > box->left &&
            row < box->bottom && endy > box->top)
          memset(&obj_resolve[MAX(row, box->top)], 1,
                 MIN(endy, box->bottom) - MAX(row, box->top));
    }

    if (obj_mode == OBJ_MOD_WINDOW)
      priority = 4;
    else if (priority) {
      t_objbox *box = &boxes[priority - 1][box_count[priority - 1]++];
      box->left   = obj_x;
      box->right  = obj_x + obj_width;
      box->top    = row;
      box->bottom = endy;
    }

    left  = MAX(obj_x, 0);
    right = MIN(obj_x + obj_width, 240);

    /* Add the object to the list of each row. */
    for (; row < endy; row++) {
      const u32 row_cycles = rend_cycles[row];
      if (row_cycles < max_rend_cycles) {
        const u32 cnt = obj_priority_count[priority][row];
        rend_cycles[row] = row_cycles + cycles;
        obj_priority_list[priority][row][cnt] = obj_num;
        obj_priority_count[priority][row] = cnt + 1;
        if ((attr0 & 0x1000) && obj_mode != OBJ_MOD_WINDOW)
          obj_mosaic[row] = 1;
        /* Note where the row has semi-transparent objects */
        if (obj_mode == OBJ_MOD_SEMITRAN) {
          obj_alpha_left[row]  = MIN(obj_alpha_left[row], left);
          obj_alpha_right[row] = MAX(obj_alpha_right[row], right);
        }
      }
    }
  }
}

/* Sorts active BG/OBJ layers and generates an ordered list of layers.
 * Things are drawn back to front, so lowest priority goes first. */
static void order_layers(u32 layer_flags, u32 vcnt)
{
  s32 priority, lnum;
  u32 layer_prio[4];
  u32 count = 0;

  layer_count = 0;
  layer_mask = layer_flags & 0x0F;
  if (!layer_flags)
    return;

  /* A priority that is never reached, for the layers that are disabled */
  for (lnum = 0; lnum < 4; lnum++)
    layer_prio[lnum] = ((layer_flags >> lnum) & 1) ?
                       (u32)(read_ioreg(REG_BGxCNT(lnum)) & 0x03) : 4;

  for (priority = 3; priority >= 0; priority--) {
    for (lnum = 3; lnum >= 0; lnum--)
      if (layer_prio[lnum] == (u32)priority)
        layer_order[count++] = lnum;

    if ((layer_flags & 0x10) &&
        (obj_priority_count[priority][vcnt] || obj_resolve[vcnt] ||
         obj_mosaic[vcnt])) {
      layer_order[count++] = priority | 0x04;
      layer_mask |= 0x10;
    }
  }
  layer_count = count;
}

/* Brings a color closer to black or white, by brightness / 16 of the way. */
static u32 fade_color(u32 pixcol, bool dark, u32 brightness)
{
  const u32 color = SPREAD_COLOR(pixcol);
  const u32 away = dark ? color : BLND_MSK - color;
  const u32 round = BLND_ONE * (dark ? 7 : 8);
  const u32 step = ((away * brightness + round) >> 4) & BLND_MSK;
  const u32 faded = dark ? color - step : color + step;
  return (faded >> 16) | faded;
}

static const u16 *fade_palette(bool dark, u32 brightness)
{
  u32 key = brightness | (dark ? 0x100 : 0);
  bool rebuild = (key != palette_fade_key);

  if (rebuild || (reg[PAL_UPDATED] | reg[PAL_UPDATED + 1] |
                  reg[PAL_UPDATED + 2] | reg[PAL_UPDATED + 3])) {
    u8 *updated = (u8*)&reg[PAL_UPDATED];
    u32 group, i;

    for (group = 0; group < 16; group++) {
      if (rebuild || updated[group]) {
        for (i = group * 32; i < group * 32 + 32; i++) {
          u32 pixcol = palette_ram_converted[i];
          palette_fade[i] = pixcol;
          palette_fade[i + 512] = fade_color(pixcol, dark, brightness);
        }
        updated[group] = 0;
      }
    }
    palette_fade_key = key;
  }
  return palette_fade;
}

/* Blends two colors, by factors of up to 16. If they can add up to more than
 * that then the result has to saturate. */
SPECIALIZE u32 blend_colors(const int saturate,
  u32 p1, u32 p2, u32 blend_a, u32 blend_b)
{
  u32 color = (SPREAD_COLOR(p1) * blend_a + SPREAD_COLOR(p2) * blend_b +
               BLND_ONE * 8) >> 4;

  /* If the overflow bit is set, saturate (set) all bits to one. */
  if (saturate && (color & OVF_MSK)) {
    if (color & OVFG_MSK)
      color |= SATG_MSK;
    if (color & OVFR_MSK)
      color |= SATR_MSK;
    if (color & OVFB_MSK)
      color |= SATB_MSK;
  }
  color &= BLND_MSK;
  return color | (color >> 16);
}

/* Blends the pixels that have all the bits in "blends". The others go through
 * the palette. */
SPECIALIZE void blend_pixels(const int fade, const int saturate,
  u32 x, u32 end, u16 *dst, const u32 *src,
  const u16 *pal, u32 blends, u32 blend_a, u32 blend_b)
{
  for (; x < end; x++) {
    u32 pixpair = src[x];
    u32 color;
    if ((pixpair & blends) == blends)
      color = blend_colors(saturate, palette_ram_converted[pixpair & 0x1FF],
                           palette_ram_converted[(pixpair >> 16) & 0x1FF],
                           blend_a, blend_b);
    else
      color = fade ? pal[pixpair & 0x3FF] :
                     palette_ram_converted[pixpair & 0x1FF];
    dst[x] = color;
  }
}

/* Applies blending to a bunch of color-indexed pixel pairs: always for objects
 * that are semi-transparent, and for other 1st target pixels if that is the
 * effect. If the effect is brighten or darken, they get that instead. */
static void merge_blend(u32 effect, u32 start, u32 end, u16 *dst,
  const u32 *src)
{
  const u32 bldalpha = read_ioreg(REG_BLDALPHA);
  const u32 blend_a = MIN(16, (bldalpha >> 0) & 0x1F);
  const u32 blend_b = MIN(16, (bldalpha >> 8) & 0x1F);

  /* The pixel below has to be a 2nd target. */
  const u32 blends = 0x04000000 | (effect == COL_EFFECT_BLEND ? 0x200 : 0x800);

  /* If blending can result in saturation, we need to clamp output values. */
  const bool saturate = blend_a + blend_b > 16;

  if (effect >= COL_EFFECT_BRIGHT) {
    /* Bit 9 marks a 1st target pixel, which takes the effect. */
    u32 brightness = MIN(16, read_ioreg(REG_BLDY) & 0x1F);
    const u16 *pal = fade_palette(effect == COL_EFFECT_DARK, brightness);
    if (saturate)
      blend_pixels(1, 1, start, end, dst, src, pal, blends, blend_a, blend_b);
    else
      blend_pixels(1, 0, start, end, dst, src, pal, blends, blend_a, blend_b);
  } else {
    if (saturate)
      blend_pixels(0, 1, start, end, dst, src, NULL, blends, blend_a, blend_b);
    else
      blend_pixels(0, 0, start, end, dst, src, NULL, blends, blend_a, blend_b);
  }
}

/* The color of an index, which can be of a bitmap with colors */
SPECIALIZE u32 bitmap_mode_color(u32 index, u32 x)
{
  return (index == BITMAP_INDEX) ? bitmap_line[x] :
                                   palette_ram_converted[index];
}

/* Applies any effect in modes 3 and 5, by the rules of merge_blend. */
static void merge_bitmap(u32 effect, u32 x, u32 end, u16 *dst, const u32 *src)
{
  const u32 bldalpha = read_ioreg(REG_BLDALPHA);
  const u32 blend_a = MIN(16, (bldalpha >> 0) & 0x1F);
  const u32 blend_b = MIN(16, (bldalpha >> 8) & 0x1F);
  const u32 blends = 0x04000000 | (effect == COL_EFFECT_BLEND ? 0x200 : 0x800);
  const u32 fades = (effect >= COL_EFFECT_BRIGHT) ? 0x200 : 0;
  const u32 brightness = MIN(16, read_ioreg(REG_BLDY) & 0x1F);
  const bool dark = (effect == COL_EFFECT_DARK);

  for (; x < end; x++) {
    const u32 pixpair = src[x];
    u32 color = bitmap_mode_color(pixpair & 0x1FF, x);
    if ((pixpair & blends) == blends)
      color = blend_colors(1, color,
                           bitmap_mode_color((pixpair >> 16) & 0x1FF, x),
                           blend_a, blend_b);
    else if (pixpair & fades)
      color = fade_color(color, dark, brightness);
    dst[x] = color;
  }
}

/* Applies brighten/darken effect to a bunch of color-indexed pixels. */
static void merge_brightness(u32 effect, u32 x, u32 end, u16 *scanline)
{
  u32 brightness = MIN(16, read_ioreg(REG_BLDY) & 0x1F);
  const u16 *pal = fade_palette(effect == COL_EFFECT_DARK, brightness);

  /* Bit 9 marks a 1st target pixel, which takes the effect. */
  for (; x < end; x++)
    scanline[x] = pal[scanline[x] & 0x3FF];
}

/* Renders the backdrop color (ie. whenever no layer is active) applying
 * any effects that might still apply (usually darken/brighten). */
static void render_backdrop(
  u32 start, u32 end, u16 *scanline, u32 enable_flags)
{
  u32 bldcnt = read_ioreg(REG_BLDCNT);
  u32 pixcol = palette_ram_converted[0];
  u32 effect = (bldcnt >> 6) & 0x03;

  if ((bldcnt & enable_flags & 0x20) && effect >= COL_EFFECT_BRIGHT) {
    u32 brightness = MIN(16, read_ioreg(REG_BLDY) & 0x1F);
    pixcol = fade_color(pixcol, effect == COL_EFFECT_DARK, brightness);
  }

  for (; start < end; start++)
    scanline[start] = pixcol;
}

/* The layers that alpha blending applies to. Only these (and semi-transparent
 * objects) need the pixel that is below them. */
SPECIALIZE u32 blending_layers(u32 enable_flags)
{
  const u32 bldcnt = read_ioreg(REG_BLDCNT);
  return ((enable_flags & 0x20) &&
          ((bldcnt >> 6) & 0x03) == COL_EFFECT_BLEND) ? (bldcnt & 0x1F) : 0;
}

/* Renders all the available and enabled layers (in tiled mode).
 * Walks the list of layers in visibility order and renders them in the
 * specified mode (taking into consideration the first layer, etc). */
SPECIALIZE void render_tile_layers(
  const pixmode bgmode, const pixmode objmode,
  u32 start, u32 end, void *scanline, u32 enable_flags)
{
  const u32 video_mode = read_ioreg(REG_DISPCNT) & 0x07;
  const u32 blending = blending_layers(enable_flags);
  const bool has_trans_obj = obj_alpha_right[read_ioreg(REG_VCOUNT)] != 0;
  u32 base = 1, lnum;

  for (lnum = 0; lnum < layer_count; lnum++) {
    u32 layer = layer_order[lnum];
    if (layer & 0x04) {
      if (enable_flags & 0x10) {
        /* Skip stacking if no blending can happen to this layer */
        const bool blends = has_trans_obj || (blending & 0x10);

        /* If it's the first layer, make sure to fill with backdrop color. */
        if (base)
          fill_backdrop(bgmode, start, end, scanline);
        base = 0;

        render_objs_layer((objmode == STACK32 && !blends) ? INDEX32 : objmode,
                          layer & 0x3, start, end, scanline);
      }
    }
    else if ((enable_flags >> layer) & 1) {
      const bool blends = ((blending >> layer) & 1) != 0;
      const pixmode mode =
        (bgmode == STACK32 && !blends) ? INDEX32 : bgmode;

      if (video_mode >= 1 && layer >= 2)
        render_affine(affine_renderers[mode][base],
                      layer, start, end, scanline, FULL_PALETTE);
      else {
        u32 bg_control = read_ioreg(REG_BGxCNT(layer));
        u32 fidx = (bg_control >> 7) & 1;
        if (((bg_control & 0x40) && (read_ioreg(REG_MOSAIC) & 0xFF)) ||
            text_line_overruns(layer, bg_control))
          fidx |= 2;
        text_renderers[mode][base][fidx](
          layer, start, end, scanline, FULL_PALETTE);
      }
      base = 0;
    }
  }

  /* Render background if we did not render any active layer. */
  if (base)
    fill_backdrop(bgmode, start, end, scanline);
}

/* Render the BG and OBJ in a bitmap scanline from start to end ONLY if
 * enable_flag allows that layer/OBJ. */
SPECIALIZE void render_bitmap_layers(
  const pixmode bgmode, const pixmode objmode,
  const bitmap_render_function *renderers,
  u32 start, u32 end, void *scanline, u32 enable_flags)
{
  const u32 blending = blending_layers(enable_flags);
  const bool has_trans_obj = obj_alpha_right[read_ioreg(REG_VCOUNT)] != 0;
  u32 lnum;

  fill_backdrop(bgmode, start, end, scanline);

  for (lnum = 0; lnum < layer_count; lnum++) {
    u32 layer = layer_order[lnum];
    if (layer & 0x04) {
      if (enable_flags & 0x10) {
        /* Skip stacking if no blending can happen to this layer */
        const bool blends = has_trans_obj || (blending & 0x10);
        render_objs_layer((objmode == STACK32 && !blends) ? INDEX32 : objmode,
                          layer & 0x3, start, end, scanline);
      }
    }
    else if (enable_flags & 0x04) {
      const bool blends = (blending & 0x04) != 0;
      const bool mosaic = (read_ioreg(REG_BG2CNT) & 0x40) &&
                          (read_ioreg(REG_MOSAIC) & 0xF);
      const bm_rendmode rendmode =
        read_ioreg(REG_BG2PC)          ? ROTATED :
        read_ioreg(REG_BG2PA) == 0x100 ? BLIT : SCALED;
      const bitmap_render_function *rd =
        (renderers == bitmap_STACK32_4 && !blends) ? bitmap_INDEX32_4 :
                                                     renderers;

      rd[mosaic ? 3 : rendmode](start, end, scanline, FULL_PALETTE);
    }
  }
}

#define layers_renderer(name, bgmode, objmode)                                \
static void tile_layers_##name(                                               \
  u32 start, u32 end, void *scanline, u32 enable_flags)                       \
{                                                                             \
  render_tile_layers(bgmode, objmode, start, end, scanline, enable_flags);    \
}                                                                             \
static void bitmap_layers_##name(                                             \
  u32 start, u32 end, void *scanline, u32 enable_flags)                       \
{                                                                             \
  const u32 video_mode = read_ioreg(REG_DISPCNT) & 0x07;                      \
  const bitmap_render_function *renderers =                                   \
    (bgmode != FULLCOLOR || video_mode == 4) ? bitmap_##bgmode##_4 :          \
    (video_mode == 3) ? bitmap_FULLCOLOR_3 : bitmap_FULLCOLOR_5;              \
  render_bitmap_layers(bgmode, objmode, renderers,                            \
                       start, end, scanline, enable_flags);                   \
}

/* No effects use full color. For blending, we record the two top-most pixels.
 * Brighten/darken record an index, and with semi-transparent objects they
 * record what is below an object too. */
layers_renderer(fullcolor,   FULLCOLOR, FULLCOLOR)
layers_renderer(indexed_u16, INDEX16,   INDEX16)
layers_renderer(indexed_u32, INDEX32,   STACK32)
layers_renderer(stacked,     STACK32,   STACK32)

/* For all effects in modes 3 and 5 */
static void bitmap_layers_colors(
  u32 start, u32 end, void *scanline, u32 enable_flags)
{
  const u32 video_mode = read_ioreg(REG_DISPCNT) & 0x07;
  render_bitmap_layers(STACK32, STACK32,
                       video_mode == 3 ? bitmap_STACK32_3 : bitmap_STACK32_5,
                       start, end, scanline, enable_flags);
}

static const layer_render_struct tile_mode_renderers = {
  tile_layers_fullcolor, tile_layers_indexed_u16,
  tile_layers_indexed_u32, tile_layers_stacked
};

static const layer_render_struct bitmap_mode_renderers = {
  bitmap_layers_fullcolor, bitmap_layers_indexed_u16,
  bitmap_layers_indexed_u32, bitmap_layers_stacked
};

/* Renders all layers honoring color effects (blending, brighten/darken).
 * It uses different rendering routines depending on the coloring effect
 * requirements, speeding up common cases where no effects are used. */
static void render_w_effects(
  u32 start, u32 end, u16 *scanline, u32 enable_flags,
  const layer_render_struct *renderers)
{
  const u32 video_mode = read_ioreg(REG_DISPCNT) & 0x07;
  const bool colors = (video_mode == 3 || video_mode == 5);
  const u32 vcount = read_ioreg(REG_VCOUNT);
  const u32 bldcnt = read_ioreg(REG_BLDCNT);
  const u32 bldalpha = read_ioreg(REG_BLDALPHA);

  /* Only the layers that are visible here (and the backdrop) can be targets */
  const u32 visible = (layer_mask & enable_flags) | 0x20;
  const bool has_below = ((bldcnt >> 8) & visible) != 0;

  /* If the 1st target is 100% opacity and the 2nd is 0%, a blend is the same as
   * "regular" rendering. */
  const bool opaque = (bldalpha & 0x10) && !(bldalpha & 0x1F00);

  /* Where semi-transparent objects can blend. With mosaic, a pixel can stay for the
   * rest of a step. That does not take mosaic of its own object: a transparent
   * pixel of another one on top has the same effect. */
  const u32 left  = MAX(start, obj_alpha_left[vcount]);
  const u32 right = MIN(end, obj_alpha_right[vcount] +
                             (obj_mosaic[vcount] ? 15U : 0U));
  const bool obj_blend = has_below && (visible & 0x10) && left < right;
  u32 effect = COL_EFFECT_NONE;
  u32 tmp_buf[240];

  /* The window bits can disable effects. Without a 1st target layer no effect
   * will really happen. */
  if ((enable_flags & 0x20) && (bldcnt & visible))
    effect = (bldcnt >> 6) & 0x03;

  if (effect == COL_EFFECT_BLEND) {
    if (!has_below || opaque)
      effect = COL_EFFECT_NONE;
  }
  else if (effect != COL_EFFECT_NONE) {
    /* If the factor is zero, it's the same as "regular" rendering. */
    if (!(read_ioreg(REG_BLDY) & 0x1F))
      effect = COL_EFFECT_NONE;
    else if (!obj_blend && !colors) {
      renderers->indexed_u16(start, end, scanline, enable_flags);
      merge_brightness(effect, start, end, scanline);
      return;
    }
  }

  if (effect == COL_EFFECT_NONE) {
    /* An opaque blend matters with brighten/darken only: objects that blend do
     * not get brighter or darker. */
    if (!obj_blend || opaque) {
      renderers->fullcolor(start, end, scanline, enable_flags);
      return;
    }
    /* Only the part with those objects needs the pixels below them, but parts
     * that are too small are not worth it. */
    if (left - start >= 48) {
      renderers->fullcolor(start, left, scanline, enable_flags);
      start = left;
    }
    if (end - right >= 48) {
      renderers->fullcolor(right, end, scanline, enable_flags);
      end = right;
    }
  }

  if (colors) {
    bitmap_layers_colors(start, end, tmp_buf, enable_flags);
    merge_bitmap(effect, start, end, scanline, tmp_buf);
    return;
  }

  if (effect >= COL_EFFECT_BRIGHT)
    renderers->indexed_u32(start, end, tmp_buf, enable_flags);
  else
    renderers->stacked(start, end, tmp_buf, enable_flags);
  merge_blend(effect, start, end, scanline, tmp_buf);
}

/* Renders a line with four text backgrounds and no effects from front to back. Many
 * pixels are covered with that many of them, and this does not render those. Returns
 * false if a background has mosaic, or tiles that are past background VRAM. */
static bool render_front_to_back(u16 *scanline, bool objs)
{
  u32 layers = 4, colors256 = 0;
  u32 i;

  for (i = 0; i < 4; i++) {
    const u32 bg_control = read_ioreg(REG_BGxCNT(i));
    colors256 += (bg_control >> 7) & 1;
    if (text_line_overruns(i, bg_control) ||
        ((bg_control & 0x40) && (read_ioreg(REG_MOSAIC) & 0xFF)))
      return false;
  }
  /* Tiles with 256 colors take more work, so it is not worth it for only these. */
  if (colors256 == 4 && !objs)
    return false;

  fill_backdrop(FULLCOLOR, 0, 240, scanline);
  memset(front_done, 0, sizeof(front_done));
  front_done[0] = front_done[31] = ~0U;
  front_line = scanline;

  for (i = layer_count; i > 0; i--) {
    const u32 layer = layer_order[i - 1];
    if (!(layer & 0x04)) {
      /* Only what is at the bottom covers nothing */
      const u32 last = (--layers || (objs && i > 1)) ? 0 : 1;
      text_front_renderers[last][(read_ioreg(REG_BGxCNT(layer)) >> 7) & 1](
        layer, scanline, FULL_PALETTE);
    }
    else if (objs)
      render_objs_layer(FRONT, layer & 0x3, 0, 240, scanline);
  }
  return true;
}

/* Renders a full scanline, given an enable_flags mask (for which layers and
 * effects are enabled). */
static void render_scanline_conditional(
  u32 start, u32 end, u16 *scanline, u32 enable_flags)
{
  u32 video_mode = read_ioreg(REG_DISPCNT) & 0x07;

  /* Check if any layer is actually active. */
  if (layer_count && (enable_flags & 0x1F)) {
    const layer_render_struct *renderers =
      video_mode < 3 ? &tile_mode_renderers : &bitmap_mode_renderers;

    /* Most of the time there are no effects at all. */
    if (!(read_ioreg(REG_BLDCNT) & 0x3F) &&
        !obj_alpha_right[read_ioreg(REG_VCOUNT)]) {
      if (video_mode || end - start < 240 ||
          (layer_mask & enable_flags & 0x0F) != 0x0F ||
          !render_front_to_back(scanline,
                                (layer_mask & enable_flags & 0x10) != 0))
        renderers->fullcolor(start, end, scanline, enable_flags);
    }
    else
      render_w_effects(start, end, scanline, enable_flags, renderers);
  }
  else
    /* Render the backdrop color, since no layers are enabled/visible. */
    render_backdrop(start, end, scanline, enable_flags);
}

/* If the window Y coordinates are out of the window range we can skip
 * rendering the inside of the window. */
static bool in_window_y(u32 vcount, u32 top, u32 bottom)
{
  /* TODO: check if these are reversed when top-bottom are also reversed. */
  if (top > 227)     /* This causes the window to be invisible */
    return false;
  if (bottom > 227)  /* This makes it all visible */
    return true;

  if (top > bottom)  /* Reversed: if not in the "band" */
    return vcount > top || vcount <= bottom;

  return vcount >= top && vcount < bottom;
}

/* Renders a segment, taking into consideration windowing effects. win_ctrl has
 * the windows that are still to be checked: bits 0 and 1 for windows 0 and 1,
 * bit 2 for the object window. Each window splits the segment into subsegments
 * (if necessary), and what is outside of it goes to the next one. */
static void render_scanline_window(
  u16 *scanline, u32 start, u32 end, u32 win_ctrl)
{
  while (win_ctrl & 0x3) {
    const u32 winnum = (win_ctrl & 1) ? 0 : 1;
    const u32 win_v = read_ioreg(REG_WINxV(winnum));
    const u32 win_h = read_ioreg(REG_WINxH(winnum));
    const u32 win_lraw = win_h >> 8;
    const u32 win_rraw = win_h & 0xFF;

    win_ctrl &= ~(1 << winnum);

    /* If the window is completely out, just render all out. */
    if (win_lraw != win_rraw &&
        in_window_y(read_ioreg(REG_VCOUNT), win_v >> 8, win_v & 0xFF)) {
      /* Clip the coordinates to the [start, end) range. */
      const u32 win_l = MAX(start, MIN(end, win_lraw));
      const u32 win_r = MAX(start, MIN(end, win_rraw));
      /* Enable bits for stuff inside the window */
      const u32 win_enable =
        (read_ioreg(REG_WININ) >> (8 * winnum)) & 0x3F;

      if (win_lraw < win_rraw) {
        /* Outside on the left, the window, and outside on the right */
        if (win_l != start)
          render_scanline_window(scanline, start, win_l, win_ctrl);
        render_scanline_conditional(win_l, win_r, scanline, win_enable);
        if (win_r == end)
          return;
        start = win_r;
      } else {
        /* The window is defined upside down, so the outside is in the middle */
        if (win_r != start)
          render_scanline_conditional(start, win_r, scanline, win_enable);
        if (win_l != end)
          render_scanline_conditional(win_l, end, scanline, win_enable);
        start = win_r;
        end = win_l;
      }
    }
  }

  /* The area outside of all active windows. */
  render_scanline_conditional(start, end, scanline,
                              read_ioreg(REG_WINOUT) & 0x3F);

  /* The object window is a pixel-level windowing effect, based on sprites with
   * a special rendering mode (the sprites are not themselves visible but rather
   * "enable" other pixels to be rendered conditionally).
   * TODO: Evaluate whether it's better to render the whole line and copy,
   * or render subsegments and copy as we go (depends on the pixel/obj count) */
  if (win_ctrl)
    objs_PIXCOPY(4, start, end, scanline, FULL_PALETTE);
}

/* Moves the reference point of an affine background (0 for BG2, 1 for BG3) to
 * the next line. With vertical mosaic it moves after the last line of each step
 * of mosv lines, for all of them. */
SPECIALIZE void advance_affine_reference(const u32 num, u32 vcount, u32 mosv)
{
  s32 dx = (s16)read_ioreg(REG_BGxPB(num + 2));
  s32 dy = (s16)read_ioreg(REG_BGxPD(num + 2));

  if (read_ioreg(REG_BGxCNT(num + 2)) & 0x40) {
    if (vcount % mosv != mosv - 1)
      return;
    dx *= mosv;
    dy *= mosv;
  }
  affine_reference_x[num] += dx;
  affine_reference_y[num] += dy;
}

void update_scanline(void)
{
  u32 dispcnt = read_ioreg(REG_DISPCNT);
  u32 vcount = read_ioreg(REG_VCOUNT);
  u16 *screen_offset = gba_screen_pixels + (vcount * GBA_SCREEN_PITCH);
  u32 video_mode = dispcnt & 0x07;

  if (skip_next_frame)
    return;

  /* If OAM has been modified since the last scanline has been updated then
   * reorder and reprofile the OBJ lists. */
  if (reg[OAM_UPDATED]) {
    order_obj(video_mode);
    reg[OAM_UPDATED] = 0;
  }

  obj_line_ready = false;
  order_layers((dispcnt >> 8) & active_layers[video_mode], vcount);

  /* If the screen is in in forced blank draw pure white. */
  if (dispcnt & 0x80)
    memset(screen_offset, 0xff, 240*sizeof(u16));
  else if (dispcnt >> 13)
    render_scanline_window(screen_offset, 0, 240, dispcnt >> 13);
  else
    render_scanline_conditional(0, 240, screen_offset, 0x3F);

  /* Green swap: each pixel pair exchanges its green channel, in place. */
  if (read_ioreg(REG_GRNSWP) & 1) {
    u32 x;
    for (x = 0; x < 240; x += 2) {
      u16 swap = (screen_offset[x] ^ screen_offset[x + 1]) & GREEN_MASK;
      screen_offset[x]     ^= swap;
      screen_offset[x + 1] ^= swap;
    }
  }

  /* Mode 0 does not use any affine params at all. */
  if (video_mode) {
    const u32 mosv = ((read_ioreg(REG_MOSAIC) >> 4) & 0xF) + 1;
    advance_affine_reference(0, vcount, mosv);
    advance_affine_reference(1, vcount, mosv);
  }
}
