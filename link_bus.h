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

#ifndef LINK_BUS_H
#define LINK_BUS_H

#include <stddef.h>
#include <stdint.h>
#include <libretro.h>

#if !defined(INLINE) && defined(__cplusplus)
#define INLINE inline
#endif
#include <retro_inline.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LINK_GBA_CLOCK       16777216ULL
#define LINK_GBA_FRAME_SPAN  280896ULL
#define LINK_BUS_MAX_MSG     128
#define LINK_BUS_MAX_QUEUED  64
#define LINK_BUS_MAX_HELD    16

enum link_frame_phase
{
   LINK_PHASE_AT_EDGE  = 0,
   LINK_PHASE_IN_FRAME = 1
};

typedef void (*link_bus_msg_cb_t)(void *ctx, uint64_t tick, unsigned from,
      const uint8_t *msg, size_t len);
typedef void (*link_bus_topo_cb_t)(void *ctx, int self_id, unsigned peers,
      bool detached);

struct link_bus_queued
{
   uint64_t tick;
   unsigned from;
   uint16_t len;
   uint8_t  msg[LINK_BUS_MAX_MSG];
};

struct link_bus_held
{
   uint64_t stamp;
   unsigned to;
   uint16_t len;
   uint8_t  msg[LINK_BUS_MAX_MSG];
};

struct link_bus_state
{
   struct retro_link_interface iface;
   struct retro_link_port_info port_info;
   const struct retro_link_port_info *port_list[2];
   char protocol_buf[64];
   char desc_buf[64];
   retro_link_port_t *handle;
   bool attached;
   enum link_frame_phase frame_phase;
   uint64_t now;
   uint64_t frame_edge;
   bool frame_edge_known;
   uint64_t frame_end;
   uint64_t reported_local;
   bool reported_local_known;
   uint64_t published_safe_until;
   uint64_t grant;
   int self_id;
   unsigned peers;
   struct link_bus_queued queue[LINK_BUS_MAX_QUEUED];
   size_t queue_count;
   struct link_bus_held held[LINK_BUS_MAX_HELD];
   size_t held_count;
};

void link_bus_init(struct link_bus_state *st);
bool link_bus_open(struct link_bus_state *st, retro_environment_t env_cb,
      const struct retro_link_port_info *port_info);
void link_bus_close(struct link_bus_state *st);
void link_bus_reset_clock_edge(struct link_bus_state *st);
void link_bus_forget(struct link_bus_state *st);

void link_bus_frame_start(struct link_bus_state *st, uint64_t safe_horizon,
      link_bus_topo_cb_t topo_cb, void *ctx);
void link_bus_frame_end(struct link_bus_state *st, uint64_t safe_horizon,
      link_bus_topo_cb_t topo_cb, void *ctx);
uint64_t link_bus_advance_to(struct link_bus_state *st, uint64_t target,
      uint64_t safe_horizon, link_bus_topo_cb_t topo_cb, void *ctx);

void link_bus_send(struct link_bus_state *st, uint64_t stamp, unsigned to,
      const void *buf, size_t len);
void link_bus_drain_inbox(struct link_bus_state *st);
void link_bus_apply_due(struct link_bus_state *st, link_bus_msg_cb_t msg_cb,
      void *ctx);

uint64_t link_bus_next_queue_tick(const struct link_bus_state *st);
uint64_t link_bus_commit_tick(const struct link_bus_state *st, uint64_t grain);
size_t link_bus_save_queues(const struct link_bus_state *st,
      uint8_t *dst, size_t max_bytes);
bool link_bus_load_queues(struct link_bus_state *st,
      const uint8_t *src, size_t len, size_t *consumed);

static INLINE void link_put8(uint8_t **p, uint8_t v)
{
   *(*p)++ = v;
}

static INLINE void link_put16(uint8_t **p, uint16_t v)
{
   uint8_t *d = *p;
   d[0] = (uint8_t)(v & 0xFFu);
   d[1] = (uint8_t)((v >> 8) & 0xFFu);
   *p = d + 2;
}

static INLINE void link_put32(uint8_t **p, uint32_t v)
{
   uint8_t *d = *p;
   d[0] = (uint8_t)(v & 0xFFu);
   d[1] = (uint8_t)((v >> 8) & 0xFFu);
   d[2] = (uint8_t)((v >> 16) & 0xFFu);
   d[3] = (uint8_t)((v >> 24) & 0xFFu);
   *p = d + 4;
}

static INLINE void link_put64(uint8_t **p, uint64_t v)
{
   uint8_t *d = *p;
   d[0] = (uint8_t)(v & 0xFFu);
   d[1] = (uint8_t)((v >> 8) & 0xFFu);
   d[2] = (uint8_t)((v >> 16) & 0xFFu);
   d[3] = (uint8_t)((v >> 24) & 0xFFu);
   d[4] = (uint8_t)((v >> 32) & 0xFFu);
   d[5] = (uint8_t)((v >> 40) & 0xFFu);
   d[6] = (uint8_t)((v >> 48) & 0xFFu);
   d[7] = (uint8_t)((v >> 56) & 0xFFu);
   *p = d + 8;
}

static INLINE uint8_t link_take8(const uint8_t **p)
{
   uint8_t v = (*p)[0];
   *p += 1;
   return v;
}

static INLINE uint16_t link_take16(const uint8_t **p)
{
   const uint8_t *s = *p;
   uint16_t v = (uint16_t)((unsigned)s[0] | ((unsigned)s[1] << 8));
   *p = s + 2;
   return v;
}

static INLINE uint32_t link_take32(const uint8_t **p)
{
   const uint8_t *s = *p;
   uint32_t v = (uint32_t)s[0]
      | ((uint32_t)s[1] << 8)
      | ((uint32_t)s[2] << 16)
      | ((uint32_t)s[3] << 24);
   *p = s + 4;
   return v;
}

static INLINE uint64_t link_take64(const uint8_t **p)
{
   const uint8_t *s = *p;
   uint64_t v = (uint64_t)s[0]
      | ((uint64_t)s[1] << 8)
      | ((uint64_t)s[2] << 16)
      | ((uint64_t)s[3] << 24)
      | ((uint64_t)s[4] << 32)
      | ((uint64_t)s[5] << 40)
      | ((uint64_t)s[6] << 48)
      | ((uint64_t)s[7] << 56);
   *p = s + 8;
   return v;
}

#ifdef __cplusplus
}
#endif

#endif
