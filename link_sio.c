/* gameplaySP
 *
 * Copyright (C) 2026 gameplaySP contributors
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


/* The link cable over the frontend's link bus (libretro.h,
 * RETRO_ENVIRONMENT_GET_LINK_INTERFACE), protocol "gba-sio".
 *
 * Time on the cable is the emulated time of this console in CPU cycles. A
 * frame is always FRAME_SPAN cycles, and what the CPU ran past the end of one
 * is what the video counter already owes, so the clock follows from the frame
 * edge. Nothing runs past the grant of the bus: it is an event of the
 * scheduler like any other (link_sio_next_event).
 *
 * All work is done in link_sio_step(), which update_gba() reaches through
 * update_serial(). Register writes only leave a note (ACTION_*) and ask for
 * the next event to be recomputed. */

#include <libretro.h>
#include "common.h"

#define GBA_CLOCK        16777216
#define FRAME_SPAN       280896     /* 228 lines of 1232 cycles */
#define LINE_DRAW        960        /* video_count at the start of a line */
#define MAX_UNITS        4

/* Payload: kind, sender, two zero bytes, two little endian words. It is
 * the one mGBA defined for "gba-sio". */
#define MSG_LEN          12
#define MSG_MODE         1          /* mode, token */
#define MSG_XFER_START   2          /* length in cycles */
#define MSG_XFER_DATA    3          /* the word sent */
#define MSG_LINES        4          /* RCNT bits 0-7, token */
#define MSG_STATE_ACK    5          /* 1: MSG_MODE, 2: MSG_LINES; its token */
#define STATE_TOKEN      0x80000001 /* a cartridge is inserted, generation 1 */

/* As in SIOCNT bits 12-13, or RCNT bits 14-15 shifted down */
#define MODE_NORMAL_8    0
#define MODE_NORMAL_32   1
#define MODE_MULTI       2
#define MODE_UART        3
#define MODE_GPIO        8
#define MODE_JOY         12

#define ACTION_MODE      1
#define ACTION_LINES     2
#define ACTION_START     4

/* How far ahead a console promises to stay silent. An answer can be sent as
 * late as that after its question, so during a transfer it has to fit in the
 * transfer. It is also how often the consoles wait for each other, so it is
 * coarse until there is a transfer, and the first one is stretched to it. */
#define GRAIN_IDLE       4096
#define GRAIN_NORMAL_8   56         /* the shortest transfer is 64 */
#define GRAIN_NORMAL_32  240        /* 256 */
#define GRAIN_MULTI_MAX  512
#define FIRST_XFER_MIN   (GRAIN_IDLE + 512)
#define ACTIVE_HOLD      GBA_CLOCK

#define QUEUE_LEN        32         /* a power of two */

typedef struct
{
  u64 tick;
  u32 from;
  u8  msg[MSG_LEN];
} link_msg;

/* The messages the bus handed out that are due later. They come in the order
 * they land in, are received into their slot and are read from there. */
static link_msg queue[QUEUE_LEN];
static u32 queue_head, queue_count;

static struct retro_link_interface link_if;
static retro_link_port_t *link_port;
static u64 now;            /* derived from frame_edge at each frame */
static u64 grant;          /* the machine may run up to here */

/* Saved, along with the queue */
static u64 frame_edge;     /* start of this frame */
static u64 promise;        /* nothing is sent before this tick */
static u64 active_until;   /* a transfer was seen not long before this */
static u64 start_tick;     /* our word is taken here (xfer_latch) */
static u64 finish_tick;
static u64 word_ready;     /* no word is taken before this */
static u32 self_id, units; /* units is 0 when nothing is plugged in */
static u32 siocnt, rcnt;   /* as the program wrote them */
static u32 actions;
static u32 xfer_active;    /* 1: on our own, 2: with the others */
static u32 xfer_latch;
static u32 xfer_received;  /* a bit for each unit whose word is in */
static u32 xfer_data[MAX_UNITS];
static u32 peer_seen;      /* bits 0-3: mode, bits 4-7: lines */
static u32 peer_mode[MAX_UNITS];
static u32 peer_lines[MAX_UNITS];

static u32 sio_mode(void)
{
  if (rcnt & 0x8000)
    return (rcnt >> 12) & 0xC;
  return (siocnt >> 12) & 3;
}

/* Length of a multiplayer transfer for 2, 3 and 4 units: 18 bits each, and a
 * timeout while there are less than four. */
static const u32 multi_cycles[4][3] =
{
  { 63427, 94884, 125829 },   /*   9600 bps */
  { 16241, 24105,  31457 },   /*  38400 bps */
  { 10998, 16241,  20972 },   /*  57600 bps */
  {  5755,  8376,  10486 }    /* 115200 bps */
};

static u32 multi_column(void)
{
  return (units <= 2) ? 0 : (units - 2);
}

static u32 transfer_cycles(void)
{
  switch (sio_mode())
  {
    case MODE_MULTI:
      return multi_cycles[siocnt & 3][multi_column()];
    case MODE_NORMAL_32:
      return (siocnt & 2) ? 256 : 2048;
    default:
      return (siocnt & 2) ? 64 : 512;
  }
}

static u32 sync_grain(void)
{
  if (units && now < active_until)
  {
    switch (sio_mode())
    {
      case MODE_NORMAL_8:
        return GRAIN_NORMAL_8;
      case MODE_NORMAL_32:
        return GRAIN_NORMAL_32;
      case MODE_MULTI:
      {
        /* The shortest length for this many units: the rate may change */
        u32 grain = multi_cycles[3][multi_column()] / 16;
        return MIN(grain, GRAIN_MULTI_MAX);
      }
    }
  }
  return GRAIN_IDLE;
}

/* Every other unit is known to be in multiplayer mode */
static u32 peers_ready(void)
{
  u32 i;
  for (i = 0; i < units; i++)
    if (i != self_id &&
        (!(peer_seen & (1 << i)) || peer_mode[i] != MODE_MULTI))
      return 0;
  return 1;
}

/* SC, SD, SI and SO (bits 0 to 3) in GPIO mode. SC and SD join all units, our
 * SI is on the others' SO, and a line nobody drives reads high. */
static u32 gpio_lines(void)
{
  u32 i;
  u32 out = (rcnt >> 4) & 0xF;
  u32 in  = 0xF;

  for (i = 0; i < units; i++)
  {
    u32 low;
    if (i == self_id || !(peer_seen & (0x10 << i)))
      continue;
    low = (peer_lines[i] >> 4) & ~peer_lines[i];   /* driven low */
    in &= ~(low & 3);
    if (low & 8)
      in &= ~4;
  }
  return (rcnt & out) | (in & ~out & 0xF);
}

/* Shows the state of the port in SIOCNT and RCNT */
static void refresh_regs(void)
{
  u32 sio  = siocnt & 0x7F7F;     /* all but the start bit */
  u32 rc   = rcnt;
  u32 busy = xfer_active || (actions & ACTION_START);
  u32 idle = busy ? 0 : 1;

  switch (sio_mode())
  {
    case MODE_MULTI:
    {
      u32 ready = peers_ready();
      u32 child = !units || self_id;
      sio = (sio & ~0x7C) | (busy ? 0x80 : 0) | (child << 2) | (ready << 3) |
            (self_id << 4);
      rc  = (rc & ~0xF) | idle | (ready << 1) | (child << 2) | (idle << 3);
      break;
    }

    case MODE_NORMAL_8:
    case MODE_NORMAL_32:
      /* With the clock of the other side, the start bit stays set until the
       * other side starts */
      if (busy || (siocnt & 0x81) == 0x80)
        sio |= 0x80;
      sio = (sio & ~0x74) | (units ? 0 : 4);
      rc  = (rc & ~0xF) | idle | 2 | (sio & 0xC);
      break;

    case MODE_UART:
      sio |= siocnt & 0x80;        /* data length */
      break;

    case MODE_GPIO:
      if (units)
        rc = (rc & ~0xF) | gpio_lines();
      break;
  }

  write_ioreg(REG_SIOCNT, sio);
  write_ioreg(REG_RCNT, rc);
}

static void put_word(u8 *p, u32 v)
{
  p[0] = (u8)v;
  p[1] = (u8)(v >> 8);
  p[2] = (u8)(v >> 16);
  p[3] = (u8)(v >> 24);
}

static void send_msg(u64 tick, unsigned to, u32 kind, u32 a, u32 b)
{
  u8 msg[MSG_LEN];
  if (!units)
    return;
  put_word(&msg[0], kind | (self_id << 8));
  put_word(&msg[4], a);
  put_word(&msg[8], b);
  link_if.send_msg(link_port, MAX(tick, promise), to, msg, sizeof(msg));
}

/* Takes the word this unit sends */
static u32 latch_word(void)
{
  u32 word;
  switch (sio_mode())
  {
    case MODE_NORMAL_8:
      word = read_ioreg(REG_SIODATA8) & 0xFF;
      break;
    case MODE_NORMAL_32:
      word = read_ioreg32(REG_SIODATA32_L);
      break;
    default:
      word = read_ioreg(REG_SIOMLT_SEND);
      break;
  }
  xfer_data[self_id] = word;
  xfer_received     |= 1 << self_id;
  return word;
}

static void start_transfer(void)
{
  u32 mode   = sio_mode();
  u32 cycles = transfer_cycles();

  xfer_latch    = 0;
  xfer_received = 0;

  if (units && !(mode == MODE_MULTI && self_id))
  {
    /* The others may have promised to be silent for GRAIN_IDLE */
    if (now >= active_until)
      cycles = MAX(cycles, FIRST_XFER_MIN);

    start_tick   = MAX(now, promise);
    finish_tick  = start_tick + cycles;
    active_until = now + ACTIVE_HOLD;
    xfer_active  = 2;
    send_msg(start_tick, RETRO_LINK_BROADCAST, MSG_XFER_START, cycles, 0);
    send_msg(start_tick, RETRO_LINK_BROADCAST, MSG_XFER_DATA, latch_word(), 0);
  }
  else
  {
    /* An empty cable still clocks the bits in, all ones */
    finish_tick = now + cycles;
    xfer_active = 1;
  }
}

static void apply_msg(const link_msg *m)
{
  u32 from = m->from;
  u32 a    = bson_read_u32(&m->msg[4]);
  u32 b    = bson_read_u32(&m->msg[8]);

  if (from >= units || from == self_id)
    return;

  switch (m->msg[0])
  {
    case MSG_MODE:
      peer_mode[from] = a & 0xF;
      peer_seen      |= 1 << from;
      send_msg(now, from, MSG_STATE_ACK, 1, b);
      break;

    case MSG_LINES:
      peer_lines[from] = a & 0xFF;
      peer_seen       |= 0x10 << from;
      send_msg(now, from, MSG_STATE_ACK, 2, b);
      break;

    case MSG_XFER_START:
    {
      u32 mode = sio_mode();
      active_until = now + ACTIVE_HOLD;
      /* The first unit has the clock in multiplayer mode, any unit in the
       * normal modes */
      if (xfer_active || mode > MODE_MULTI || peer_mode[from] != mode ||
          (mode == MODE_MULTI && from != 0))
        break;
      xfer_active   = 2;
      xfer_received = 0;
      finish_tick   = m->tick + MAX(a, 1);
      /* The word is taken when the transfer starts, not now */
      xfer_latch    = 1;
      start_tick    = MAX(m->tick, word_ready);
      break;
    }

    case MSG_XFER_DATA:
      active_until = now + ACTIVE_HOLD;
      if (xfer_active == 2)
      {
        xfer_data[from] = a;
        xfer_received  |= 1 << from;
      }
      break;
  }
}

/* Puts what came in into the registers. Returns whether to raise the IRQ. */
static bool finish_transfer(void)
{
  u32 i, word;
  u32 mode     = sio_mode();
  u32 received = (xfer_active == 2) ? xfer_received : 0;

  if (mode == MODE_MULTI)
  {
    for (i = 0; i < MAX_UNITS; i++)
    {
      word = (received & (1 << i)) ? (xfer_data[i] & 0xFFFF) : 0xFFFF;
      write_ioreg(REG_SIOMULTI0 + i, word);
    }
    /* The program loads its next word in the interrupt handler */
    if (units && self_id)
      word_ready = now + sync_grain();
  }
  else
  {
    /* Data goes down the chain; with two units it goes both ways */
    u32 peer = (units == 2) ? (self_id ^ 1) : (self_id - 1);
    word     = (peer < units && (received & (1 << peer))) ? xfer_data[peer]
                                                          : 0xFFFFFFFF;
    if (mode == MODE_NORMAL_8)
      write_ioreg(REG_SIODATA8, word & 0xFF);
    else
    {
      write_ioreg(REG_SIODATA32_L, word & 0xFFFF);
      write_ioreg(REG_SIODATA32_H, word >> 16);
    }
  }

  if (units)
    active_until = now + ACTIVE_HOLD;
  xfer_active = 0;
  xfer_latch  = 0;
  siocnt     &= ~0x80;
  return (siocnt & 0x4000) != 0;
}

/* Receives all the bus hands out, as after each advance */
static void drain_bus(void)
{
  while (queue_count < QUEUE_LEN)
  {
    link_msg *m   = &queue[(queue_head + queue_count) & (QUEUE_LEN - 1)];
    unsigned from = 0;
    uint64_t tick = 0;
    size_t len    = sizeof(m->msg);

    if (link_if.recv_msg(link_port, &tick, &from, m->msg, &len))
    {
      if (len == sizeof(m->msg))
      {
        m->tick = tick;
        m->from = from;
        queue_count++;
      }
    }
    else if (!len || !link_if.recv_msg(link_port, NULL, NULL, NULL, NULL))
      break;    /* no more; what is too long is dropped */
  }
}

static void advance_bus(u64 tick, u64 request)
{
  u64 frame_end = frame_edge + FRAME_SPAN;
  u64 safe      = tick + sync_grain();

  if (safe > promise)
    promise = safe;
  request = MIN(request, promise);
  request = MIN(request, frame_end);
  grant   = link_if.advance(link_port, tick, promise, request, NULL);
  drain_bus();
}

/* Brings the port up to date with the clock. Returns whether to raise the
 * serial IRQ. Past the end of the frame it is left to the next frame, as
 * nothing can be sent then. */
static bool link_sio_step(void)
{
  bool irq      = false;
  u64 frame_end = frame_edge + FRAME_SPAN;
  if (now >= frame_end)
    return false;

  /* The clock may be past the grant by the instruction (or the translated
   * block) that crossed it. What lands on the way is handled before the next
   * advance: that one promises silence for longer, and an answer would come
   * too late. */
  for (;;)
  {
    while (queue_count && queue[queue_head].tick <= now)
    {
      const link_msg *m = &queue[queue_head];
      queue_head = (queue_head + 1) & (QUEUE_LEN - 1);
      queue_count--;
      apply_msg(m);
    }

    if (xfer_latch && now >= start_tick)
    {
      xfer_latch = 0;
      send_msg(start_tick, RETRO_LINK_BROADCAST, MSG_XFER_DATA, latch_word(),
               0);
    }

    if (now < grant)
      break;
    advance_bus(grant, RETRO_LINK_UNBOUNDED);
  }

  if (actions & ACTION_MODE)
    send_msg(now, RETRO_LINK_BROADCAST, MSG_MODE, sio_mode(), STATE_TOKEN);
  if (actions & ACTION_LINES)
    send_msg(now, RETRO_LINK_BROADCAST, MSG_LINES, rcnt & 0xFF, STATE_TOKEN);
  if ((actions & ACTION_START) && !xfer_active)
    start_transfer();
  actions = 0;

  if (xfer_active && now >= finish_tick)
    irq = finish_transfer();

  refresh_regs();
  return irq;
}

/* Reads who is on the cable. It only changes between frames. */
static void update_units(void)
{
  unsigned count = 0;
  int id         = link_if.peers(link_port, &count);

  if (id < 0 || id >= MAX_UNITS || count < 2 || count > MAX_UNITS)
    id = count = 0;
  if ((u32)id == self_id && count == units)
    return;

  self_id       = id;
  units         = count;
  peer_seen     = 0;
  xfer_latch    = 0;
  xfer_received = 0;
  actions      |= ACTION_MODE | ACTION_LINES;
  refresh_regs();
}

static void cancel_transfer(void)
{
  xfer_active = 0;
  xfer_latch  = 0;
  actions    &= ~ACTION_START;
}

/* The program changed SIOCNT or RCNT */
static cpu_alert_type mode_written(u32 old_mode)
{
  if (sio_mode() != old_mode)
  {
    cancel_transfer();
    actions |= ACTION_MODE;
  }
  return actions ? CPU_ALERT_HALT : CPU_ALERT_NONE;
}

cpu_alert_type link_sio_write_siocnt(u16 value)
{
  cpu_alert_type ret;
  u32 mode = sio_mode();
  siocnt   = value & 0x7FFF;
  ret      = mode_written(mode);
  mode     = sio_mode();

  /* The start bit: with our clock, or as the first multiplayer unit (or with
   * nothing plugged in) */
  if ((value & 0x80) && !xfer_active &&
      ((mode <= MODE_NORMAL_32 && (value & 1)) ||
       (mode == MODE_MULTI && (!units || !self_id))))
  {
    actions |= ACTION_START;
    ret      = CPU_ALERT_HALT;
  }
  refresh_regs();
  return ret;
}

cpu_alert_type link_sio_write_rcnt(u16 value)
{
  u32 mode = sio_mode();
  if ((value ^ rcnt) & 0xFF)
    actions |= ACTION_LINES;
  rcnt = value;
  refresh_regs();
  return mode_written(mode);
}

/* Cycles until the port needs to be looked at */
u32 link_sio_next_event(void)
{
  u64 tick = grant;
  if (now >= frame_edge + FRAME_SPAN)
    return ~0U;
  if (actions)
    return 0;
  if (queue_count && queue[queue_head].tick < tick)
    tick = queue[queue_head].tick;
  if (xfer_latch && start_tick < tick)
    tick = start_tick;
  if (xfer_active && finish_tick < tick)
    tick = finish_tick;

  if (tick <= now)
    return 0;
  tick -= now;
  return (tick < ~0U) ? (u32)tick : ~0U;
}

bool link_sio_update(unsigned cycles)
{
  now += cycles;
  return link_sio_step();
}

void link_sio_frame_start(void)
{
  u32 event;
  s32 owed = LINE_DRAW - video_count;

  now   = frame_edge + MAX(owed, 0);
  grant = RETRO_LINK_UNBOUNDED;
  if (link_port)
  {
    advance_bus(frame_edge, RETRO_LINK_UNBOUNDED);
    update_units();
  }

  event          = link_sio_next_event();
  execute_cycles = MIN(execute_cycles, event);
}

void link_sio_frame_end(void)
{
  u64 frame_end = frame_edge + FRAME_SPAN;
  if (link_port)
  {
    /* The last instruction may have crossed the grant as well */
    while (grant < frame_end)
      advance_bus(grant, RETRO_LINK_UNBOUNDED);
    advance_bus(frame_end, frame_end);
  }
  frame_edge = frame_end;
}

/* The port after a reset of the console. The cable, its clock and what is on
 * its way stay as they are. */
void link_sio_reset(void)
{
  cancel_transfer();
  siocnt       = read_ioreg(REG_SIOCNT);
  rcnt         = read_ioreg(REG_RCNT);
  active_until = 0;
  word_ready   = 0;
  actions      = ACTION_MODE | ACTION_LINES;
  refresh_regs();
}

static void forget_link(void)
{
  now         = frame_edge = promise = 0;
  start_tick  = finish_tick = 0;
  self_id     = units = 0;
  queue_head  = queue_count = 0;
  peer_seen   = xfer_received = 0;
  memset(xfer_data, 0, sizeof(xfer_data));
  memset(peer_mode, 0, sizeof(peer_mode));
  memset(peer_lines, 0, sizeof(peer_lines));
  link_sio_reset();
}

bool link_sio_open(bool (*env)(unsigned cmd, void *data))
{
  static const struct retro_link_port_info port =
  {
    0, RETRO_LINK_PROTOCOL_GBA_SIO, "Link Cable", GBA_CLOCK, MAX_UNITS, 0, 0
  };
  static const struct retro_link_port_info *const ports[] = { &port, NULL };

  link_sio_close();
  memset(&link_if, 0, sizeof(link_if));
  link_if.interface_version = RETRO_LINK_INTERFACE_VERSION;
  link_if.ports             = ports;
  if (env(RETRO_ENVIRONMENT_GET_LINK_INTERFACE, &link_if))
    link_port = link_if.attach(port.port, port.protocol_id, port.clock_rate);
  return link_port != NULL;
}

void link_sio_close(void)
{
  if (link_port)
    link_if.detach(link_port);
  link_port = NULL;
  grant     = RETRO_LINK_UNBOUNDED;
  forget_link();
}

/* Savestates: a version, the variables below as little endian words, the
 * number of messages in the queue, and those. */

#define STATE_KEY      "link-sio"
#define STATE_VERSION  1

static u64 *const saved_ticks[] =
{
  &frame_edge, &promise, &active_until, &start_tick, &finish_tick, &word_ready
};

static u32 *const saved_words[] =
{
  &self_id, &units, &siocnt, &rcnt, &actions, &xfer_active, &xfer_latch,
  &xfer_received, &peer_seen,
  &xfer_data[0],  &xfer_data[1],  &xfer_data[2],  &xfer_data[3],
  &peer_mode[0],  &peer_mode[1],  &peer_mode[2],  &peer_mode[3],
  &peer_lines[0], &peer_lines[1], &peer_lines[2], &peer_lines[3]
};

#define SAVED_TICKS    (sizeof(saved_ticks) / sizeof(saved_ticks[0]))
#define SAVED_WORDS    (sizeof(saved_words) / sizeof(saved_words[0]))
#define STATE_MSG      (3 * 4 + MSG_LEN)
#define STATE_FIXED    ((1 + SAVED_TICKS * 2 + SAVED_WORDS + 1) * 4)

unsigned link_sio_write_savestate(u8 *dst)
{
  u32 i;
  u8 *startp = dst;

  if (serial_mode != SERIAL_MODE_LINK_CABLE)
    return 0;

  *dst++ = BSON_TYPE_BIN;
  bson_write_cstring(dst, STATE_KEY);
  bson_write_u32(dst, STATE_FIXED + queue_count * STATE_MSG);
  *dst++ = 0;

  bson_write_u32(dst, STATE_VERSION);
  for (i = 0; i < SAVED_TICKS; i++)
  {
    bson_write_u32(dst, (u32)*saved_ticks[i]);
    bson_write_u32(dst, (u32)(*saved_ticks[i] >> 32));
  }
  for (i = 0; i < SAVED_WORDS; i++)
    bson_write_u32(dst, *saved_words[i]);

  bson_write_u32(dst, queue_count);
  for (i = 0; i < queue_count; i++)
  {
    const link_msg *m = &queue[(queue_head + i) & (QUEUE_LEN - 1)];
    bson_write_u32(dst, (u32)m->tick);
    bson_write_u32(dst, (u32)(m->tick >> 32));
    bson_write_u32(dst, m->from);
    memcpy(dst, m->msg, MSG_LEN);
    dst += MSG_LEN;
  }
  return (unsigned)(dst - startp);
}

/* The field is optional */
bool link_sio_check_savestate(const u8 *src)
{
  u32 size, id, num, count;
  const u8 *words;
  const u8 *p = bson_find_key(src, STATE_KEY);
  if (!p)
    return true;
  if (!bson_contains_key(src, STATE_KEY, BSON_TYPE_BIN))
    return false;

  size = bson_read_u32(p);
  p   += 5;
  if (size < STATE_FIXED || bson_read_u32(p) != STATE_VERSION)
    return false;

  words = p + 4 + SAVED_TICKS * 8;
  id    = bson_read_u32(words);
  num   = bson_read_u32(words + 4);
  count = bson_read_u32(p + STATE_FIXED - 4);
  return count <= QUEUE_LEN && size == STATE_FIXED + count * STATE_MSG &&
         num <= MAX_UNITS && num != 1 && id < MAX(num, 1);
}

bool link_sio_read_savestate(const u8 *src)
{
  u32 i;
  const u8 *p = bson_find_key(src, STATE_KEY);

  if (serial_mode != SERIAL_MODE_LINK_CABLE)
    return true;
  if (!p)
  {
    forget_link();
    return true;
  }

  p += 5 + 4;
  for (i = 0; i < SAVED_TICKS; i++, p += 8)
    *saved_ticks[i] = bson_read_u32(p) | ((u64)bson_read_u32(p + 4) << 32);
  for (i = 0; i < SAVED_WORDS; i++, p += 4)
    *saved_words[i] = bson_read_u32(p);

  queue_head  = 0;
  queue_count = bson_read_u32(p);
  p += 4;
  for (i = 0; i < queue_count; i++, p += STATE_MSG)
  {
    queue[i].tick = bson_read_u32(p) | ((u64)bson_read_u32(p + 4) << 32);
    queue[i].from = bson_read_u32(p + 8);
    memcpy(queue[i].msg, p + 12, MSG_LEN);
  }
  return true;
}
