/* Savestate validation regression test. */
#include <stdio.h>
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

   return fails != 0;
}
