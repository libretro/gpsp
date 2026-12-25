/* Link cable test: two to four consoles, each in a process of its own, joined
 * by a small link bus over pipes that also checks the rules of
 * RETRO_ENVIRONMENT_GET_LINK_INTERFACE. They run a program that uses every
 * mode of the port and checks each word it gets.
 *
 *   make -C tests link      (takes HAVE_DYNAREC, CPU_ARCH, TEST_CC and
 *                            TEST_RUN as the cpu test does) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "libretro.h"
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <process.h>
#else
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

typedef unsigned int u32;

#define ROM_PATH    "link_test.gba"
#define ROM_SIZE    0x10000
#define MAX_UNITS   4
#define RUN_FRAMES  60
#define FRAME_SPAN  280896
#define MAX_QUEUED  1024

/* Every unit runs this. In round n unit u sends 0x100 + n * 16 + u, so each
 * knows what it has to receive. At 0x02000000 it keeps the number of wrong
 * words and the number of rounds. "units" is set below.
 *
 *   multiplayer, 115200 bps, 50 rounds: waits until SIOCNT says that all are
 *     ready and it has an id; the first unit starts each round, the others
 *     wait for the busy bit. All four words are checked, with 0xFFFF for the
 *     units that are not there
 *   normal mode, 2 MHz, 50 rounds of 32 bits and 50 of 8 bits: the first unit
 *     has the clock; each word comes from the unit before
 *   general purpose, 10 rounds: the first unit drives SD low and high */
static const u32 code_link[] = {
   0xe3a0001f, 0xe121f000, 0xe59fd210, 0xe59f8210, 0xe3a09402, 0xe3a04000,
   0xe3a05000, 0xe3a00000, 0xe1c803b4, 0xe59f01fc, 0xe1c802b8, 0xe1d802b8,
   0xe3100008, 0x0afffffc, 0xe2001034, 0xe3510004, 0x0afffff9, 0xe1a06220,
   0xe2066003, 0xe3a00901, 0xeb00006a, 0xe3a07000, 0xe1a00006, 0xeb000062,
   0xe1c802ba, 0xe3560000, 0x1a000003, 0xe3a00b01, 0xeb000062, 0xe59f01b0,
   0xe1c802b8, 0xe1d802b8, 0xe3100080, 0x1a000001, 0xe3560000, 0x1afffffa,
   0xe1d802b8, 0xe3100080, 0x1afffffc, 0xe3a0a000, 0xe1a0000a, 0xeb000050,
   0xe59f116c, 0xe15a0001, 0x259f0178, 0xe2881020, 0xe081108a, 0xe1d110b0,
   0xe1500001, 0x12844001, 0xe28aa001, 0xe35a0004, 0x1afffff2, 0xeb00004c,
   0xe3570032, 0x1affffdd, 0xe3a0ba01, 0xe38b0002, 0xe3560000, 0x03800001,
   0xe1c802b8, 0xe3a00901, 0xeb000040, 0xe3a07000, 0xe1a00006, 0xeb000038,
   0xe1800880, 0xe31b0a01, 0x15880020, 0x01c802ba, 0xe3560000, 0x1a000001,
   0xe3a00b01, 0xeb000035, 0xe1d802b8, 0xe3800080, 0xe1c802b8, 0xe1d802b8,
   0xe3100080, 0x1afffffc, 0xe3560000, 0x12460001, 0x03a00001, 0xeb000026,
   0xe1800880, 0xe59f10c0, 0xe0811106, 0xe2411003, 0xe3510002, 0x33e00000,
   0xe31b0a01, 0x15981020, 0x01d812ba, 0x020000ff, 0xe1500001, 0x12844001,
   0xeb000021, 0xe3570032, 0x1affffdc, 0xe25bba01, 0x0affffd3, 0xe3a00901,
   0xeb000018, 0xe3a07000, 0xe3a00902, 0xe3560000, 0x03800020, 0xe3170001,
   0x13800002, 0xe1c803b4, 0xe3a00901, 0xeb00000f, 0xe1d803b4, 0xe1a000a0,
   0xe0200007, 0xe3100001, 0x12844001, 0xe3a00901, 0xeb000008, 0xeb00000a,
   0xe357000a, 0x1affffed, 0xeaffff8b, 0xe1a01207, 0xe0811000, 0xe2811c01,
   0xe1a00001, 0xe12fff1e, 0xe2500010, 0x8afffffd, 0xe12fff1e, 0xe2877001,
   0xe2855001, 0xe88900f0, 0xe12fff1e, 0x00000002, 0x03007f00, 0x04000100,
   0x00002003, 0x00002083, 0x0000ffff,
};
#define UNITS_WORD  0x00000002  /* the last word before the literals */

/* A multiplayer transfer with nothing plugged in ends, with all ones.
 *
 *   mov r8, #0x02000000;  ldr r9, =0x04000100
 *   RCNT = 0;  SIOCNT = 0x2003;  SIOMULTI0-3 = 0;  SIOCNT = 0x2083
 * 1: ldrh r0, [r9, #0x28];  tst r0, #0x80;  bne 1b
 *   str r0, [r8, #4];  ldr r0, [r9, #0x20];  str r0, [r8]
 * 2: b 2b */
static const u32 code_unplugged[] = {
   0xe3a08402, 0xe59f903c, 0xe3a00000, 0xe1c903b4, 0xe59f0034, 0xe1c902b8,
   0xe3a00000, 0xe5890020, 0xe5890024, 0xe59f0024, 0xe1c902b8, 0xe1d902b8,
   0xe3100080, 0x1afffffc, 0xe5880004, 0xe5990020, 0xe5880000, 0xeafffffe,
   0x04000100, 0x00002003, 0x00002083,
};

/* The bus of one console. Each pair of consoles has two pipes, which carry
 * promises and messages in the order they are made. */

struct packet
{
   uint64_t tick;             /* the promise, or the stamp of the message */
   u32 len;                   /* 0: a promise */
   unsigned char msg[20];
};

struct queued
{
   struct packet p;
   unsigned from;
};

static int rfd[MAX_UNITS], wfd[MAX_UNITS];
static uint64_t peer_promise[MAX_UNITS];
static struct queued queue[MAX_QUEUED];
static unsigned queued;
static unsigned units, self;
static uint64_t promise, local_tick, grant;
static int attached, in_run, use_drc, plugged;
static int broken;            /* a rule of the interface was broken */

#define RULE(cond) \
   do { if (!(cond)) { printf("unit %u broke: %s\n", self, #cond); \
      broken = 1; } } while (0)

static void write_packet(unsigned to, const struct packet *p)
{
   if (write(wfd[to], p, sizeof(*p)) != (int)sizeof(*p))
      exit(3);
}

static void read_packet(unsigned from)
{
   struct packet p;
   unsigned n = 0;
   while (n < sizeof(p))
   {
      int r = (int)read(rfd[from], (char*)&p + n, (unsigned)(sizeof(p) - n));
      if (r <= 0)
         exit(3);
      n += r;
   }
   if (!p.len)
      peer_promise[from] = p.tick;
   else if (queued == MAX_QUEUED)
      exit(3);
   else
   {
      /* By landing tick, then sender, then in the order sent */
      unsigned i = queued++;
      for (; i && (queue[i - 1].p.tick > p.tick ||
               (queue[i - 1].p.tick == p.tick && queue[i - 1].from > from)); i--)
         queue[i] = queue[i - 1];
      queue[i].p    = p;
      queue[i].from = from;
   }
}

static retro_link_port_t *bus_attach(unsigned port, const char *protocol,
      uint64_t rate)
{
   RULE(port == 0 && rate == 16777216 && !strcmp(protocol, "gba-sio"));
   attached = 1;
   return (retro_link_port_t*)&attached;
}

static void bus_detach(retro_link_port_t *port)
{
   (void)port;
   attached = 0;
}

static int bus_peers(retro_link_port_t *port, unsigned *count)
{
   (void)port;
   if (count)
      *count = units;
   return (int)self;
}

static bool bus_send(retro_link_port_t *port, uint64_t tick, unsigned to,
      const void *buf, size_t len)
{
   struct packet p;
   unsigned i;
   (void)port;
   RULE(in_run && len && len <= sizeof(p.msg));
   RULE(tick >= promise && tick >= local_tick);
   memset(&p, 0, sizeof(p));
   p.tick = tick;
   p.len  = (u32)len;
   memcpy(p.msg, buf, len);
   for (i = 0; i < units; i++)
      if (i != self && (to == RETRO_LINK_BROADCAST || to == i))
         write_packet(i, &p);
   return true;
}

static bool bus_recv(retro_link_port_t *port, uint64_t *tick, unsigned *from,
      void *buf, size_t *len)
{
   (void)port;
   RULE(in_run);
   if (!queued || queue[0].p.tick >= grant || (buf && *len < queue[0].p.len))
   {
      if (len)
         *len = (queued && queue[0].p.tick < grant) ? queue[0].p.len : 0;
      return false;
   }
   if (tick)
      *tick = queue[0].p.tick;
   if (from)
      *from = queue[0].from;
   if (buf)
   {
      *len = queue[0].p.len;
      memcpy(buf, queue[0].p.msg, *len);
   }
   queued--;
   memmove(&queue[0], &queue[1], queued * sizeof(queue[0]));
   return true;
}

static uint64_t bus_advance(retro_link_port_t *port, uint64_t local,
      uint64_t safe, uint64_t request, uint32_t *wake)
{
   struct packet p;
   unsigned i;
   (void)port;
   if (wake)
      *wake = RETRO_LINK_WAKE_NONE;
   RULE(in_run && local >= local_tick && local <= grant);
   RULE(safe >= promise && safe >= local && request <= safe);
   for (i = queued; i--;)
      RULE(queue[i].p.tick >= grant);     /* all was received */

   local_tick = local;
   promise    = safe;
   memset(&p, 0, sizeof(p));
   p.tick     = safe;
   for (i = 0; i < units; i++)
      if (i != self)
         write_packet(i, &p);
   if (request > grant)
      grant = request;
   for (i = 0; i < units; i++)
      while (i != self && peer_promise[i] < grant)
         read_packet(i);
   return grant;
}

static bool env(unsigned cmd, void *data)
{
   struct retro_variable *v;
   struct retro_link_interface *link;
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_LINK_INTERFACE:
         link = (struct retro_link_interface*)data;
         if (!plugged)
            return false;
         link->attach   = bus_attach;
         link->detach   = bus_detach;
         link->peers    = bus_peers;
         link->send_msg = bus_send;
         link->recv_msg = bus_recv;
         link->advance  = bus_advance;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
         v = (struct retro_variable*)data;
         v->value = NULL;
         if (!strcmp(v->key, "gpsp_drc"))
            v->value = use_drc ? "enabled" : "disabled";
         else if (!strcmp(v->key, "gpsp_bios"))
            v->value = "builtin";
         else if (!strcmp(v->key, "gpsp_boot_mode"))
            v->value = "game";
         else if (!strcmp(v->key, "gpsp_serial"))
            v->value = plugged ? "auto" : "cable";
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
static size_t audio_batch_cb(const int16_t *d, size_t f) { (void)d; return f; }
static void poll_cb(void) { }
static int16_t state_cb(unsigned a, unsigned b, unsigned c, unsigned d)
{
   (void)a; (void)b; (void)c; (void)d;
   return 0;
}

static void write_rom(const u32 *code, unsigned words)
{
   static unsigned char rom[ROM_SIZE];
   unsigned i, c = 0;
   FILE *f;
   memset(rom, 0, sizeof(rom));
   rom[0] = 0x2E; rom[3] = 0xEA;       /* b 0x080000C0 */
   memcpy(rom + 0xA0, "LINKTEST    ZZZZ", 16);
   rom[0xB2] = 0x96;
   for (i = 0xA0; i < 0xBD; i++)
      c -= rom[i];
   rom[0xBD] = (unsigned char)(c - 0x19);
   for (i = 0; i < words; i++)
   {
      u32 w = (code == code_link && code[i] == UNITS_WORD) ? units : code[i];
      rom[0xC0 + i * 4 + 0] = (unsigned char)(w);
      rom[0xC0 + i * 4 + 1] = (unsigned char)(w >> 8);
      rom[0xC0 + i * 4 + 2] = (unsigned char)(w >> 16);
      rom[0xC0 + i * 4 + 3] = (unsigned char)(w >> 24);
   }
   f = fopen(ROM_PATH, "wb");
   if (!f || fwrite(rom, 1, ROM_SIZE, f) != ROM_SIZE)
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

/* One console. A state is loaded back after a reset every few frames, which
 * must not be noticed on the cable. */
static int console(void)
{
   static unsigned char state[2][1 << 19];
   struct retro_game_info gi;
   size_t sz = retro_serialize_size();
   unsigned i;
   int ok;

   memset(&gi, 0, sizeof(gi));
   gi.path = ROM_PATH;
   retro_set_environment(env);
   retro_set_video_refresh(video_cb);
   retro_set_audio_sample(audio_cb);
   retro_set_audio_sample_batch(audio_batch_cb);
   retro_set_input_poll(poll_cb);
   retro_set_input_state(state_cb);
   retro_init();
   if (sz > sizeof(state[0]) || !retro_load_game(&gi))
      return 2;
   RULE(attached == plugged);

   for (i = 0; i < RUN_FRAMES; i++)
   {
      in_run = 1;
      retro_run();
      in_run = 0;
      RULE(!plugged || (local_tick == (uint64_t)(i + 1) * FRAME_SPAN));
      if (i % 5 == self)
      {
         retro_serialize(state[0], sz);
         retro_reset();
         if (!retro_unserialize(state[0], sz) ||
             !retro_serialize(state[1], sz) || memcmp(state[0], state[1], sz))
         {
            printf("unit %u: a loaded state is not the saved one\n", self);
            broken = 1;
         }
      }
   }

   if (plugged)
   {
      struct packet p;
      ok = (ram_word(0) == 0 && ram_word(1) > 200);
      memset(&p, 0, sizeof(p));
      p.tick = (uint64_t)-1;           /* the others may finish */
      for (i = 0; i < units; i++)
         if (i != self)
            write_packet(i, &p);
   }
   else
      ok = (ram_word(0) == 0xFFFFFFFF && ram_word(1) == 0x200F);
   printf("%s %u units, unit %u (%s): %08x %08x\n",
         (ok && !broken) ? "ok  " : "FAIL", units, self,
         use_drc ? "dynarec" : "interpreter", ram_word(0), ram_word(1));
   fflush(stdout);
   retro_unload_game();
   retro_deinit();
   return !(ok && !broken);
}

/* Starts the consoles and waits for them. Returns how many failed. */
static int run(const char *self_path)
{
   int fds[MAX_UNITS][MAX_UNITS][2];   /* from, to, ends */
   intptr_t pid[MAX_UNITS];
   unsigned i, j;
   int fails = 0;

   fflush(stdout);
   for (i = 0; i < units; i++)
      for (j = 0; j < units; j++)
         if (i != j &&
#ifdef _WIN32
               _pipe(fds[i][j], 1 << 18, _O_BINARY)
#else
               pipe(fds[i][j])
#endif
            )
            exit(2);

   for (i = 0; i < units; i++)
   {
#ifdef _WIN32
      char args[3 + 2 * MAX_UNITS][16];
      const char *argv[5 + 2 * MAX_UNITS];
      sprintf(args[0], "%u", units);
      sprintf(args[1], "%u", i);
      sprintf(args[2], "%d", use_drc | (plugged << 1));
      for (j = 0; j < MAX_UNITS; j++)
      {
         int used = (j < units && j != i);
         sprintf(args[3 + j * 2], "%d", used ? fds[j][i][0] : 0);
         sprintf(args[4 + j * 2], "%d", used ? fds[i][j][1] : 0);
      }
      argv[0] = self_path;
      for (j = 0; j < 3 + 2 * MAX_UNITS; j++)
         argv[1 + j] = args[j];
      argv[4 + 2 * MAX_UNITS] = NULL;
      pid[i] = _spawnv(_P_NOWAIT, self_path, argv);
#else
      (void)self_path;
      pid[i] = fork();
      if (!pid[i])
      {
         self = i;
         for (j = 0; j < units; j++)
            if (j != i)
            {
               rfd[j] = fds[j][i][0];
               wfd[j] = fds[i][j][1];
            }
         signal(SIGPIPE, SIG_IGN);     /* a console that ended first */
         alarm(300);
         exit(console());
      }
#endif
      if (pid[i] < 0)
         exit(2);
   }

   for (i = 0; i < units; i++)
   {
      int status = 1;
#ifdef _WIN32
      _cwait(&status, pid[i], 0);
#else
      waitpid((pid_t)pid[i], &status, 0);
#endif
      if (status)
      {
         printf("FAIL %u units, unit %u: status %x\n", units, i, status);
         fails++;
      }
   }
   for (i = 0; i < units; i++)
      for (j = 0; j < units; j++)
         if (i != j)
         {
            close(fds[i][j][0]);
            close(fds[i][j][1]);
         }
   return fails;
}

int main(int argc, char **argv)
{
   int fails = 0, drc = 0;
#ifdef _WIN32
   if (argc == 4 + 2 * MAX_UNITS)
   {
      unsigned j;
      units   = (unsigned)atoi(argv[1]);
      self    = (unsigned)atoi(argv[2]);
      use_drc = atoi(argv[3]) & 1;
      plugged = atoi(argv[3]) >> 1;
      for (j = 0; j < MAX_UNITS; j++)
      {
         rfd[j] = atoi(argv[4 + j * 2]);
         wfd[j] = atoi(argv[5 + j * 2]);
      }
      return console();
   }
#endif
   (void)argc;
#ifdef HAVE_DYNAREC
   for (; drc < 2; drc++)
#endif
   {
      use_drc = drc;
      plugged = 0;
      units   = 1;
      write_rom(code_unplugged, sizeof(code_unplugged) / 4);
      fails  += run(argv[0]);
      plugged = 1;
      for (units = 2; units <= MAX_UNITS; units++)
      {
         write_rom(code_link, sizeof(code_link) / 4);
         fails += run(argv[0]);
      }
   }
   remove(ROM_PATH);
   printf(fails ? "%d FAILED\n" : "all passed\n", fails);
   return fails != 0;
}
