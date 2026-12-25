/* Savestate regression test: malformed states are rejected, and a run
 * continued from a state is the run it was taken from. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "libretro.h"

extern void gba_save_state(void *dst);
extern bool gba_load_state(const void *src);
extern bool memory_check_savestate(const unsigned char *src);
extern const unsigned char *bson_find_key(const unsigned char *srcp,
      const char *key);
extern unsigned char iwram[1024 * 32 * 2];

static unsigned char base[1 << 19];
static unsigned char work[1 << 19];
static int fails = 0;

static void check(const char *what, int cond)
{
   printf("%s %s\n", cond ? "ok  " : "FAIL", what);
   if (!cond)
      fails++;
}

static unsigned char *find_mut(unsigned char *doc, const char *key)
{
   const unsigned char *p = bson_find_key(doc, key);
   return p ? work + (p - work) : NULL;
}

/* Channel 1 plays a square wave and direct sound A plays the cartridge at
 * 4096 Hz, while a loop counts as fast as the wait states it set allow.
 *
 *   mov r8, #0x02000000;  mov r10, #0x04000000
 *   WAITCNT = 0x4317;  SOUNDCNT_X = 0x80;  SOUNDCNT_L = 0x1177
 *   SOUNDCNT_H = 0x0B02;  SOUND1CNT_H = 0xF080;  SOUND1CNT_X = 0x8600
 *   DMA1 = wave, 0x040000A0, 0xB6400004;  TM0CNT = 0x0080F000
 *   mov r7, #0
 * 1: add r7, r7, #1;  str r7, [r8];  b 1b
 * wave: */
static const unsigned code_sound[] = {
   0xe3a0001f, 0xe121f000, 0xe59fd064, 0xe3a08402, 0xe3a0a301, 0xe59f005c,
   0xe59f105c, 0xe1c100b0, 0xe3a00080, 0xe1ca08b4, 0xe59f0050, 0xe1ca08b0,
   0xe59f004c, 0xe1ca08b2, 0xe59f0048, 0xe1ca06b2, 0xe3a00c86, 0xe1ca06b4,
   0xe28f0044, 0xe28a10bc, 0xe28a20a0, 0xe59f3030, 0xe881000d, 0xe59f002c,
   0xe58a0100, 0xe3a07000, 0xe2877001, 0xe5887000, 0xeafffffc, 0x03007f00,
   0x00004317, 0x04000204, 0x00001177, 0x00000b02, 0x0000f080, 0xb6400004,
   0x0080f000, 0x7f40c081, 0x10e02090, 0x7f7f8181, 0x00407fc0,
};

#define ROM_PATH   "savestate_test.gba"
#define ROM_SIZE   0x10000
#define RUN_FRAMES 30

static short audio[2][RUN_FRAMES * 4096];
static unsigned audio_len[2];
static unsigned counter[2];
static int rec = -1;

static bool env(unsigned cmd, void *data)
{
   struct retro_variable *v;
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_VARIABLE:
         v = (struct retro_variable*)data;
         v->value = NULL;
         if (!strcmp(v->key, "gpsp_drc"))
            v->value = "disabled";
         else if (!strcmp(v->key, "gpsp_bios"))
            v->value = "builtin";
         else if (!strcmp(v->key, "gpsp_boot_mode"))
            v->value = "game";
         return v->value != NULL;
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

static void video_cb(const void *d, unsigned w, unsigned h, size_t p)
{
   (void)d; (void)w; (void)h; (void)p;
}
static void audio_cb(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t audio_batch_cb(const int16_t *d, size_t f)
{
   if (rec >= 0 && (audio_len[rec] + f * 2) * sizeof(short) <= sizeof(audio[0]))
   {
      memcpy(&audio[rec][audio_len[rec]], d, f * 2 * sizeof(short));
      audio_len[rec] += (unsigned)(f * 2);
   }
   return f;
}
static void poll_cb(void) { }
static int16_t state_cb(unsigned a, unsigned b, unsigned c, unsigned d)
{
   (void)a; (void)b; (void)c; (void)d;
   return 0;
}

static void record(int n)
{
   int i;
   rec = n;
   audio_len[n] = 0;
   for (i = 0; i < RUN_FRAMES; i++)
      retro_run();
   rec = -1;
   memcpy(&counter[n], retro_get_memory_data(RETRO_MEMORY_SYSTEM_RAM), 4);
}

static void check_continuation(size_t sz)
{
   static unsigned char rom[ROM_SIZE];
   struct retro_game_info gi;
   unsigned i, seed = 1, c = 0;
   FILE *f;

   for (i = 0; i < ROM_SIZE; i++)
   {
      seed   = seed * 1103515245u + 12345u;
      rom[i] = (unsigned char)(seed >> 16);
   }
   memset(rom, 0, 0xC0);
   rom[0] = 0x2E; rom[3] = 0xEA;       /* b 0x080000C0 */
   memcpy(rom + 0xA0, "STATETEST   ZZZZ", 16);
   rom[0xB2] = 0x96;
   for (i = 0xA0; i < 0xBD; i++)
      c -= rom[i];
   rom[0xBD] = (unsigned char)(c - 0x19);
   for (i = 0; i < sizeof(code_sound) / 4; i++)
   {
      rom[0xC0 + i * 4 + 0] = (unsigned char)(code_sound[i]);
      rom[0xC0 + i * 4 + 1] = (unsigned char)(code_sound[i] >> 8);
      rom[0xC0 + i * 4 + 2] = (unsigned char)(code_sound[i] >> 16);
      rom[0xC0 + i * 4 + 3] = (unsigned char)(code_sound[i] >> 24);
   }
   f = fopen(ROM_PATH, "wb");
   if (!f || fwrite(rom, 1, ROM_SIZE, f) != ROM_SIZE)
      exit(2);
   fclose(f);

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

   for (i = 0; i < 7; i++)
      retro_run();
   check("state taken in a run", retro_serialize(base, sz));
   record(0);
   retro_reset();   /* back to the power-on wait states */
   check("state loaded after a reset", retro_unserialize(base, sz));
   check("state is the same when taken again",
         retro_serialize(work, sz) && !memcmp(base, work, sz));
   record(1);

   check("the run has sound", audio_len[0] > RUN_FRAMES * 1000);
   check("continued run: same number of samples",
         audio_len[0] == audio_len[1]);
   check("continued run: same first frame of samples",
         !memcmp(audio[0], audio[1], 1000 * sizeof(short)));
   check("continued run: same samples",
         !memcmp(audio[0], audio[1], audio_len[0] * sizeof(short)));
   check("continued run: same wait states", counter[0] == counter[1]);

   retro_unload_game();
   retro_deinit();
   remove(ROM_PATH);
}

/* Element lengths that point past the end of the state */
static void check_bounds(size_t sz)
{
   static const char *keys[] = { "sound", "memory", "zpadding" };
   unsigned i;
   for (i = 0; i < 3; i++)
   {
      char msg[64];
      unsigned char *p;
      memcpy(work, base, sz);
      p = find_mut(work, keys[i]);
      if (!p)
      {
         printf("FAIL %s missing from baseline\n", keys[i]);
         exit(2);
      }
      p[2] = 0xFF;
      p[3] = 0x7F;
      sprintf(msg, "%s longer than the state: rejected", keys[i]);
      check(msg, !gba_load_state(work));
   }
   memcpy(work, base, sz);
   work[sz - 1] = 'X';
   check("state without its end: rejected", !gba_load_state(work));
}

int main(void)
{
   static const char *dmavars[] = {
      "src-addr", "dst-addr", "src-dir", "dst-dir",
      "len", "size", "repeat", "start", "dsc", "irq"
   };
   size_t sz = retro_serialize_size();
   size_t j;
   int ch;

   if (sz > sizeof(base))
   {
      printf("FAIL state buffer too small\n");
      return 2;
   }

   iwram[0x8000] = 0x11;
   gba_save_state(base);

   check("valid state passes memory_check_savestate",
         memory_check_savestate(base));
   check("valid state loads", gba_load_state(base));

   for (ch = 0; ch < 4; ch++)
   {
      char cname[2];
      char msg[96];
      unsigned char *dmadoc, *dmastr, *val;

      cname[0] = (char)('0' + ch);
      cname[1] = 0;

      /* Missing DMA channel document */
      memcpy(work, base, sz);
      dmadoc = find_mut(work, "dma");
      dmastr = dmadoc ? find_mut(dmadoc, cname) : NULL;
      if (!dmastr)
      {
         printf("FAIL dma channel %d missing from baseline\n", ch);
         return 2;
      }
      *(dmastr - 2) = 'X';
      sprintf(msg, "dma %d missing: memory_check_savestate rejects", ch);
      check(msg, !memory_check_savestate(work));

      iwram[0x8000] = 0x5A;
      sprintf(msg, "dma %d missing: gba_load_state rejects", ch);
      check(msg, !gba_load_state(work));
      sprintf(msg, "dma %d missing: live state untouched", ch);
      check(msg, iwram[0x8000] == 0x5A);

      /* Missing required field in DMA channel */
      for (j = 0; j < sizeof(dmavars) / sizeof(dmavars[0]); j++)
      {
         size_t klen = strlen(dmavars[j]);
         memcpy(work, base, sz);
         dmadoc = find_mut(work, "dma");
         dmastr = dmadoc ? find_mut(dmadoc, cname) : NULL;
         val    = dmastr ? find_mut(dmastr, dmavars[j]) : NULL;
         if (!val)
         {
            printf("FAIL dma %d field %s missing from baseline\n",
                  ch, dmavars[j]);
            return 2;
         }
         *(val - (klen + 1)) = 'X';
         sprintf(msg, "dma %d missing %s: rejected", ch, dmavars[j]);
         check(msg, !memory_check_savestate(work));
      }

      /* Wrong BSON type on last DMA field ("irq") */
      memcpy(work, base, sz);
      dmadoc = find_mut(work, "dma");
      dmastr = dmadoc ? find_mut(dmadoc, cname) : NULL;
      val    = dmastr ? find_mut(dmastr, "irq") : NULL;
      if (!val)
      {
         printf("FAIL dma %d irq missing from baseline\n", ch);
         return 2;
      }
      *(val - (strlen("irq") + 2)) = 0x02;
      sprintf(msg, "dma %d wrong type on irq: memory_check_savestate rejects",
            ch);
      check(msg, !memory_check_savestate(work));
      sprintf(msg, "dma %d wrong type on irq: gba_load_state rejects", ch);
      check(msg, !gba_load_state(work));
   }

   check_bounds(sz);
   check_continuation(sz);

   return fails != 0;
}
