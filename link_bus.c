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

#include <string.h>
#include "link_bus.h"

static void link_bus_handle_wake(struct link_bus_state *st,
      uint32_t wake_flags, link_bus_topo_cb_t topo_cb, void *ctx)
{
   if (wake_flags & RETRO_LINK_WAKE_DETACHED)
   {
      st->grant      = RETRO_LINK_UNBOUNDED;
      st->self_id    = -1;
      st->peers      = 0;
      st->held_count = 0;
      if (topo_cb)
         topo_cb(ctx, st->self_id, st->peers, true);
      return;
   }

   if (wake_flags & RETRO_LINK_WAKE_TOPOLOGY)
   {
      unsigned count = 0;
      int id = -1;
      if (st->iface.peers && st->handle)
         id = st->iface.peers(st->handle, &count);
      if (id < 0)
      {
         st->self_id = -1;
         st->peers   = 0;
      }
      else
      {
         st->self_id = id;
         st->peers   = count;
      }
      if (topo_cb)
         topo_cb(ctx, st->self_id, st->peers, false);
   }
}

static uint64_t link_bus_clamp_stamp(const struct link_bus_state *st,
      uint64_t stamp)
{
   if (stamp < st->published_safe_until)
      stamp = st->published_safe_until;
   if (st->reported_local_known && stamp < st->reported_local)
      stamp = st->reported_local;
   return stamp;
}

static void link_bus_flush_held(struct link_bus_state *st)
{
   size_t i;
   if (!st->attached || !st->handle || !st->iface.send_msg)
   {
      st->held_count = 0;
      return;
   }
   for (i = 0; i < st->held_count; i++)
   {
      uint64_t stamp = link_bus_clamp_stamp(st, st->held[i].stamp);
      const void *buf = st->held[i].len > 0 ? st->held[i].msg : NULL;
      st->iface.send_msg(st->handle, stamp, st->held[i].to,
            buf, st->held[i].len);
   }
   st->held_count = 0;
}

void link_bus_init(struct link_bus_state *st)
{
   if (!st)
      return;
   memset(st, 0, sizeof(*st));
   st->frame_phase = LINK_PHASE_AT_EDGE;
   st->grant       = RETRO_LINK_UNBOUNDED;
   st->self_id     = -1;
}

bool link_bus_open(struct link_bus_state *st, retro_environment_t env_cb,
      const struct retro_link_port_info *port_info)
{
   size_t len;
   if (!st || !env_cb || !port_info || !port_info->protocol_id ||
       port_info->clock_rate == 0)
      return false;
   len = strlen(port_info->protocol_id);
   if (len >= sizeof(st->protocol_buf))
      return false;

   if (st->attached)
      link_bus_close(st);
   link_bus_init(st);

   st->port_info = *port_info;
   memcpy(st->protocol_buf, port_info->protocol_id, len + 1);
   st->port_info.protocol_id = st->protocol_buf;
   if (port_info->desc)
   {
      len = strlen(port_info->desc);
      if (len >= sizeof(st->desc_buf))
         len = sizeof(st->desc_buf) - 1;
      memcpy(st->desc_buf, port_info->desc, len);
      st->desc_buf[len] = '\0';
      st->port_info.desc = st->desc_buf;
   }
   st->port_list[0] = &st->port_info;
   st->port_list[1] = NULL;

   st->iface.interface_version = RETRO_LINK_INTERFACE_VERSION;
   st->iface.ports             = st->port_list;
   st->iface.flags             = 0;

   if (!env_cb(RETRO_ENVIRONMENT_GET_LINK_INTERFACE, &st->iface))
   {
      memset(&st->iface, 0, sizeof(st->iface));
      return false;
   }

   if (st->iface.interface_version < 1 ||
       !st->iface.attach || !st->iface.detach || !st->iface.peers ||
       !st->iface.send_msg || !st->iface.recv_msg || !st->iface.advance)
   {
      memset(&st->iface, 0, sizeof(st->iface));
      return false;
   }

   st->handle = st->iface.attach(st->port_info.port,
         st->port_info.protocol_id, st->port_info.clock_rate);
   if (!st->handle)
   {
      memset(&st->iface, 0, sizeof(st->iface));
      return false;
   }

   st->attached = true;
   return true;
}

void link_bus_close(struct link_bus_state *st)
{
   if (!st)
      return;
   if (st->attached && st->handle && st->iface.detach)
      st->iface.detach(st->handle);
   memset(&st->iface, 0, sizeof(st->iface));
   st->handle               = NULL;
   st->attached             = false;
   st->frame_phase          = LINK_PHASE_AT_EDGE;
   st->frame_edge           = 0;
   st->frame_edge_known     = false;
   st->frame_end            = 0;
   st->reported_local       = 0;
   st->reported_local_known = false;
   st->published_safe_until = 0;
   st->grant                = RETRO_LINK_UNBOUNDED;
   st->self_id              = -1;
   st->peers                = 0;
   st->queue_count          = 0;
   st->held_count           = 0;
}

void link_bus_reset_clock_edge(struct link_bus_state *st)
{
   if (!st)
      return;
   st->frame_phase          = LINK_PHASE_AT_EDGE;
   st->frame_edge           = 0;
   st->frame_edge_known     = false;
   st->frame_end            = 0;
   st->reported_local       = 0;
   st->reported_local_known = false;
   st->published_safe_until = 0;
   st->grant                = RETRO_LINK_UNBOUNDED;
}

void link_bus_forget(struct link_bus_state *st)
{
   if (!st)
      return;
   st->now         = 0;
   st->queue_count = 0;
   st->held_count  = 0;
   link_bus_reset_clock_edge(st);
}

void link_bus_frame_start(struct link_bus_state *st, uint64_t safe_horizon,
      link_bus_topo_cb_t topo_cb, void *ctx)
{
   uint64_t local;
   uint64_t safe;
   uint32_t wake = RETRO_LINK_WAKE_NONE;

   if (!st || !st->attached || !st->handle || !st->iface.advance)
      return;

   st->frame_phase = LINK_PHASE_IN_FRAME;
   if (!st->frame_edge_known)
   {
      st->frame_edge       = st->now;
      st->frame_edge_known = true;
   }
   st->frame_end = st->frame_edge + LINK_GBA_FRAME_SPAN;

   /* Keep frame-start local_tick at frame_edge even if st->now overshot. */
   local = st->frame_edge;
   if (local > st->frame_end)
      local = st->frame_end;

   safe = local + safe_horizon;
   if (safe < st->published_safe_until)
      safe = st->published_safe_until;

   st->grant = st->iface.advance(st->handle, local, safe, local, &wake);
   st->published_safe_until = safe;
   st->reported_local       = local;
   st->reported_local_known = true;

   link_bus_handle_wake(st, wake, topo_cb, ctx);
   link_bus_flush_held(st);
   link_bus_drain_inbox(st);
}

void link_bus_frame_end(struct link_bus_state *st, uint64_t safe_horizon,
      link_bus_topo_cb_t topo_cb, void *ctx)
{
   uint64_t local;
   uint64_t safe;
   uint32_t wake = RETRO_LINK_WAKE_NONE;

   if (!st || !st->attached || !st->handle || !st->iface.advance)
      return;
   if (st->frame_phase != LINK_PHASE_IN_FRAME)
      return;

   local = st->frame_end;
   safe  = local + safe_horizon;
   if (safe < st->published_safe_until)
      safe = st->published_safe_until;

   st->grant = st->iface.advance(st->handle, local, safe, local, &wake);
   st->published_safe_until = safe;
   st->reported_local       = local;
   st->reported_local_known = true;

   link_bus_handle_wake(st, wake, topo_cb, ctx);
   link_bus_drain_inbox(st);

   st->frame_edge  = st->frame_end;
   st->frame_phase = LINK_PHASE_AT_EDGE;
}

uint64_t link_bus_advance_to(struct link_bus_state *st, uint64_t target,
      uint64_t safe_horizon, link_bus_topo_cb_t topo_cb, void *ctx)
{
   uint64_t local;
   uint64_t safe;
   uint64_t bound;
   uint64_t req;
   uint32_t wake = RETRO_LINK_WAKE_NONE;

   if (!st || !st->attached || !st->handle || !st->iface.advance)
      return RETRO_LINK_UNBOUNDED;
   if (st->frame_phase != LINK_PHASE_IN_FRAME)
      return st->grant;

   local = st->now;
   if (local > st->frame_end)
      local = st->frame_end;
   if (st->grant != RETRO_LINK_UNBOUNDED && local > st->grant)
      local = st->grant;
   if (st->reported_local_known && local < st->reported_local)
      local = st->reported_local;

   safe = local + safe_horizon;
   if (safe < st->published_safe_until)
      safe = st->published_safe_until;

   bound = safe < st->frame_end ? safe : st->frame_end;
   req   = target < bound ? target : bound;
   if (req < local)
      req = local;

   st->grant = st->iface.advance(st->handle, local, safe, req, &wake);
   st->published_safe_until = safe;
   st->reported_local       = local;
   st->reported_local_known = true;

   link_bus_handle_wake(st, wake, topo_cb, ctx);
   link_bus_drain_inbox(st);
   return st->grant;
}

void link_bus_send(struct link_bus_state *st, uint64_t stamp, unsigned to,
      const void *buf, size_t len)
{
   uint64_t clamped;

   if (!st || !st->attached || !st->handle || !st->iface.send_msg)
      return;
   if (len > LINK_BUS_MAX_MSG || (!buf && len > 0))
      return;

   if (st->frame_phase != LINK_PHASE_IN_FRAME || st->now >= st->frame_end)
   {
      if (st->held_count < LINK_BUS_MAX_HELD)
      {
         struct link_bus_held *h = &st->held[st->held_count++];
         h->stamp = stamp;
         h->to    = to;
         h->len   = (uint16_t)len;
         if (len > 0)
            memcpy(h->msg, buf, len);
      }
      return;
   }

   clamped = link_bus_clamp_stamp(st, stamp);
   st->iface.send_msg(st->handle, clamped, to, buf, len);
}

void link_bus_drain_inbox(struct link_bus_state *st)
{
   if (!st || !st->attached || !st->handle || !st->iface.recv_msg)
      return;
   if (st->frame_phase != LINK_PHASE_IN_FRAME)
      return;

   while (st->queue_count < LINK_BUS_MAX_QUEUED)
   {
      uint8_t buf[LINK_BUS_MAX_MSG];
      uint64_t tick = 0;
      unsigned from = 0;
      size_t len    = sizeof(buf);
      size_t pos;
      size_t i;

      if (!st->iface.recv_msg(st->handle, &tick, &from, buf, &len))
      {
         if (len == 0)
            break;
         if (!st->iface.recv_msg(st->handle, NULL, NULL, NULL, NULL))
            break;
         continue;
      }

      pos = st->queue_count;
      for (i = 0; i < st->queue_count; i++)
      {
         if (tick < st->queue[i].tick ||
             (tick == st->queue[i].tick && from < st->queue[i].from))
         {
            pos = i;
            break;
         }
      }
      if (pos < st->queue_count)
      {
         memmove(&st->queue[pos + 1], &st->queue[pos],
               (st->queue_count - pos) * sizeof(st->queue[0]));
      }
      st->queue[pos].tick = tick;
      st->queue[pos].from = from;
      st->queue[pos].len  = (uint16_t)len;
      if (len > 0)
         memcpy(st->queue[pos].msg, buf, len);
      st->queue_count++;
   }
}

void link_bus_apply_due(struct link_bus_state *st, link_bus_msg_cb_t msg_cb,
      void *ctx)
{
   if (!st)
      return;

   while (st->queue_count > 0 && st->queue[0].tick <= st->now)
   {
      struct link_bus_queued item = st->queue[0];
      st->queue_count--;
      if (st->queue_count > 0)
      {
         memmove(&st->queue[0], &st->queue[1],
               st->queue_count * sizeof(st->queue[0]));
      }
      if (msg_cb)
         msg_cb(ctx, item.tick, item.from, item.msg, item.len);
   }
}

uint64_t link_bus_next_queue_tick(const struct link_bus_state *st)
{
   if (!st || st->queue_count == 0)
      return RETRO_LINK_UNBOUNDED;
   return st->queue[0].tick;
}

uint64_t link_bus_commit_tick(const struct link_bus_state *st, uint64_t grain)
{
   uint64_t t;
   if (!st)
      return grain;
   t = st->now + grain;
   return link_bus_clamp_stamp(st, t);
}

size_t link_bus_save_queues(const struct link_bus_state *st,
      uint8_t *dst, size_t max_bytes)
{
   size_t needed = 4u;
   size_t i;
   uint8_t *wp;

   if (!st || st->queue_count > LINK_BUS_MAX_QUEUED ||
       st->held_count > LINK_BUS_MAX_HELD)
      return 0u;

   for (i = 0u; i < st->queue_count; i++)
   {
      if (st->queue[i].len > LINK_BUS_MAX_MSG)
         return 0u;
      needed += 14u + (size_t)st->queue[i].len;
   }
   for (i = 0u; i < st->held_count; i++)
   {
      if (st->held[i].len > LINK_BUS_MAX_MSG)
         return 0u;
      needed += 14u + (size_t)st->held[i].len;
   }

   if (!dst || needed > max_bytes)
      return 0u;

   wp = dst;
   link_put16(&wp, (uint16_t)st->queue_count);
   link_put16(&wp, (uint16_t)st->held_count);

   for (i = 0u; i < st->queue_count; i++)
   {
      uint16_t elen = st->queue[i].len;
      link_put64(&wp, st->queue[i].tick);
      link_put32(&wp, (uint32_t)st->queue[i].from);
      link_put16(&wp, elen);
      if (elen > 0u)
      {
         memcpy(wp, st->queue[i].msg, elen);
         wp += elen;
      }
   }

   for (i = 0u; i < st->held_count; i++)
   {
      uint16_t elen = st->held[i].len;
      link_put64(&wp, st->held[i].stamp);
      link_put32(&wp, (uint32_t)st->held[i].to);
      link_put16(&wp, elen);
      if (elen > 0u)
      {
         memcpy(wp, st->held[i].msg, elen);
         wp += elen;
      }
   }

   return (size_t)(wp - dst);
}

bool link_bus_load_queues(struct link_bus_state *st,
      const uint8_t *src, size_t len, size_t *consumed)
{
   const uint8_t *rp;
   size_t rem;
   uint16_t qcount;
   uint16_t hcount;
   size_t i;
   size_t total;
   size_t used;

   if (consumed)
      *consumed = 0u;

   if (!src || len < 4u)
      return false;

   rp     = src;
   rem    = len;
   qcount = link_take16(&rp);
   hcount = link_take16(&rp);
   rem   -= 4u;

   if (qcount > LINK_BUS_MAX_QUEUED || hcount > LINK_BUS_MAX_HELD)
      return false;

   total = (size_t)qcount + (size_t)hcount;
   for (i = 0u; i < total; i++)
   {
      uint16_t elen;
      if (rem < 14u)
         return false;
      (void)link_take64(&rp);
      (void)link_take32(&rp);
      elen = link_take16(&rp);
      rem -= 14u;
      if (elen > LINK_BUS_MAX_MSG || (size_t)elen > rem)
         return false;
      rp  += elen;
      rem -= elen;
   }

   used = (size_t)(rp - src);
   if (!consumed && used != len)
      return false;
   if (consumed)
      *consumed = used;

   if (!st)
      return true;

   memset(st->queue, 0, sizeof(st->queue));
   memset(st->held, 0, sizeof(st->held));

   rp = src + 4u;
   for (i = 0u; i < (size_t)qcount; i++)
   {
      uint16_t elen;
      st->queue[i].tick = link_take64(&rp);
      st->queue[i].from = (unsigned)link_take32(&rp);
      elen              = link_take16(&rp);
      st->queue[i].len  = elen;
      if (elen > 0u)
      {
         memcpy(st->queue[i].msg, rp, elen);
         rp += elen;
      }
   }
   st->queue_count = (size_t)qcount;

   for (i = 0u; i < (size_t)hcount; i++)
   {
      uint16_t elen;
      st->held[i].stamp = link_take64(&rp);
      st->held[i].to    = (unsigned)link_take32(&rp);
      elen              = link_take16(&rp);
      st->held[i].len   = elen;
      if (elen > 0u)
      {
         memcpy(st->held[i].msg, rp, elen);
         rp += elen;
      }
   }
   st->held_count = (size_t)hcount;

   return true;
}
