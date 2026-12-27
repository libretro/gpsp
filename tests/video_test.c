/* Test of the renderer (video.c) on its own: random scenes with backgrounds of
 * all modes and objects are compared with a model that works out each pixel
 * by itself, from the rules of the hardware.
 *
 * The scenes also have settings that make the renderer work in another way but
 * can not be seen: a window with the same layers inside and outside, and color
 * effects that leave the colors as they are.
 *
 *   make -C tests video */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "common.h"

#define SCENES 400      /* Of each kind */

/* What video.c takes from the rest of the core */
u8 vram[1024 * 96];
u16 oam_ram[512];
u16 palette_ram_converted[512];
u16 io_registers[512];
u32 reg[64];
u32 skip_next_frame;
int sprite_limit;

static u16 screen[GBA_SCREEN_PITCH * (GBA_SCREEN_HEIGHT + 1)];
static u32 seed = 1;

static u32 rnd(u32 n)
{
   seed ^= seed << 13;
   seed ^= seed >> 17;
   seed ^= seed << 5;
   return (seed >> 4) % n;
}

static u32 vram16(u32 at)
{
   return vram[at] | (vram[at + 1] << 8);
}

/* A pixel of the 8x8 tile at an offset in a part of VRAM, which wraps around */
static u32 tile_color(const u8 *part, u32 mask, u32 at,
      u32 x, u32 y, int is8bpp)
{
   if (is8bpp)
      return part[(at + y * 8 + x) & mask];
   return (part[(at + y * 4 + x / 2) & mask] >> ((x & 1) * 4)) & 0xF;
}

/* The palette index of a text background, 0 if transparent */
static u32 bg_pixel(u32 bg, u32 x, u32 y)
{
   u32 cnt    = read_ioreg(REG_BGxCNT(bg));
   u32 mosaic = (cnt & 0x40) ? read_ioreg(REG_MOSAIC) : 0;
   u32 base   = ((cnt >> 2) & 3) * 0x4000;
   u32 map    = ((cnt >> 8) & 0x1F) * 0x800;
   int is8bpp = (cnt & 0x80) != 0;
   u32 tile, at, color;

   x -= x % ((mosaic & 0xF) + 1);
   y -= y % (((mosaic >> 4) & 0xF) + 1);
   x += read_ioreg(REG_BGxHOFS(bg));
   y += read_ioreg(REG_BGxVOFS(bg));

   /* Blocks of 32x32 tiles, one or two in each direction */
   if ((x & 256) && (cnt & 0x4000))
      map += 0x800;
   if ((y & 256) && (cnt & 0x8000))
      map += (cnt & 0x4000) ? 0x1000 : 0x800;
   x &= 255;
   y &= 255;
   tile = vram16(map + (y / 8) * 64 + (x / 8) * 2);

   /* Backgrounds have no tiles past 64KB */
   at = base + (tile & 0x3FF) * (is8bpp ? 64 : 32);
   if (at >= 0x10000)
      return 0;
   color = tile_color(vram, 0xFFFF, at, (tile & 0x400) ? 7 - x % 8 : x % 8,
         (tile & 0x800) ? 7 - y % 8 : y % 8, is8bpp);
   return (color && !is8bpp) ? color + (tile >> 12) * 16 : color;
}

/* The position in an affine background or bitmap that a pixel shows */
static void affine_pixel(u32 bg, u32 x, u32 y, s32 *px, s32 *py)
{
   u32 cnt    = read_ioreg(REG_BGxCNT(bg));
   u32 mosaic = (cnt & 0x40) ? read_ioreg(REG_MOSAIC) : 0;
   u32 at     = REG_BG2X_L + (bg - 2) * 8;
   s32 refx   = (s32)(read_ioreg32(at) << 4) >> 4;
   s32 refy   = (s32)(read_ioreg32(at + 2) << 4) >> 4;

   x -= x % ((mosaic & 0xF) + 1);
   y -= y % (((mosaic >> 4) & 0xF) + 1);
   *px = (refx + (s16)read_ioreg(REG_BGxPA(bg)) * (s32)x +
                 (s16)read_ioreg(REG_BGxPB(bg)) * (s32)y) >> 8;
   *py = (refy + (s16)read_ioreg(REG_BGxPC(bg)) * (s32)x +
                 (s16)read_ioreg(REG_BGxPD(bg)) * (s32)y) >> 8;
}

/* The palette index of an affine background, 0 if transparent */
static u32 affine_bg_pixel(u32 bg, u32 x, u32 y)
{
   u32 cnt  = read_ioreg(REG_BGxCNT(bg));
   s32 size = 128 << (cnt >> 14);
   u32 tile;
   s32 px, py;

   affine_pixel(bg, x, y, &px, &py);
   if (cnt & 0x2000)
   {
      px &= size - 1;
      py &= size - 1;
   }
   if (px < 0 || py < 0 || px >= size || py >= size)
      return 0;
   tile = vram[((cnt >> 8) & 0x1F) * 0x800 + (py / 8) * (size / 8) + px / 8];
   return vram[((cnt >> 2) & 3) * 0x4000 + tile * 64 + (py % 8) * 8 + px % 8];
}

/* The color of a bitmap, -1 if transparent */
static s32 bitmap_pixel(u32 mode, u32 x, u32 y)
{
   s32 w = (mode == 5) ? 160 : 240, h = (mode == 5) ? 128 : 160;
   u32 base = (mode != 3 && (read_ioreg(REG_DISPCNT) & 0x10)) ? 0xA000 : 0;
   s32 px, py;
   u32 val;

   affine_pixel(2, x, y, &px, &py);
   if (px < 0 || py < 0 || px >= w || py >= h)
      return -1;
   if (mode == 4)
   {
      val = vram[base + py * w + px];
      return val ? palette_ram_converted[val] : -1;
   }
   val = vram16(base + (py * w + px) * 2);
   return (u16)convert_palette(val);
}

/* The color of a background, -1 if transparent */
static s32 layer_color(u32 bg, u32 x, u32 y)
{
   u32 mode = read_ioreg(REG_DISPCNT) & 7;
   u32 color;
   if (mode >= 3)
      return bitmap_pixel(mode, x, y);
   color = (mode && bg >= 2) ? affine_bg_pixel(bg, x, y) : bg_pixel(bg, x, y);
   return color ? palette_ram_converted[color] : -1;
}

/* What an object has at a pixel: -1 if it does not get there, 0 if it is
 * transparent there */
static int obj_pixel(const u16 *attr, s32 x, s32 y)
{
   static const u8 sizes[3][4][2] = {
      { { 8, 8 }, { 16, 16 }, { 32, 32 }, { 64, 64 } },
      { { 16, 8 }, { 32, 8 }, { 32, 16 }, { 64, 32 } },
      { { 8, 16 }, { 8, 32 }, { 16, 32 }, { 32, 64 } }
   };
   u32 a0 = eswap16(attr[0]), a1 = eswap16(attr[1]), a2 = eswap16(attr[2]);
   s32 w  = sizes[a0 >> 14][a1 >> 14][0];
   s32 h  = sizes[a0 >> 14][a1 >> 14][1];
   s32 left   = (a1 & 0x1FF) - ((a1 & 0x100) << 1);
   s32 top    = (a0 & 0xFF) > 160 ? (s32)(a0 & 0xFF) - 256 : (s32)(a0 & 0xFF);
   int is8bpp = (a0 & 0x2000) != 0;
   u32 at, color;

   /* Vertical mosaic shows the first line of the step, or of the object */
   if ((a0 & 0x1000) && ((a0 >> 10) & 3) != 2 && y >= top)
   {
      s32 bottom = top + h * ((a0 & 0x300) == 0x300 ? 2 : 1);
      if (y >= bottom)
         return -1;
      y -= y % ((read_ioreg(REG_MOSAIC) >> 12) + 1);
      if (y < top)
         y = top;
   }

   x -= left;
   y -= top;
   if (a0 & 0x100)
   {
      /* The matrix applies from the center. Outside of the object's own size
       * there is nothing. */
      const u16 *m = &oam_ram[((a1 >> 9) & 0x1F) * 16];
      s32 dbl = (a0 & 0x200) ? 2 : 1;
      s32 tx, ty;
      if (x < 0 || y < 0 || x >= w * dbl || y >= h * dbl)
         return -1;
      x -= w * dbl / 2;
      y -= h * dbl / 2;
      tx = (s16)eswap16(m[3])  * x + (s16)eswap16(m[7])  * y + w * 128;
      ty = (s16)eswap16(m[11]) * x + (s16)eswap16(m[15]) * y + h * 128;
      if (tx < 0 || ty < 0 || tx >= w * 256 || ty >= h * 256)
         return -1;
      x = tx >> 8;
      y = ty >> 8;
   }
   else
   {
      if (x < 0 || y < 0 || x >= w || y >= h)
         return -1;
      if (a1 & 0x1000)
         x = w - 1 - x;
      if (a1 & 0x2000)
         y = h - 1 - y;
   }

   at = (a2 & 0x3FF) * 32 +
      ((y / 8) * (w / 8) + x / 8) * (is8bpp ? 64 : 32);
   color = tile_color(&vram[0x10000], 0x7FFF, at, x % 8, y % 8, is8bpp);
   if (!color)
      return 0;
   return 256 + color + (is8bpp ? 0 : (a2 >> 12) * 16);
}

/* The object that is seen in a pixel, by its color or 0, and what is there of
 * the last one that counted: its priority and whether it has mosaic. */
struct obj_seen
{
   u32 color, prio, mosaic, blend;
};

static struct obj_seen seen_obj(u32 x, u32 y)
{
   struct obj_seen seen = { 0, 0, 0, 0 };
   u32 bitmap = (read_ioreg(REG_DISPCNT) & 7) >= 3;
   u32 i;

   /* The first object with the best priority is seen. If it is a transparent
    * pixel what has the best priority, then it is seen with that priority the
    * object that was. */
   for (i = 0; i < 128; i++)
   {
      const u16 *attr = &oam_ram[i * 4];
      u32 a0 = eswap16(attr[0]), a2 = eswap16(attr[2]);
      u32 prio = (a2 >> 10) & 3, window = ((a0 >> 10) & 3) == 2;
      int color;
      if ((a0 & 0x300) == 0x200 || (bitmap && !(a2 & 0x200)))
         continue;
      color = obj_pixel(attr, x, y);
      if (color < 0 || (color > 0 && window) ||
            (seen.color && prio >= seen.prio))
         continue;
      if (color > 0)
      {
         seen.color = color;
         seen.blend = ((a0 >> 10) & 3) == 1;
      }
      seen.prio   = prio;
      seen.mosaic = !window && (a0 & 0x1000);
   }
   return seen;
}

/* Changes each channel of a color, from what it is in another one */
static u32 mix(u32 c1, u32 c2, u32 a, u32 b, u32 effect)
{
   static const u32 masks[] = {
      0x1F, GREEN_MASK, 0xFFFF & ~(0x1F | GREEN_MASK)
   };
   u32 i, out = 0;
   for (i = 0; i < 3; i++)
   {
      u32 mask = (GREEN_MASK == 0x3E0) ? masks[i] & 0x7FFF : masks[i];
      u32 low  = mask & (0 - mask);
      u32 max  = mask / low;
      u32 v    = (c1 & mask) / low;
      if (effect == 2)
         v += ((max - v) * b + 8) / 16;
      else if (effect == 3)
         v -= (v * b + 7) / 16;
      else
         v = (v * a + (c2 & mask) / low * b + 8) / 16;
      out |= (v > max ? max : v) * low;
   }
   return out;
}

static u32 factor(u32 value)
{
   value &= 0x1F;
   return value > 16 ? 16 : value;
}

/* The bits of WININ or WINOUT for a pixel: the layers, and bit 5 for effects */
static u32 window_flags(u32 x, u32 y)
{
   u32 h = read_ioreg(REG_WIN0H), v = read_ioreg(REG_WIN0V);
   if (!(read_ioreg(REG_DISPCNT) & 0x2000))
      return 0x3F;
   if (x >= (h >> 8) && x < (h & 0xFF) && y >= (v >> 8) && y < (v & 0xFF))
      return read_ioreg(REG_WININ) & 0x3F;
   return read_ioreg(REG_WINOUT) & 0x3F;
}

/* The colors of a line, with all layers */
static void model_line(u32 y, u16 *line)
{
   static const u8 layers[] = { 0xF, 0x7, 0xC, 0x4, 0x4, 0x4 };
   u32 dispcnt = read_ioreg(REG_DISPCNT);
   u32 bgs     = (dispcnt >> 8) & layers[dispcnt & 7];
   u32 mosh    = ((read_ioreg(REG_MOSAIC) >> 8) & 0xF) + 1;
   struct obj_seen held = { 0, 0, 0, 0 };
   u32 x, prio, i;

   for (x = 0; x < GBA_SCREEN_WIDTH; x++)
   {
      struct obj_seen obj = seen_obj(x, y);
      u32 bldcnt = read_ioreg(REG_BLDCNT), effect = (bldcnt >> 6) & 3;
      u32 flags  = window_flags(x, y);
      u32 color[2], target[2], count = 0;      /* The two that are on top */

      /* Mosaic applies to the line of objects, not to each of them */
      if (x % mosh == 0 || !obj.mosaic || !held.mosaic || obj.prio < held.prio)
         held = obj;

      for (prio = 0; prio < 4; prio++)
      {
         if (held.color && held.prio == prio && (flags & 0x10) && count < 2)
         {
            color[count] = palette_ram_converted[held.color];
            target[count++] = 4;
         }
         for (i = 0; i < 4 && count < 2; i++)
            if ((bgs & flags & (1 << i)) &&
                  (read_ioreg(REG_BGxCNT(i)) & 3) == prio)
            {
               s32 bg = layer_color(i, x, y);
               if (bg >= 0)
               {
                  color[count] = bg;
                  target[count++] = i;
               }
            }
      }
      if (count < 2)
      {
         color[count] = palette_ram_converted[0];
         target[count++] = 5;
      }

      /* An object that is semi-transparent blends whatever the effect is */
      if (count == 2 && (bldcnt & (0x100 << target[1])) &&
            ((target[0] == 4 && held.blend) ||
             (effect == 1 && (flags & 0x20) && (bldcnt & (1 << target[0])))))
         color[0] = mix(color[0], color[1], factor(read_ioreg(REG_BLDALPHA)),
               factor(read_ioreg(REG_BLDALPHA) >> 8), 1);
      else if (effect >= 2 && (flags & 0x20) && (bldcnt & (1 << target[0])))
         color[0] = mix(color[0], 0, 0, factor(read_ioreg(REG_BLDY)), effect);
      line[x] = color[0];
   }
}

/* Any registers, or those for something in particular */
enum { SCENE_ANY, SCENE_BLEND_OBJECTS, SCENE_FOUR_LAYERS };

static void random_scene(u32 mode, u32 objs, int effects, u32 what)
{
   u32 i, off;

   /* Every index has a color of its own */
   for (i = 0; i < 512; i++)
      palette_ram_converted[i] = (u16)(i * 61 + 5);
   for (i = 0; i < 16; i++)
      ((u8*)&reg[PAL_UPDATED])[i] = 1;

   /* A third of the pixels are transparent */
   for (i = 0; i < sizeof(vram); i++)
      vram[i] = (rnd(3) ? 1 + rnd(15) : 0) | (rnd(3) ? (1 + rnd(15)) << 4 : 0);

   memset(io_registers, 0, sizeof(io_registers));
   for (i = 0; i < 4; i++)
   {
      /* The map is anywhere in the first 64KB, with any tile numbers */
      u32 cnt = (rnd(0x10000) & 0xC0CF) | (rnd(29) << 8);
      if (i >= 2 && mode)
         cnt = (rnd(0x10000) & 0xE0CF) | (rnd(24) << 8);
      write_ioreg(REG_BGxCNT(i), cnt);
      write_ioreg(REG_BGxHOFS(i), rnd(512));
      write_ioreg(REG_BGxVOFS(i), rnd(512));
   }
   for (i = 2; i < 4; i++)
   {
      /* It starts near the border of the screen, mostly */
      u32 at = REG_BG2X_L + (i - 2) * 8;
      u32 x  = (rnd(256) - 64) * 256 + rnd(256);
      u32 y  = (rnd(256) - 64) * 256 + rnd(256);
      u32 rotate = rnd(2);
      write_ioreg(at,     x & 0xFFFF);
      write_ioreg(at + 1, (x >> 16) & 0xFFF);
      write_ioreg(at + 2, y & 0xFFFF);
      write_ioreg(at + 3, (y >> 16) & 0xFFF);
      write_ioreg(REG_BGxPA(i), rnd(3) ? (rnd(1024) - 512) & 0xFFFF : 0x100);
      write_ioreg(REG_BGxPB(i), rotate ? (rnd(512) - 256) & 0xFFFF : 0);
      write_ioreg(REG_BGxPC(i), rotate ? (rnd(512) - 256) & 0xFFFF : 0);
      write_ioreg(REG_BGxPD(i), rnd(3) ? (rnd(1024) - 512) & 0xFFFF : 0x100);
   }
   write_ioreg(REG_MOSAIC, rnd(0x10000) & (rnd(4) ? 0xFFFF : 0xF0F0));

   off = rnd(5);     /* A layer that is off, for the effects */
   write_ioreg(REG_DISPCNT, (0x0F40 & ~(0x100 << off)) | (objs ? 0x1000 : 0) |
         mode | (mode >= 4 ? rnd(2) << 4 : 0));

   for (i = 0; i < 128; i++)
   {
      u32 kind = rnd(4) ? 0 : 1 + rnd(2);
      u32 a0 = rnd(256) | (kind << 10) | ((rnd(3) == 0) << 12) |
         (rnd(2) << 13) | (rnd(3) << 14);
      if (!rnd(4))
         a0 |= 0x100 | (rnd(2) << 9);
      if (i >= objs)
         a0 = 0x200;
      oam_ram[i * 4 + 0] = eswap16(a0);
      oam_ram[i * 4 + 1] = eswap16(rnd(0x10000));
      oam_ram[i * 4 + 2] = eswap16(rnd(0x10000));
      /* A part of a matrix */
      oam_ram[i * 4 + 3] = eswap16((u16)((i & 3) == 0 || (i & 3) == 3 ?
               128 + rnd(256) : rnd(3) ? rnd(256) - 128 : 0));
   }
   reg[OAM_UPDATED] = 1;

   /* A blend of all of the pixel and nothing of what is below it, or an effect
    * on the layer that is off. */
   write_ioreg(REG_BLDALPHA, 0x001E);
   write_ioreg(REG_BLDY, 7);
   switch (rnd(4))
   {
      case 0:  write_ioreg(REG_BLDCNT, 0x3F7F);                      break;
      case 1:  write_ioreg(REG_BLDCNT, 0x3F80 | ((1 << off) & 0xF)); break;
      case 2:  write_ioreg(REG_BLDCNT, 0x3FC0 | ((1 << off) & 0xF)); break;
      default: write_ioreg(REG_BLDCNT, 0x3F00);                      break;
   }

   if (effects)
   {
      write_ioreg(REG_BLDCNT,   rnd(0x4000));
      write_ioreg(REG_BLDALPHA, rnd(0x2000) & 0x1F1F);
      write_ioreg(REG_BLDY,     rnd(32));
      /* Without a 2nd target that is visible, or with nothing of its color */
      if (!rnd(4))
         write_ioreg(REG_BLDCNT, (read_ioreg(REG_BLDCNT) & 0xFF) | (0x100 << off));
      if (!rnd(4))
         write_ioreg(REG_BLDALPHA, 0x10 | rnd(16));
   }

   /* Four backgrounds of 16 or 256 colors, without anything that has an effect */
   if (what == SCENE_FOUR_LAYERS)
   {
      write_ioreg(REG_DISPCNT, (read_ioreg(REG_DISPCNT) & ~7) | 0x0F00);
      write_ioreg(REG_BLDCNT, rnd(0x40) << 8);
      for (i = 0; i < 4; i++)
         write_ioreg(REG_BGxCNT(i), read_ioreg(REG_BGxCNT(i)) &
               (rnd(2) ? ~0x40 : ~0xC0));
      for (i = 0; i < 128; i++)
         if ((eswap16(oam_ram[i * 4]) & 0x0C00) == 0x0400)
            oam_ram[i * 4] &= eswap16(0xF3FF);
      return;
   }

   /* Objects that blend, some of them, and mosaic of some others */
   if (what == SCENE_BLEND_OBJECTS)
   {
      write_ioreg(REG_BLDCNT, 0x3F00);
      write_ioreg(REG_BLDALPHA, rnd(16) | (1 + rnd(16)) << 8);
      write_ioreg(REG_MOSAIC, (1 + rnd(15)) << 8);
      return;
   }

   /* The same layers and effects in and out of a window */
   if (rnd(2))
   {
      write_ioreg(REG_DISPCNT, read_ioreg(REG_DISPCNT) | 0x2000);
      write_ioreg(REG_WIN0H, rnd(0x10000));
      write_ioreg(REG_WIN0V, rnd(0x10000));
      write_ioreg(REG_WININ, 0x3F3F);
      write_ioreg(REG_WINOUT, 0x3F3F);
      if (effects)
      {
         /* Not the same, for a window that is the right way round */
         u32 left = rnd(200), top = rnd(120);
         write_ioreg(REG_WIN0H, (left << 8) | (left + 1 + rnd(40)));
         write_ioreg(REG_WIN0V, (top << 8) | (top + 1 + rnd(40)));
         write_ioreg(REG_WININ,  rnd(64));
         write_ioreg(REG_WINOUT, rnd(64));
      }
   }
}

static int check_scene(const char *what, u32 scene)
{
   static u16 line[GBA_SCREEN_WIDTH];
   u32 x, y;
   video_reload_counters();
   for (y = 0; y < GBA_SCREEN_HEIGHT; y++)
   {
      write_ioreg(REG_VCOUNT, y);
      update_scanline();
   }
   /* A few of the lines, as the model takes its time */
   for (y = scene % 13; y < GBA_SCREEN_HEIGHT; y += 13)
   {
      write_ioreg(REG_VCOUNT, y);
      model_line(y, line);
      for (x = 0; x < GBA_SCREEN_WIDTH; x++)
      {
         u16 want = line[x];
         u16 got  = screen[y * GBA_SCREEN_PITCH + x];
         if (got != want)
         {
            printf("FAIL %s, scene %u: %04x at %u,%u, should be %04x\n",
                  what, scene, got, x, y, want);
            return 1;
         }
      }
   }
   return 0;
}

int main(void)
{
   static const struct { 
      const char *name; u32 mode, objs; int fx; u32 what;
   } tests[] = {
      { "text backgrounds",             0,   0, 0, SCENE_ANY },
      { "text and affine backgrounds",  1,   0, 0, SCENE_ANY },
      { "affine backgrounds",           2,   0, 0, SCENE_ANY },
      { "bitmap, 240x160 colors",       3,   0, 0, SCENE_ANY },
      { "bitmap, 240x160 palette",      4,   0, 0, SCENE_ANY },
      { "bitmap, 160x128 colors",       5,   0, 0, SCENE_ANY },
      { "a few objects",                0,  12, 0, SCENE_ANY },
      { "many objects",                 0, 128, 0, SCENE_ANY },
      { "objects over a bitmap",        4,  64, 0, SCENE_ANY },
      { "objects that blend",           0,  32, 0, SCENE_BLEND_OBJECTS },
      { "four backgrounds",             0,   0, 0, SCENE_FOUR_LAYERS },
      { "four backgrounds, objects",    0,  64, 0, SCENE_FOUR_LAYERS },
      { "effects, mode 0",              0,  64, 1, SCENE_ANY },
      { "effects, mode 1",              1,  32, 1, SCENE_ANY },
      { "effects, mode 2",              2,  64, 1, SCENE_ANY },
      { "effects, mode 3",              3,  64, 1, SCENE_ANY },
      { "effects, mode 4",              4,  64, 1, SCENE_ANY },
      { "effects, mode 5",              5,  64, 1, SCENE_ANY }
   };
   int failed = 0;
   u32 i, scene;

   gba_screen_pixels = screen;
   for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
   {
      int fails = 0;
      for (scene = 0; scene < SCENES; scene++)
      {
         random_scene(tests[i].mode, tests[i].objs, tests[i].fx,
               tests[i].what);
         if (check_scene(tests[i].name, scene) && ++fails == 3)
            break;
      }
      if (!fails)
         printf("ok   %s\n", tests[i].name);
      failed += (fails != 0);
   }
   printf(failed ? "%d FAILED\n" : "all passed\n", failed);
   return failed != 0;
}
