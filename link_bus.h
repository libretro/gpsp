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

/* One port on the frontend's link bus (libretro.h,
 * RETRO_ENVIRONMENT_GET_LINK_INTERFACE), as the link cable and the wireless
 * adapter use it. A console has one of them plugged in, so there is one.
 *
 * Time on the bus is the emulated time of this console in CPU cycles. A frame
 * is always LINK_FRAME_SPAN cycles, and what the CPU ran past the end of one
 * is what the video counter already owes, so the clock follows from the frame
 * edge. Nothing runs past the grant of the bus: it is an event of the
 * scheduler like any other (link_bus_until). */

#ifndef LINK_BUS_H
#define LINK_BUS_H

#include <libretro.h>

#define LINK_CLOCK       16777216
#define LINK_FRAME_SPAN  280896     /* 228 lines of 1232 cycles */
#define LINK_MSG_MAX     104
#define LINK_QUEUE_LEN   32         /* a power of two */

typedef struct
{
  u64 tick;
  u32 from;
  u8  msg[LINK_MSG_MAX];            /* zeros after the end */
} link_msg;

typedef struct
{
  struct retro_link_interface iface;
  retro_link_port_t *port;          /* NULL: there is no bus */
  u64 now;                          /* derived from frame_edge at each frame */
  u64 grant;                        /* the machine may run up to here */
  u32 more;                         /* the queue was too short for all */

  /* Saved by the drivers: */
  u64 frame_edge;                   /* start of this frame */
  u64 promise;                      /* nothing is sent before this tick */

  /* The messages the bus handed out that are due later. They come in the
   * order they land in, are received into their slot and are read there. */
  u32 queue_head, queue_count;
  link_msg queue[LINK_QUEUE_LEN];
} link_bus_state;

extern link_bus_state link_bus;

/* The n-th message in the queue (0 is the first due) */
#define link_bus_queued(n) \
  (&link_bus.queue[(link_bus.queue_head + (n)) & (LINK_QUEUE_LEN - 1)])

/* Past the end of the frame all is left to the next one */
#define link_bus_frame_over() \
  (link_bus.now >= link_bus.frame_edge + LINK_FRAME_SPAN)

bool link_bus_open(bool (*env)(unsigned cmd, void *data),
                   const struct retro_link_port_info *info);
void link_bus_close(void);
void link_bus_forget(void);

/* The grain is how long the port promises to be silent at each advance, and
 * how far it asks to run */
void link_bus_frame_start(u32 grain);
void link_bus_frame_end(u32 grain);
void link_bus_advance(u32 grain);

u32 link_bus_units(u32 *self_id);
void link_bus_send(u64 tick, unsigned to, const void *msg, size_t len);
const link_msg *link_bus_next(void);
u32 link_bus_until(u64 tick);

/* The queue in a savestate: tick, sender and the first len bytes of each */
#define link_bus_queue_size(count, len)  ((count) * (12 + (len)))
u8 *link_bus_write_queue(u8 *dst, u32 len);
void link_bus_read_queue(const u8 *src, u32 count, u32 len);

#endif
