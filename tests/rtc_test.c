/* RTC regression test: a mock frontend with a controllable calendar
 * clock reads the cartridge RTC bit by bit over GPIO.
 * Usage: rtc_test <cal|sys|nocal|oldstate|crafted|state> */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "libretro.h"

extern unsigned char gpio_regs[3];
void write_gpio(unsigned address, unsigned value);

#define ROM_PATH "rtc_test.gba"

static int with_cal   = 1;
static int rtc_system = 0;
static int held       = 0;
static int fails      = 0;
static struct retro_calendar_time cal_start, cal_now;
static unsigned char st_a[1 << 19], st_b[1 << 19];

static bool RETRO_CALLCONV get_start(struct retro_calendar_time *t)
{
   *t = cal_start;
   return true;
}

static bool RETRO_CALLCONV get_now(struct retro_calendar_time *t)
{
   if (held)
      return false;
   *t = cal_now;
   return true;
}

static bool RETRO_CALLCONV get_zone(struct retro_calendar_zone *z)
{
   (void)z;
   return false;
}

static void log_cb(enum retro_log_level l, const char *f, ...)
{
   (void)l;
   (void)f;
}

static bool env(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_CALENDAR_TIME_INTERFACE:
         {
            struct retro_calendar_time_interface *i =
               (struct retro_calendar_time_interface*)data;
            if (!with_cal)
               return false;
            i->interface_version = 1;
            i->get_start_time    = get_start;
            i->get_current_time  = get_now;
            i->get_zone          = get_zone;
         }
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
         {
            struct retro_variable *v = (struct retro_variable*)data;
            v->value = NULL;
            if (!strcmp(v->key, "gpsp_rtc"))
               v->value = "enabled";
            else if (!strcmp(v->key, "gpsp_bios"))
               v->value = "builtin";
            else if (!strcmp(v->key, "gpsp_drc"))
               v->value = "disabled";
            else if (!strcmp(v->key, "gpsp_rtc_time_source"))
               v->value = rtc_system ? "system" : "deterministic";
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

static void video_cb(const void *d, unsigned w, unsigned h, size_t p)
{
   (void)d; (void)w; (void)h; (void)p;
}
static void audio_cb(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t audio_batch_cb(const int16_t *d, size_t f) { (void)d; return f; }
static void poll_cb(void) { }
static int16_t state_cb(unsigned a, unsigned b, unsigned c, unsigned d)
{
   (void)a; (void)b; (void)c; (void)d;
   return 0;
}

static void write_rom(void)
{
   static unsigned char rom[0x10000];
   unsigned i, c = 0;
   FILE *f;
   /* b . */
   rom[0] = 0xFE; rom[1] = 0xFF; rom[2] = 0xFF; rom[3] = 0xEA;
   memcpy(rom + 0xA0, "RTCTEST     ZZZZ", 16);
   rom[0xB2] = 0x96;
   for (i = 0xA0; i < 0xBD; i++)
      c -= rom[i];
   rom[0xBD] = (unsigned char)(c - 0x19);
   f = fopen(ROM_PATH, "wb");
   if (!f || fwrite(rom, 1, sizeof(rom), f) != sizeof(rom))
      exit(2);
   fclose(f);
}

static unsigned bcd(unsigned v) { return (v >> 4) * 10 + (v & 15); }
static void pins(unsigned v) { write_gpio(0xC4, v); }

/* year, month, day, weekday, hour, minute, second */
static void read_rtc(unsigned out[7])
{
   unsigned long long data = 0;
   unsigned cmd = 0x65;
   int i;
   write_gpio(0xC8, 1);
   write_gpio(0xC6, 7);
   pins(1);
   pins(5);
   for (i = 7; i >= 0; i--)
   {
      unsigned b = ((cmd >> i) & 1) << 1;
      pins(4 | b);
      pins(5 | b);
   }
   write_gpio(0xC6, 5);
   for (i = 0; i < 56; i++)
   {
      pins(4);
      pins(5);
      data |= (unsigned long long)((gpio_regs[0] >> 1) & 1) << i;
   }
   pins(1);
   for (i = 0; i < 7; i++)
      out[i] = bcd((unsigned)(data >> (8 * i)) & (i == 4 ? 0x3F : 0xFF));
}

static void expect(const char *what, unsigned y, unsigned mo, unsigned d,
      unsigned wd, unsigned h, unsigned mi, unsigned s)
{
   unsigned r[7];
   read_rtc(r);
   if (r[0] != y || r[1] != mo || r[2] != d || r[3] != wd ||
       r[4] != h || r[5] != mi || r[6] != s)
   {
      printf("FAIL %-40s got %02u-%02u-%02u w%u %02u:%02u:%02u"
             " want %02u-%02u-%02u w%u %02u:%02u:%02u\n", what,
             r[0], r[1], r[2], r[3], r[4], r[5], r[6],
             y, mo, d, wd, h, mi, s);
      fails++;
   }
   else
      printf("ok   %s\n", what);
}

static void check(const char *what, int cond)
{
   printf("%s %s\n", cond ? "ok  " : "FAIL", what);
   if (!cond)
      fails++;
}

static void boot(void)
{
   struct retro_game_info gi;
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
}

static void shutdown_core(void)
{
   retro_unload_game();
   retro_deinit();
}

static void frames(int n)
{
   while (n--)
      retro_run();
}

static unsigned char *find_key(unsigned char *st, size_t sz, const char *key)
{
   size_t kl = strlen(key) + 1, i;
   for (i = 0; i + kl < sz; i++)
      if (!memcmp(st + i, key, kl))
         return st + i + kl;
   return NULL;
}

static void put32(unsigned char *p, unsigned v)
{
   p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24;
}

int main(int argc, char **argv)
{
   const char *mode = argc > 1 ? argv[1] : "cal";
   size_t sz;
   int i;

   write_rom();
   /* 2026-06-01 12:00:00 UTC (Monday), local UTC+2 */
   cal_start.sec        = 1780315200;
   cal_start.utc_offset = 7200;
   cal_now              = cal_start;

   if (!strcmp(mode, "cal"))
   {
      boot();
      expect("deterministic: start time + offset", 26,6,1,1, 14,0,0);
      frames(600);
      expect("deterministic: 600 frames", 26,6,1,1, 14,0,10);
      retro_reset();
      expect("reset keeps the clock running", 26,6,1,1, 14,0,10);
      /* 40 resets 30 frames apart: 1200 frames, no seconds lost */
      for (i = 0; i < 40; i++)
      {
         frames(30);
         retro_reset();
      }
      expect("reset carries sub-second time", 26,6,1,1, 14,0,30);
      sz = retro_serialize_size();
      retro_serialize(st_a, sz);
      frames(1200);
      retro_unserialize(st_a, sz);
      expect("unserialize restores clock and bias", 26,6,1,1, 14,0,30);
      cal_start.utc_offset = -18000;
      retro_unserialize(st_a, sz);
      expect("state offset wins over frontend's", 26,6,1,1, 14,0,30);
      shutdown_core();
      /* day, month and year rollover, negative offset */
      cal_start.sec        = 1798761599; /* 2026-12-31 23:59:59 UTC */
      cal_start.utc_offset = 0;
      boot();
      frames(60);
      expect("year rollover", 27,1,1,5, 0,0,0);
      shutdown_core();
      cal_start.sec        = 1709251200; /* 2024-03-01 00:00:00 UTC */
      cal_start.utc_offset = -3600;
      boot();
      expect("leap day, negative offset", 24,2,29,4, 23,0,0);
      shutdown_core();
   }
   else if (!strcmp(mode, "sys"))
   {
      rtc_system = 1;
      boot();
      cal_now.sec = cal_start.sec + 3600;
      frames(1);
      expect("system: follows get_current_time", 26,6,1,1, 15,0,0);
      cal_now.sec += 86400;
      frames(1);
      expect("system: one-day jump", 26,6,2,2, 15,0,0);
      held = 1;
      frames(1);
      expect("system held: deterministic clock", 26,6,1,1, 14,0,0);
      held = 0;
      frames(1);
      expect("system released: frontend clock", 26,6,2,2, 15,0,0);
      shutdown_core();
   }
   else if (!strcmp(mode, "nocal"))
   {
      unsigned a[7], b[7];
      with_cal = 0;
      boot();
      frames(600);
      read_rtc(a);
      retro_reset();
      read_rtc(b);
      check("no interface: reset snaps back as before",
            (a[4] * 3600 + a[5] * 60 + a[6]) -
            (b[4] * 3600 + b[5] * 60 + b[6]) >= 9);
      sz = retro_serialize_size();
      retro_serialize(st_a, sz);
      check("no interface: no offset or bias saved",
            !find_key(st_a, sz, "rtc-utc-offset") &&
            !find_key(st_a, sz, "rtc-frame-bias"));
      shutdown_core();
   }
   else if (!strcmp(mode, "oldstate"))
   {
      unsigned r[7];
      with_cal = 0;
      boot();
      sz = retro_serialize_size();
      retro_serialize(st_a, sz);
      shutdown_core();
      with_cal = 1;
      boot();
      check("state without offset loads", retro_unserialize(st_a, sz));
      read_rtc(r);
      check("state without offset: valid date", r[1] >= 1 && r[1] <= 12 &&
            r[2] >= 1 && r[2] <= 31);
      shutdown_core();
   }
   else if (!strcmp(mode, "crafted"))
   {
      unsigned char *p;
      boot();
      sz = retro_serialize_size();
      retro_serialize(st_a, sz);
      p = find_key(st_a, sz, "rtc-utc-offset");
      check("offset key present", p != NULL);
      if (p)
         put32(p, 0x80000000u);
      p = find_key(st_a, sz, "rtc-base-time");
      check("base key present", p != NULL);
      if (p)
      {
         put32(p + 8, 0xFFFFFFFFu);
         put32(p + 16, 0xFFFFFFFFu);
      }
      check("crafted state loads", retro_unserialize(st_a, sz));
      expect("crafted: clamped base, load-time offset", 70,1,1,4, 2,0,0);
      shutdown_core();
   }
   else if (!strcmp(mode, "state"))
   {
      boot();
      frames(10);
      sz = retro_serialize_size();
      memset(st_a, 0x00, sz);
      memset(st_b, 0xAA, sz);
      retro_serialize(st_a, sz);
      retro_serialize(st_b, sz);
      check("serialize writes every byte", !memcmp(st_a, st_b, sz));
      check("state round-trips", retro_unserialize(st_b, sz));
      shutdown_core();
   }
   else
      return 2;

   remove(ROM_PATH);
   return fails != 0;
}
