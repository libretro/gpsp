/* Test of the slave side of the "mul_poke" serial protocol (serial_proto.c) on
 * its own: a master that sends one packet per frame over a network that can
 * stall, and a model of the slave's game, which sends one per frame too and has
 * a queue of 50 for what it receives. A packet in which either of them said
 * something takes a place there.
 *
 *   make -C tests proto */
#include <stdio.h>
#include <string.h>
#include "common.h"

#define FRAME_CYCLES  280896
#define STEP_CYCLES   960
#define GAME_QUEUE    50
#define FRAMES        18000      /* five minutes */
#define HEADER        0x4d504b31
#define HANDSHAKE     0xB9A0
#define CONNECTED     2

/* What serial_proto.c takes from the rest of the core */
u16 io_registers[512];
u32 netplay_client_id = 1;
int serial_mode;
static unsigned slave_state, slave_packets;

void netpacket_send(uint16_t client_id, const void *buf, size_t len)
{
   (void)client_id; (void)len;
   slave_state = netorder32(((const u32*)buf)[1]) & 0xFFFF;
   slave_packets += netorder32(((const u32*)buf)[1]) >> 31;
}

static void master_says(unsigned state, unsigned number)
{
   u32 pkt[6];
   memset(pkt, 0, sizeof(pkt));
   pkt[0] = netorder32(HEADER);
   pkt[1] = netorder32(state | (number ? 0x80000000u : 0));
   pkt[2] = netorder32(number);
   serialpoke_net_receive(pkt, sizeof(pkt), 0);
}

/* The game reads "reads" packets in each frame. The network stalls for "stall"
 * frames once a minute and then delivers everything at once. What the master
 * sends arrives in the middle of a frame. */
static int run(const char *name, unsigned reads, unsigned stall)
{
   unsigned frame, sent = 0, arrived = 0, got = 0, queued = 0, most = 0;
   unsigned own = 0, sending = 0, cycles;
   unsigned irqs = 0, idle = 0, longest = 0, carry = 0, wrong = 0, lost = 0;
   u32 number = 0;
   int ok;

   serialproto_reset();
   memset(io_registers, 0, sizeof(io_registers));

   /* Handshake */
   write_ioreg(REG_SIOMLT_SEND, HANDSHAKE);
   master_says(1, 0);
   for (frame = 0; frame < 1200; frame++)
      serialpoke_update(STEP_CYCLES);
   master_says(CONNECTED, 0);
   for (frame = 0; frame < 1200 && !serialpoke_update(STEP_CYCLES); frame++);
   write_ioreg(REG_SIOMLT_SEND, 0);
   slave_packets = 0;
   if (slave_state != CONNECTED)
   {
      printf("FAIL %s: no connection\n", name);
      return 1;
   }

   for (frame = 0; frame < FRAMES; frame++)
   {
      sent++;
      own++;
      cycles = 0;
      serialpoke_frame_update();
      for (carry += FRAME_CYCLES; carry >= STEP_CYCLES; carry -= STEP_CYCLES)
      {
         cycles += STEP_CYCLES;
         if (cycles >= FRAME_CYCLES / 2 && frame % 3600 >= stall)
            while (arrived < sent)
               master_says(CONNECTED, ++arrived);
         idle += STEP_CYCLES;
         if (!serialpoke_update(STEP_CYCLES))
            continue;
         if (idle > longest)
            longest = idle;
         idle = 0;
         /* A checksum, then eight words. The first two are the number */
         switch (++irqs % 9)
         {
            case 1:
               sending = (own > 0);
               own    -= sending;
               write_ioreg(REG_SIOMLT_SEND, sending ? 0x1234 : 0);
               break;
            case 2:
               number = (u32)read_ioreg(REG_SIOMULTI0) << 16;
               break;
            case 3:
               number |= read_ioreg(REG_SIOMULTI0);
               break;
            case 0:
               write_ioreg(REG_SIOMLT_SEND, HANDSHAKE);  /* a checksum */
               if (number)
                  wrong += (number != ++got);
               if ((number || sending) && ++queued > most)
                  most = queued;
               break;
         }
      }
      queued = (queued > reads) ? queued - reads : 0;
      lost += (slave_state != CONNECTED);
   }

   ok = !wrong && !lost && most <= GAME_QUEUE && sent - got < 100 &&
        sent - slave_packets < 10 &&
        longest <= 2 * FRAME_CYCLES;
   printf("%s %s: %u and %u of %u packets, %u out of order, at most %u queued, "
         "%u cycles without a transfer%s\n", ok ? "ok  " : "FAIL", name, got,
         slave_packets, sent, wrong, most, longest, lost ? ", lost the connection" : "");
   return !ok;
}

int main(void)
{
   int fails = 0;
   fails += run("reads one per frame", 1, 0);
   fails += run("reads one per frame, stalls of 30 frames", 1, 30);
   fails += run("reads all, stalls of 90 frames", 8, 90);
   printf(fails ? "%d FAILED\n" : "all passed\n", fails);
   return fails != 0;
}
