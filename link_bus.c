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

#include "common.h"
#include "link_bus.h"

#define LINE_DRAW  960              /* video_count at the start of a line */

link_bus_state link_bus;

/* Receives all the bus hands out, as after each advance */
static void drain_bus(void)
{
  link_bus.more = 0;
  while (link_bus.queue_count < LINK_QUEUE_LEN)
  {
    link_msg *m   = link_bus_queued(link_bus.queue_count);
    unsigned from = 0;
    uint64_t tick = 0;
    size_t len    = sizeof(m->msg);

    if (link_bus.iface.recv_msg(link_bus.port, &tick, &from, m->msg, &len))
    {
      memset(&m->msg[len], 0, sizeof(m->msg) - len);
      m->tick = tick;
      m->from = from;
      link_bus.queue_count++;
    }
    /* No more, or one that is too long, which is dropped */
    else if (!len ||
             !link_bus.iface.recv_msg(link_bus.port, NULL, NULL, NULL, NULL))
      return;
  }
  link_bus.more = 1;
}

static void advance_bus(u64 tick, u64 request, u32 grain)
{
  link_bus.promise = MAX(link_bus.promise, tick + grain);
  request          = MIN(request, link_bus.promise);
  request          = MIN(request, link_bus.frame_edge + LINK_FRAME_SPAN);
  link_bus.grant   = link_bus.iface.advance(link_bus.port, tick,
                       link_bus.promise, request, NULL);
  drain_bus();
}

/* Asks to run past the grant. The clock may be past it already by the
 * instruction (or the translated block) that crossed it. */
void link_bus_advance(u32 grain)
{
  advance_bus(link_bus.grant, RETRO_LINK_UNBOUNDED, grain);
}

void link_bus_frame_start(u32 grain)
{
  s32 owed       = LINE_DRAW - video_count;
  link_bus.now   = link_bus.frame_edge + MAX(owed, 0);
  link_bus.grant = RETRO_LINK_UNBOUNDED;
  if (link_bus.port)
    advance_bus(link_bus.frame_edge, RETRO_LINK_UNBOUNDED, grain);
}

void link_bus_frame_end(u32 grain)
{
  u64 frame_end = link_bus.frame_edge + LINK_FRAME_SPAN;
  if (link_bus.port)
  {
    /* The last instruction may have crossed the grant as well */
    while (link_bus.grant < frame_end)
      link_bus_advance(grain);
    advance_bus(frame_end, frame_end, grain);
  }
  link_bus.frame_edge = frame_end;
}

/* The number of units on the bus, 0 when there is no other. It only changes
 * between frames. */
u32 link_bus_units(u32 *self_id)
{
  unsigned count = 0;
  int id         = -1;
  if (link_bus.port)
    id = link_bus.iface.peers(link_bus.port, &count);
  if (id < 0 || count < 2)
    id = count = 0;
  *self_id = id;
  return count;
}

/* The message is on its way at the tick given, or as soon after it as the
 * promise allows */
void link_bus_send(u64 tick, unsigned to, const void *msg, size_t len)
{
  link_bus.iface.send_msg(link_bus.port, MAX(tick, link_bus.promise), to,
                          msg, len);
}

/* Takes the next message that is due, NULL if there is none. It is valid
 * until the next call here or to link_bus_advance(). */
const link_msg *link_bus_next(void)
{
  const link_msg *m = link_bus_queued(0);
  if (link_bus.more)
    drain_bus();
  if (!link_bus.queue_count || m->tick > link_bus.now)
    return NULL;
  link_bus.queue_head = (link_bus.queue_head + 1) & (LINK_QUEUE_LEN - 1);
  link_bus.queue_count--;
  return m;
}

/* Cycles until the tick given, or an earlier event of the bus */
u32 link_bus_until(u64 tick)
{
  if (link_bus_frame_over())
    return ~0U;
  tick = MIN(tick, link_bus.grant);
  if (link_bus.queue_count)
    tick = MIN(tick, link_bus_queued(0)->tick);
  if (tick <= link_bus.now)
    return 0;
  tick -= link_bus.now;
  return (tick < ~0U) ? (u32)tick : ~0U;
}

void link_bus_forget(void)
{
  link_bus.now        = link_bus.frame_edge  = link_bus.promise = 0;
  link_bus.queue_head = link_bus.queue_count = link_bus.more    = 0;
}

bool link_bus_open(bool (*env)(unsigned cmd, void *data),
                   const struct retro_link_port_info *info)
{
  const struct retro_link_port_info *ports[2];
  ports[0] = info;
  ports[1] = NULL;

  memset(&link_bus.iface, 0, sizeof(link_bus.iface));
  link_bus.iface.interface_version = RETRO_LINK_INTERFACE_VERSION;
  link_bus.iface.ports             = ports;
  if (env(RETRO_ENVIRONMENT_GET_LINK_INTERFACE, &link_bus.iface))
    link_bus.port = link_bus.iface.attach(info->port, info->protocol_id,
                                          info->clock_rate);
  link_bus.iface.ports = NULL;
  return link_bus.port != NULL;
}

void link_bus_close(void)
{
  if (link_bus.port)
    link_bus.iface.detach(link_bus.port);
  link_bus.port  = NULL;
  link_bus.grant = RETRO_LINK_UNBOUNDED;
  link_bus_forget();
}

u8 *link_bus_write_queue(u8 *dst, u32 len)
{
  u32 i;
  for (i = 0; i < link_bus.queue_count; i++)
  {
    const link_msg *m = link_bus_queued(i);
    bson_write_u32(dst, (u32)m->tick);
    bson_write_u32(dst, (u32)(m->tick >> 32));
    bson_write_u32(dst, m->from);
    memcpy(dst, m->msg, len);
    dst += len;
  }
  return dst;
}

/* The count is at most LINK_QUEUE_LEN */
void link_bus_read_queue(const u8 *src, u32 count, u32 len)
{
  u32 i;
  link_bus.queue_head  = 0;
  link_bus.queue_count = count;
  link_bus.more        = 0;
  for (i = 0; i < count; i++, src += 12 + len)
  {
    link_msg *m = &link_bus.queue[i];
    m->tick = bson_read_u32(src) | ((u64)bson_read_u32(src + 4) << 32);
    m->from = bson_read_u32(src + 8);
    memcpy(m->msg, src + 12, len);
    memset(&m->msg[len], 0, sizeof(m->msg) - len);
  }
}
