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
#include "link_sio.h"

#define LINK_SIO_MSG_LEN        12u
#define LINK_SIO_NORM_8_256K    512u
#define LINK_SIO_NORM_8_2M      64u
#define LINK_SIO_NORM_32_256K   2048u
#define LINK_SIO_NORM_32_2M     256u
#define LINK_SIO_FALLBACK_CYC   512u

#define LINK_SIO_STATE_KEY          "link-sio"
#define LINK_SIO_STATE_VERSION      1u
#define LINK_SIO_STATE_HEADER_SIZE  172u
#define LINK_SIO_SAVE_MSG_BYTES     16u
#define LINK_SIO_STATE_ENTRY_SIZE   30u

static struct link_sio_ctx g_link_sio;
static struct link_sio_ctx *g_link_sio_active = &g_link_sio;

/* GBA hardware Multiplayer duration in 16,777,216 Hz cycles:
 * N * 18 bits at {9600, 38400, 57600, 115200} bps, plus 512-cycle timeout
 * when fewer than 4 GBAs are connected. */
static const u32 link_sio_multi_cycles_table[4][3] = {
   { 63427u, 94884u, 125829u }, /* 9600 bps   */
   { 16241u, 24105u,  31457u }, /* 38400 bps  */
   { 10998u, 16241u,  20972u }, /* 57600 bps  */
   {  5755u,  8376u,  10486u }  /* 115200 bps */
};

static uint8_t link_sio_calc_mode(u16 siocnt, u16 rcnt)
{
   if (rcnt & 0x8000u)
      return (uint8_t)((rcnt >> 12) & 0xCu);
   return (uint8_t)((siocnt >> 12) & 0x3u);
}

static u32 link_sio_multi_cycles(unsigned baud_idx, unsigned peers)
{
   unsigned idx = baud_idx & 3u;
   unsigned col;
   if (peers <= 2u)
      col = 0u;
   else if (peers == 3u)
      col = 1u;
   else
      col = 2u;
   return link_sio_multi_cycles_table[idx][col];
}

static u32 link_sio_transfer_cycles(const struct link_sio_ctx *ctx)
{
   if (ctx->mode == LINK_SIO_MODE_MULTI)
      return link_sio_multi_cycles((unsigned)(ctx->siocnt_written & 3u),
            ctx->known_peers);
   if (ctx->mode == LINK_SIO_MODE_NORMAL_8)
      return (ctx->siocnt_written & 0x0002u) ?
         LINK_SIO_NORM_8_2M : LINK_SIO_NORM_8_256K;
   if (ctx->mode == LINK_SIO_MODE_NORMAL_32)
      return (ctx->siocnt_written & 0x0002u) ?
         LINK_SIO_NORM_32_2M : LINK_SIO_NORM_32_256K;
   return LINK_SIO_FALLBACK_CYC;
}

static uint32_t link_sio_state_token(const struct link_sio_ctx *ctx)
{
   uint32_t gen = ctx->state_generation & 0x3FFFFFFFu;
   if (gen == 0u)
      gen = 1u;
   return gen | LINK_SIO_TOKEN_CARTRIDGE;
}

static void link_sio_bump_generation(struct link_sio_ctx *ctx)
{
   uint32_t gen = (ctx->state_generation + 1u) & 0x3FFFFFFFu;
   if (gen == 0u)
      gen = 1u;
   ctx->state_generation = gen;
}

static uint8_t link_sio_peer_mask(const struct link_sio_ctx *ctx)
{
   uint8_t mask = 0u;
   unsigned i;
   if (ctx->known_peers < 2u || ctx->known_self_id < 0)
      return 0u;
   for (i = 0u; i < ctx->known_peers && i < 4u; i++)
   {
      if ((int)i != ctx->known_self_id)
         mask |= (uint8_t)(1u << i);
   }
   return mask;
}

static bool link_sio_all_peers_multi(const struct link_sio_ctx *ctx,
      bool require_cart_or_mb)
{
   unsigned i;
   if (ctx->known_peers < 2u || ctx->known_self_id < 0)
      return !require_cart_or_mb;
   for (i = 0u; i < ctx->known_peers && i < 4u; i++)
   {
      if ((int)i == ctx->known_self_id)
         continue;
      if (!(ctx->peer_modes_seen & (1u << i)))
         return false;
      if (ctx->peer_modes[i] != LINK_SIO_MODE_MULTI)
         return false;
      if (require_cart_or_mb && !(ctx->peer_cartridges_seen & (1u << i)))
         return false;
   }
   return true;
}

static uint64_t link_sio_compute_sync_grain(const struct link_sio_ctx *ctx)
{
   if (!ctx->bus.attached || ctx->known_peers < 2u || ctx->known_self_id < 0)
      return LINK_GBA_FRAME_SPAN;

   if (ctx->mode == LINK_SIO_MODE_NORMAL_8)
      return 32ULL;
   if (ctx->mode == LINK_SIO_MODE_NORMAL_32)
      return 128ULL;

   if (ctx->mode == LINK_SIO_MODE_MULTI &&
       (ctx->transfer_active || ctx->bus.now < ctx->active_until))
   {
      if (link_sio_all_peers_multi(ctx, true))
      {
         u32 shortest = link_sio_multi_cycles(3u, ctx->known_peers);
         u32 grain = shortest / 16u;
         if (grain < 256u)
            grain = 256u;
         return (uint64_t)grain;
      }
      return 512ULL;
   }

   return 4096ULL;
}

static void link_sio_update_sync_grain(struct link_sio_ctx *ctx)
{
   if (ctx->transfer_active || ctx->pending_start)
      return;
   ctx->sync_grain = link_sio_compute_sync_grain(ctx);
}

static uint64_t link_sio_frame_safe_horizon(const struct link_sio_ctx *ctx)
{
   /* When unlinked, keep frame-edge safe_horizon bounded by mode grain so
    * hot-plugging at frame_start does not delay messages across the frame. */
   if (!ctx->bus.attached || ctx->known_peers < 2u || ctx->known_self_id < 0)
   {
      if (ctx->mode == LINK_SIO_MODE_NORMAL_8)
         return 32ULL;
      if (ctx->mode == LINK_SIO_MODE_NORMAL_32)
         return 128ULL;
      if (ctx->mode == LINK_SIO_MODE_MULTI)
         return 512ULL;
      return 4096ULL;
   }
   return ctx->sync_grain;
}

static uint8_t link_sio_wire_lines(const struct link_sio_ctx *ctx)
{
   uint8_t local = (uint8_t)(ctx->rcnt_written & 0xFFu);
   uint8_t wire_sc = 1u;
   uint8_t wire_sd = 1u;
   uint8_t wire_si = 1u;
   uint8_t pins = 0u;
   unsigned i;

   if ((local & 0x10u) && !(local & 0x01u))
      wire_sc = 0u;
   if ((local & 0x20u) && !(local & 0x02u))
      wire_sd = 0u;

   for (i = 0u; i < ctx->known_peers && i < 4u; i++)
   {
      uint8_t pl;
      if ((int)i == ctx->known_self_id)
         continue;
      if (!(ctx->peer_lines_seen & (1u << i)))
         continue;
      pl = ctx->peer_lines[i];
      if ((pl & 0x10u) && !(pl & 0x01u))
         wire_sc = 0u;
      if ((pl & 0x20u) && !(pl & 0x02u))
         wire_sd = 0u;
      if ((pl & 0x80u) && !(pl & 0x08u))
         wire_si = 0u;
   }

   pins |= (uint8_t)((local & 0x10u) ? (local & 0x01u) : (unsigned)wire_sc);
   pins |= (uint8_t)((local & 0x20u) ? (local & 0x02u) : ((unsigned)wire_sd << 1));
   pins |= (uint8_t)((local & 0x40u) ? (local & 0x04u) : ((unsigned)wire_si << 2));
   pins |= (uint8_t)((local & 0x80u) ? (local & 0x08u) : 0x08u);
   return pins;
}

static void link_sio_refresh_regs(const struct link_sio_ctx *ctx)
{
   u16 sio = (u16)(ctx->siocnt_written & 0x7FFFu);
   u16 rcnt = ctx->rcnt_written;
   bool linked = (ctx->bus.attached && ctx->known_peers >= 2u &&
         ctx->known_self_id >= 0);

   if (ctx->transfer_active || ctx->pending_start ||
       (ctx->pending_action_flags & LINK_SIO_PENDING_START))
   {
      sio |= 0x0080u;
   }
   else if ((ctx->mode == LINK_SIO_MODE_NORMAL_8 ||
             ctx->mode == LINK_SIO_MODE_NORMAL_32) &&
            !(sio & 0x0001u))
   {
      /* External-clock slave may hold bit 7 armed while waiting. */
   }
   else
   {
      sio &= ~0x0080u;
   }

   if (ctx->mode == LINK_SIO_MODE_MULTI)
   {
      bool sd_ready = link_sio_all_peers_multi(ctx, false);
      bool si_high = (!linked || ctx->known_self_id != 0);
      bool busy = ((sio & 0x0080u) != 0u);
      sio &= ~0x007Cu;
      if (si_high)
         sio |= 0x0004u;
      if (sd_ready)
         sio |= 0x0008u;
      if (linked)
         sio |= (u16)((ctx->known_self_id & 3) << 4);
      rcnt = (u16)((rcnt & ~0x000Fu) |
            (!busy ? 0x0001u : 0u) |
            (sd_ready ? 0x0002u : 0u) |
            (si_high ? 0x0004u : 0u) |
            (!busy ? 0x0008u : 0u));
   }
   else if (ctx->mode == LINK_SIO_MODE_NORMAL_8 ||
            ctx->mode == LINK_SIO_MODE_NORMAL_32)
   {
      bool busy = ((sio & 0x0080u) != 0u);
      sio &= ~0x0074u;
      if (!linked)
         sio |= 0x0004u;
      rcnt = (u16)((rcnt & ~0x000Fu) |
            (!busy ? 0x0001u : 0u) |
            0x0002u |
            (sio & 0x000Cu));
   }
   else if (ctx->mode == LINK_SIO_MODE_GPIO)
   {
      if (linked)
         rcnt = (u16)((rcnt & ~0x000Fu) | link_sio_wire_lines(ctx));
   }

   write_ioreg(REG_SIOCNT, sio);
   write_ioreg(REG_RCNT, rcnt);
}

static void link_sio_send_msg(struct link_sio_ctx *ctx, uint8_t kind,
      unsigned to, uint32_t word_a, uint32_t word_b, uint64_t stamp)
{
   uint8_t msg[LINK_SIO_MSG_LEN];
   uint8_t *wp = msg;

   if (!ctx->bus.attached || ctx->known_peers < 2u || ctx->known_self_id < 0)
      return;

   link_put8(&wp, kind);
   link_put8(&wp, (uint8_t)(ctx->known_self_id & 0xFF));
   link_put16(&wp, 0u);
   link_put32(&wp, word_a);
   link_put32(&wp, word_b);

   link_bus_send(&ctx->bus, stamp, to, msg, sizeof(msg));
}

static void link_sio_announce_state(struct link_sio_ctx *ctx,
      bool force_mode, bool force_lines)
{
   uint8_t all_mask = link_sio_peer_mask(ctx);
   bool send_mode   = force_mode || (ctx->peer_mode_acks != all_mask);
   bool send_lines  = force_lines ||
      (ctx->lines_published && ctx->peer_line_acks != all_mask);

   if (send_mode || send_lines)
   {
      uint32_t token = link_sio_state_token(ctx);
      uint64_t stamp = link_bus_commit_tick(&ctx->bus, ctx->sync_grain);
      if (stamp < ctx->last_state_stamp)
         stamp = ctx->last_state_stamp;
      ctx->last_state_stamp = stamp;

      if (send_mode)
         link_sio_send_msg(ctx, LINK_SIO_MSG_MODE, RETRO_LINK_BROADCAST,
               ctx->mode, token, stamp);
      if (send_lines)
         link_sio_send_msg(ctx, LINK_SIO_MSG_LINES, RETRO_LINK_BROADCAST,
               ctx->lines, token, stamp);
   }
   ctx->next_state_announce = ctx->bus.now + LINK_GBA_FRAME_SPAN;
}

static uint32_t link_sio_latch_local_word(struct link_sio_ctx *ctx)
{
   uint32_t word = 0xFFFFFFFFu;
   if (ctx->known_self_id < 0 || ctx->known_self_id >= 4)
      return word;
   if (ctx->mode == LINK_SIO_MODE_MULTI)
   {
      u16 w = read_ioreg(REG_SIOMLT_SEND);
      word = w;
      ctx->multi_data[ctx->known_self_id] = w;
      ctx->received_mask |= (uint8_t)(1u << ctx->known_self_id);
   }
   else if (ctx->mode == LINK_SIO_MODE_NORMAL_8)
   {
      word = read_ioreg(REG_SIODATA8) & 0xFFu;
      ctx->normal_data[ctx->known_self_id] = word;
      ctx->received_mask |= (uint8_t)(1u << ctx->known_self_id);
   }
   else if (ctx->mode == LINK_SIO_MODE_NORMAL_32)
   {
      word = read_ioreg32(REG_SIODATA32_L);
      ctx->normal_data[ctx->known_self_id] = word;
      ctx->received_mask |= (uint8_t)(1u << ctx->known_self_id);
   }
   return word;
}

static void link_sio_clear_peer_state(struct link_sio_ctx *ctx)
{
   memset(ctx->peer_modes, 0, sizeof(ctx->peer_modes));
   memset(ctx->peer_lines, 0, sizeof(ctx->peer_lines));
   ctx->peer_modes_seen      = 0u;
   ctx->peer_lines_seen      = 0u;
   ctx->peer_cartridges_seen = 0u;
   ctx->peer_mode_acks       = 0u;
   ctx->peer_line_acks       = 0u;
}

static void link_sio_handle_topology(struct link_sio_ctx *ctx, int self_id,
      unsigned peers, bool detached)
{
   bool changed;
   ctx->had_initial_topo = true;

   if (detached || self_id < 0 || self_id >= 4 || peers < 2u ||
       (unsigned)self_id >= peers)
   {
      if (self_id >= 4 || peers > 4u ||
          (self_id >= 0 && (unsigned)self_id >= peers))
      {
         ctx->bus.self_id = -1;
         ctx->bus.peers   = 0u;
      }
      self_id = -1;
      peers   = 0u;
   }
   else if (peers > 4u)
   {
      peers          = 4u;
      ctx->bus.peers = 4u;
   }

   changed = (self_id != ctx->known_self_id || peers != ctx->known_peers);
   if (detached || changed)
      ctx->bus.held_count = 0u;
   if (!changed && !detached)
      return;

   ctx->known_self_id = self_id;
   ctx->known_peers   = peers;
   link_sio_clear_peer_state(ctx);
   link_sio_bump_generation(ctx);

   if (peers >= 2u && self_id >= 0)
   {
      if (ctx->mode == LINK_SIO_MODE_MULTI)
         ctx->active_until = ctx->bus.now + LINK_GBA_CLOCK;
      link_sio_update_sync_grain(ctx);
      link_sio_refresh_regs(ctx);
      link_sio_announce_state(ctx, true, ctx->lines_published);
   }
   else
   {
      ctx->pending_start = false;
      link_sio_update_sync_grain(ctx);
      link_sio_refresh_regs(ctx);
   }
}

static void link_sio_on_topo(void *opaque, int self_id, unsigned peers,
      bool detached)
{
   link_sio_handle_topology((struct link_sio_ctx *)opaque, self_id, peers,
         detached);
}

static void link_sio_on_msg(void *opaque, uint64_t tick, unsigned from,
      const uint8_t *msg, size_t len)
{
   struct link_sio_ctx *ctx = (struct link_sio_ctx *)opaque;
   const uint8_t *rp;
   uint8_t kind;
   uint32_t word_a;
   uint32_t word_b;

   if (len != LINK_SIO_MSG_LEN || !msg)
      return;
   if (from >= 4u || from >= ctx->known_peers || (int)from == ctx->known_self_id)
      return;

   rp     = msg;
   kind   = link_take8(&rp);
   (void)link_take8(&rp);
   (void)link_take16(&rp);
   word_a = link_take32(&rp);
   word_b = link_take32(&rp);

   switch (kind)
   {
      case LINK_SIO_MSG_MODE:
         ctx->peer_modes[from] = (uint8_t)(word_a & 0xFFu);
         ctx->peer_modes_seen |= (uint8_t)(1u << from);
         if (word_b & (LINK_SIO_TOKEN_CARTRIDGE | LINK_SIO_TOKEN_MULTIBOOT_READY))
            ctx->peer_cartridges_seen |= (uint8_t)(1u << from);
         else
            ctx->peer_cartridges_seen &= (uint8_t)~(1u << from);

         link_sio_send_msg(ctx, LINK_SIO_MSG_STATE_ACK, from, 1u, word_b,
               link_bus_commit_tick(&ctx->bus, ctx->sync_grain));
         link_sio_refresh_regs(ctx);
         link_sio_update_sync_grain(ctx);
         break;

      case LINK_SIO_MSG_XFER_START:
      {
         uint32_t xfer_cycles;
         unsigned i;

         if (ctx->mode == LINK_SIO_MODE_MULTI && ctx->known_self_id == 0)
            break;
         if (ctx->mode != LINK_SIO_MODE_MULTI &&
             ctx->mode != LINK_SIO_MODE_NORMAL_8 &&
             ctx->mode != LINK_SIO_MODE_NORMAL_32)
            break;
         if (ctx->transfer_active)
            break;

         xfer_cycles = word_a ? word_a : 1u;
         for (i = 0u; i < 4u; i++)
         {
            ctx->multi_data[i]  = 0xFFFFu;
            ctx->normal_data[i] = 0xFFFFFFFFu;
         }
         ctx->received_mask   = 0u;
         ctx->pending_start   = true;
         ctx->pending_tick    = tick;
         ctx->transfer_active = true;
         ctx->fallback_active = false;
         ctx->finish_tick     = tick + (uint64_t)xfer_cycles;
         if (ctx->mode == LINK_SIO_MODE_MULTI)
            ctx->active_until = ctx->bus.now + LINK_GBA_CLOCK;
         link_sio_refresh_regs(ctx);
         break;
      }

      case LINK_SIO_MSG_XFER_DATA:
         if (!ctx->transfer_active || ctx->fallback_active)
            break;
         ctx->multi_data[from]  = (uint16_t)(word_a & 0xFFFFu);
         ctx->normal_data[from] = word_a;
         ctx->received_mask    |= (uint8_t)(1u << from);
         break;

      case LINK_SIO_MSG_LINES:
         ctx->peer_lines[from] = (uint8_t)(word_a & 0xFFu);
         ctx->peer_lines_seen |= (uint8_t)(1u << from);
         link_sio_send_msg(ctx, LINK_SIO_MSG_STATE_ACK, from, 2u, word_b,
               link_bus_commit_tick(&ctx->bus, ctx->sync_grain));
         link_sio_refresh_regs(ctx);
         break;

      case LINK_SIO_MSG_STATE_ACK:
         if (word_b == link_sio_state_token(ctx))
         {
            if (word_a & 1u)
               ctx->peer_mode_acks |= (uint8_t)(1u << from);
            if (word_a & 2u)
               ctx->peer_line_acks |= (uint8_t)(1u << from);
         }
         break;

      default:
         break;
   }
}

static void link_sio_advance_to(struct link_sio_ctx *ctx, uint64_t target)
{
   link_bus_advance_to(&ctx->bus, target, link_sio_frame_safe_horizon(ctx),
         link_sio_on_topo, ctx);
   link_bus_apply_due(&ctx->bus, link_sio_on_msg, ctx);
   if (ctx->bus.attached && ctx->known_peers >= 2u &&
       ctx->known_self_id >= 0 && ctx->bus.grant != RETRO_LINK_UNBOUNDED)
      ctx->next_sync_tick = ctx->bus.grant;
   else
      ctx->next_sync_tick = ctx->bus.frame_end;
}

static void link_sio_sync_bus(struct link_sio_ctx *ctx)
{
   if (!ctx->bus.attached || ctx->bus.frame_phase != LINK_PHASE_IN_FRAME ||
       ctx->bus.grant == RETRO_LINK_UNBOUNDED)
      return;

   if (ctx->transfer_active && !ctx->fallback_active &&
       ctx->bus.now >= ctx->finish_tick &&
       ctx->bus.grant <= ctx->finish_tick &&
       ctx->finish_tick < ctx->bus.frame_end)
   {
      uint64_t prev = ctx->bus.grant;
      uint64_t tgt  = ctx->finish_tick + 1ULL;
      if (tgt > ctx->bus.frame_end)
         tgt = ctx->bus.frame_end;
      link_sio_advance_to(ctx, tgt);
      if (ctx->bus.grant != RETRO_LINK_UNBOUNDED &&
          ctx->bus.grant <= ctx->finish_tick &&
          ctx->bus.grant == prev)
         return;
   }

   if (ctx->bus.now >= ctx->bus.frame_end)
      return;

   while (ctx->bus.attached && ctx->bus.frame_phase == LINK_PHASE_IN_FRAME &&
          ctx->bus.grant != RETRO_LINK_UNBOUNDED &&
          ctx->bus.now < ctx->bus.frame_end &&
          (ctx->bus.now >= ctx->next_sync_tick ||
           ctx->bus.now >= ctx->bus.grant))
   {
      uint64_t prev = ctx->bus.grant;
      uint64_t tgt  = ctx->bus.now + ctx->sync_grain;
      if (tgt > ctx->bus.frame_end)
         tgt = ctx->bus.frame_end;
      link_sio_advance_to(ctx, tgt);
      if (ctx->bus.grant == prev)
         break;
   }
}

static u32 link_sio_peer_word(const struct link_sio_ctx *ctx, u32 empty_val)
{
   unsigned peer;
   if (ctx->fallback_active || !ctx->bus.attached ||
       ctx->known_peers < 2u || ctx->known_self_id < 0)
      return empty_val;

   if (ctx->known_peers == 2u)
      peer = (ctx->known_self_id == 0) ? 1u : 0u;
   else
   {
      if (ctx->known_self_id == 0)
         return empty_val;
      peer = (unsigned)(ctx->known_self_id - 1);
   }

   if (peer >= 4u || !(ctx->received_mask & (1u << peer)))
      return empty_val;
   return ctx->normal_data[peer];
}

static void link_sio_process_pending_actions(struct link_sio_ctx *ctx)
{
   uint8_t flags = ctx->pending_action_flags;
   bool linked;

   if (flags == 0u)
      return;

   ctx->pending_action_flags = 0u;
   linked = (ctx->bus.attached && ctx->known_peers >= 2u &&
         ctx->known_self_id >= 0);

   if (flags & (LINK_SIO_PENDING_MODE | LINK_SIO_PENDING_LINES))
   {
      link_sio_update_sync_grain(ctx);
      if (linked)
      {
         link_sio_bump_generation(ctx);
         if (flags & LINK_SIO_PENDING_MODE)
            ctx->peer_mode_acks = 0u;
         if (flags & LINK_SIO_PENDING_LINES)
            ctx->peer_line_acks = 0u;
         link_sio_announce_state(ctx,
               (flags & LINK_SIO_PENDING_MODE) != 0u,
               (flags & LINK_SIO_PENDING_LINES) != 0u);
      }
      link_sio_refresh_regs(ctx);
   }

   if ((flags & LINK_SIO_PENDING_START) && !ctx->transfer_active)
   {
      u32 xfer_cycles = link_sio_transfer_cycles(ctx);
      unsigned i;
      bool is_bus_master = linked &&
         ((ctx->mode == LINK_SIO_MODE_MULTI && ctx->known_self_id == 0) ||
          ((ctx->mode == LINK_SIO_MODE_NORMAL_8 ||
            ctx->mode == LINK_SIO_MODE_NORMAL_32) &&
           (ctx->siocnt_written & 0x0001u)));

      for (i = 0u; i < 4u; i++)
      {
         ctx->multi_data[i]  = 0xFFFFu;
         ctx->normal_data[i] = 0xFFFFFFFFu;
      }
      ctx->received_mask = 0u;

      if (is_bus_master)
      {
         uint64_t t_start = link_bus_commit_tick(&ctx->bus, ctx->sync_grain);
         uint32_t local_word = link_sio_latch_local_word(ctx);
         if (t_start < ctx->last_state_stamp)
            t_start = ctx->last_state_stamp;

         link_sio_send_msg(ctx, LINK_SIO_MSG_XFER_START, RETRO_LINK_BROADCAST,
               xfer_cycles, 0u, t_start);
         link_sio_send_msg(ctx, LINK_SIO_MSG_XFER_DATA, RETRO_LINK_BROADCAST,
               local_word, 0u, t_start);

         ctx->transfer_active = true;
         ctx->fallback_active = false;
         ctx->finish_tick     = t_start + (uint64_t)xfer_cycles;
         if (ctx->mode == LINK_SIO_MODE_MULTI)
            ctx->active_until = ctx->bus.now + LINK_GBA_CLOCK;
      }
      else
      {
         ctx->transfer_active = true;
         ctx->fallback_active = true;
         ctx->finish_tick     = ctx->bus.now + (uint64_t)xfer_cycles;
      }
      link_sio_refresh_regs(ctx);
   }
}

static void link_sio_latch_pending_start(struct link_sio_ctx *ctx)
{
   if (!ctx->pending_start)
      return;
   if (ctx->bus.now < ctx->pending_tick || ctx->bus.now < ctx->word_ready_tick)
      return;

   ctx->pending_start = false;
   if (ctx->transfer_active && !ctx->fallback_active &&
       ctx->bus.attached && ctx->known_peers >= 2u && ctx->known_self_id >= 0)
   {
      uint32_t word = link_sio_latch_local_word(ctx);
      link_sio_send_msg(ctx, LINK_SIO_MSG_XFER_DATA, RETRO_LINK_BROADCAST,
            word, 0u, link_bus_commit_tick(&ctx->bus, ctx->sync_grain));
   }
}

static bool link_sio_complete_transfer(struct link_sio_ctx *ctx)
{
   bool irq_raised;
   if (!ctx->transfer_active || ctx->bus.now < ctx->finish_tick)
      return false;
   if (!ctx->fallback_active &&
       ctx->bus.grant != RETRO_LINK_UNBOUNDED &&
       ctx->bus.grant <= ctx->finish_tick)
      return false;

   ctx->transfer_active = false;
   ctx->pending_start   = false;

   if (ctx->mode == LINK_SIO_MODE_MULTI)
   {
      unsigned i;
      for (i = 0u; i < 4u; i++)
      {
         u16 word = 0xFFFFu;
         if (!ctx->fallback_active &&
             ctx->bus.attached && ctx->known_peers >= 2u &&
             ctx->known_self_id >= 0 &&
             i < ctx->known_peers &&
             (ctx->received_mask & (1u << i)))
            word = ctx->multi_data[i];
         write_ioreg(REG_SIOMULTI0 + i, word);
      }
      if (!ctx->fallback_active &&
          ctx->bus.attached && ctx->known_peers >= 2u &&
          ctx->known_self_id > 0)
         ctx->word_ready_tick = ctx->bus.now + ctx->sync_grain;
   }
   else if (ctx->mode == LINK_SIO_MODE_NORMAL_8)
   {
      u32 word = link_sio_peer_word(ctx, 0xFFu);
      write_ioreg(REG_SIODATA8, (u16)(word & 0xFFu));
   }
   else if (ctx->mode == LINK_SIO_MODE_NORMAL_32)
   {
      u32 word = link_sio_peer_word(ctx, 0xFFFFFFFFu);
      write_ioreg(REG_SIODATA32_L, (u16)(word & 0xFFFFu));
      write_ioreg(REG_SIODATA32_H, (u16)(word >> 16));
   }
   else if (ctx->mode == LINK_SIO_MODE_UART)
   {
      write_ioreg(REG_SIODATA8, 0x00FFu);
   }
   else if (ctx->mode == LINK_SIO_MODE_JOY)
   {
      write_ioreg(REG_SIODATA32_L, 0xFFFFu);
      write_ioreg(REG_SIODATA32_H, 0xFFFFu);
   }

   ctx->fallback_active = false;
   ctx->siocnt_written &= ~0x0080u;
   if (ctx->mode == LINK_SIO_MODE_MULTI)
      ctx->active_until = ctx->bus.now + LINK_GBA_CLOCK;

   link_sio_refresh_regs(ctx);
   link_sio_update_sync_grain(ctx);

   irq_raised = (read_ioreg(REG_SIOCNT) & 0x4000u) != 0;
   return irq_raised;
}

void link_sio_ctx_init(struct link_sio_ctx *ctx)
{
   unsigned i;
   if (!ctx)
      return;
   memset(ctx, 0, sizeof(*ctx));
   link_bus_init(&ctx->bus);
   ctx->known_self_id    = -1;
   ctx->known_peers      = 0u;
   ctx->state_generation = 1u;
   ctx->sync_grain       = LINK_GBA_FRAME_SPAN;
   ctx->mode             = LINK_SIO_MODE_GPIO;
   ctx->rcnt_written     = 0x8000u;
   ctx->siocnt_written   = 0x0000u;
   for (i = 0u; i < 4u; i++)
   {
      ctx->multi_data[i]  = 0xFFFFu;
      ctx->normal_data[i] = 0xFFFFFFFFu;
   }
}

bool link_sio_ctx_open(struct link_sio_ctx *ctx, retro_environment_t env_cb)
{
   struct retro_link_port_info info;
   if (!ctx)
      return false;
   link_sio_ctx_close(ctx);
   link_sio_ctx_init(ctx);
   memset(&info, 0, sizeof(info));
   info.port        = 0u;
   info.protocol_id = RETRO_LINK_PROTOCOL_GBA_SIO;
   info.desc        = "GBA Link Cable";
   info.clock_rate  = LINK_GBA_CLOCK;
   info.max_ports   = 4u;
   info.flags       = 0u;
   info.idle_ticks  = 0u;

   if (!link_bus_open(&ctx->bus, env_cb, &info))
      return false;
   ctx->sync_grain = LINK_GBA_FRAME_SPAN;
   return true;
}

void link_sio_ctx_close(struct link_sio_ctx *ctx)
{
   if (!ctx)
      return;
   link_bus_close(&ctx->bus);
   link_sio_ctx_init(ctx);
}

bool link_sio_ctx_is_attached(const struct link_sio_ctx *ctx)
{
   return ctx && ctx->bus.attached;
}

void link_sio_ctx_reset(struct link_sio_ctx *ctx)
{
   unsigned i;
   if (!ctx)
      return;

   link_bus_reset_clock_edge(&ctx->bus);
   ctx->bus.queue_count    = 0u;
   ctx->bus.held_count     = 0u;
   ctx->pending_start      = false;
   ctx->transfer_active    = false;
   ctx->fallback_active    = false;
   ctx->pending_tick       = 0ULL;
   ctx->finish_tick        = 0ULL;
   ctx->word_ready_tick    = 0ULL;
   ctx->active_until       = 0ULL;
   ctx->next_state_announce = 0ULL;
   ctx->last_state_stamp   = 0ULL;
   ctx->received_mask      = 0u;
   ctx->pending_action_flags = 0u;
   ctx->lines_published    = false;
   ctx->lines              = 0u;
   ctx->had_initial_topo   = false;
   for (i = 0u; i < 4u; i++)
   {
      ctx->multi_data[i]  = 0xFFFFu;
      ctx->normal_data[i] = 0xFFFFFFFFu;
   }

   ctx->siocnt_written = read_ioreg(REG_SIOCNT) & 0x7FFFu;
   ctx->rcnt_written   = read_ioreg(REG_RCNT);
   ctx->mode           = link_sio_calc_mode(ctx->siocnt_written,
         ctx->rcnt_written);
   ctx->next_sync_tick = ctx->bus.now;

   if (ctx->bus.attached && ctx->known_peers >= 2u && ctx->known_self_id >= 0)
   {
      link_sio_bump_generation(ctx);
      ctx->peer_mode_acks = 0u;
      ctx->peer_line_acks = 0u;
      ctx->pending_action_flags = LINK_SIO_PENDING_MODE;
   }
   link_sio_update_sync_grain(ctx);
   link_sio_refresh_regs(ctx);
}

void link_sio_ctx_forget(struct link_sio_ctx *ctx)
{
   unsigned i;
   if (!ctx)
      return;

   link_bus_forget(&ctx->bus);
   ctx->known_self_id       = -1;
   ctx->known_peers         = 0u;
   ctx->state_generation    = 1u;
   link_sio_clear_peer_state(ctx);
   ctx->lines_published     = false;
   ctx->lines               = 0u;
   ctx->pending_start       = false;
   ctx->transfer_active     = false;
   ctx->fallback_active     = false;
   ctx->pending_tick        = 0ULL;
   ctx->finish_tick         = 0ULL;
   ctx->word_ready_tick     = 0ULL;
   ctx->active_until        = 0ULL;
   ctx->next_sync_tick      = 0ULL;
   ctx->next_state_announce = 0ULL;
   ctx->last_state_stamp    = 0ULL;
   ctx->received_mask       = 0u;
   ctx->pending_action_flags = 0u;
   ctx->had_initial_topo    = false;
   for (i = 0u; i < 4u; i++)
   {
      ctx->multi_data[i]  = 0xFFFFu;
      ctx->normal_data[i] = 0xFFFFFFFFu;
   }

   ctx->siocnt_written = read_ioreg(REG_SIOCNT) & 0x7FFFu;
   ctx->rcnt_written   = read_ioreg(REG_RCNT);
   ctx->mode           = link_sio_calc_mode(ctx->siocnt_written,
         ctx->rcnt_written);
   ctx->sync_grain     = LINK_GBA_FRAME_SPAN;
   if (ctx->bus.attached || serial_mode == SERIAL_MODE_LINK_CABLE)
      link_sio_refresh_regs(ctx);
}

void link_sio_ctx_frame_start(struct link_sio_ctx *ctx)
{
   if (!ctx || !ctx->bus.attached)
      return;

   link_sio_update_sync_grain(ctx);

   link_bus_frame_start(&ctx->bus, link_sio_frame_safe_horizon(ctx),
         link_sio_on_topo, ctx);

   if (!ctx->had_initial_topo && ctx->bus.iface.peers && ctx->bus.handle)
   {
      unsigned count = 0u;
      int id = ctx->bus.iface.peers(ctx->bus.handle, &count);
      if (id < 0)
         count = 0u;
      ctx->bus.self_id = id;
      ctx->bus.peers   = count;
      link_sio_handle_topology(ctx, id, count, false);
   }

   link_bus_apply_due(&ctx->bus, link_sio_on_msg, ctx);
   link_sio_latch_pending_start(ctx);

   if (ctx->bus.attached && ctx->known_peers >= 2u &&
       ctx->known_self_id >= 0 && ctx->bus.grant != RETRO_LINK_UNBOUNDED)
   {
      ctx->next_sync_tick = ctx->bus.grant;
      link_sio_sync_bus(ctx);
      link_sio_latch_pending_start(ctx);
   }
   else
   {
      ctx->next_sync_tick = ctx->bus.frame_end;
   }

   if (ctx == &g_link_sio)
   {
      u32 nev = link_sio_ctx_next_event(ctx);
      if (nev < execute_cycles)
         execute_cycles = nev;
   }
}

void link_sio_ctx_frame_end(struct link_sio_ctx *ctx)
{
   if (!ctx || !ctx->bus.attached)
      return;
   if (ctx->bus.frame_phase != LINK_PHASE_IN_FRAME)
      return;

   link_sio_update_sync_grain(ctx);
   link_bus_frame_end(&ctx->bus, link_sio_frame_safe_horizon(ctx),
         link_sio_on_topo, ctx);
   link_bus_apply_due(&ctx->bus, link_sio_on_msg, ctx);
}

cpu_alert_type link_sio_ctx_write_siocnt(struct link_sio_ctx *ctx, u16 value)
{
   uint8_t prev_mode;
   uint8_t new_mode;
   bool can_start;

   if (!ctx)
      return CPU_ALERT_NONE;

   prev_mode = ctx->mode;
   ctx->siocnt_written = (u16)(value & 0x7FFFu);
   new_mode = link_sio_calc_mode(ctx->siocnt_written, ctx->rcnt_written);
   ctx->mode = new_mode;

   if (new_mode != prev_mode)
   {
      ctx->pending_action_flags |= LINK_SIO_PENDING_MODE;
      if (new_mode == LINK_SIO_MODE_MULTI)
         ctx->active_until = ctx->bus.now + LINK_GBA_CLOCK;
   }

   can_start = ((value & 0x0080u) != 0u) &&
      !ctx->transfer_active &&
      !ctx->pending_start &&
      !(ctx->pending_action_flags & LINK_SIO_PENDING_START);

   if (can_start)
   {
      bool linked = (ctx->bus.attached && ctx->known_peers >= 2u &&
            ctx->known_self_id >= 0);

      if (new_mode == LINK_SIO_MODE_NORMAL_8 ||
          new_mode == LINK_SIO_MODE_NORMAL_32)
      {
         if (value & 0x0001u)
            ctx->pending_action_flags |= LINK_SIO_PENDING_START;
      }
      else if (new_mode == LINK_SIO_MODE_MULTI)
      {
         if (!linked || ctx->known_self_id == 0)
            ctx->pending_action_flags |= LINK_SIO_PENDING_START;
         else
            ctx->siocnt_written &= ~0x0080u;
      }
      else if (new_mode == LINK_SIO_MODE_UART ||
               new_mode == LINK_SIO_MODE_JOY)
      {
         ctx->pending_action_flags |= LINK_SIO_PENDING_START;
      }
   }

   link_sio_refresh_regs(ctx);
   return (ctx->pending_action_flags != 0u) ? CPU_ALERT_HALT : CPU_ALERT_NONE;
}

cpu_alert_type link_sio_ctx_write_rcnt(struct link_sio_ctx *ctx, u16 value)
{
   uint8_t prev_mode;
   uint8_t new_mode;
   uint8_t new_lines;

   if (!ctx)
      return CPU_ALERT_NONE;

   prev_mode = ctx->mode;
   new_lines = (uint8_t)(value & 0xFFu);
   ctx->rcnt_written = value;
   new_mode = link_sio_calc_mode(ctx->siocnt_written, ctx->rcnt_written);
   ctx->mode = new_mode;

   if (new_mode != prev_mode)
   {
      ctx->pending_action_flags |= LINK_SIO_PENDING_MODE;
      if (new_mode == LINK_SIO_MODE_MULTI)
         ctx->active_until = ctx->bus.now + LINK_GBA_CLOCK;
   }

   if (!ctx->lines_published || new_lines != ctx->lines)
   {
      ctx->lines           = new_lines;
      ctx->lines_published = true;
      ctx->pending_action_flags |= LINK_SIO_PENDING_LINES;
   }

   link_sio_refresh_regs(ctx);
   return (ctx->pending_action_flags != 0u) ? CPU_ALERT_HALT : CPU_ALERT_NONE;
}

u32 link_sio_ctx_next_event(const struct link_sio_ctx *ctx)
{
   uint64_t best = RETRO_LINK_UNBOUNDED;
   uint64_t now;
   uint64_t qtick;

   if (!ctx)
      return ~0U;
   if (ctx->pending_action_flags != 0u)
      return 0u;
   if (!ctx->bus.attached && !ctx->transfer_active)
      return ~0U;

   now = ctx->bus.now;

   qtick = link_bus_next_queue_tick(&ctx->bus);
   if (qtick < best)
      best = qtick;

   if (ctx->pending_start)
   {
      uint64_t latch_tick = ctx->pending_tick;
      if (ctx->word_ready_tick > latch_tick)
         latch_tick = ctx->word_ready_tick;
      if (latch_tick < best)
         best = latch_tick;
   }

   if (ctx->transfer_active)
   {
      if (ctx->fallback_active ||
          ctx->bus.grant == RETRO_LINK_UNBOUNDED ||
          ctx->bus.grant > ctx->finish_tick ||
          ctx->finish_tick < ctx->bus.frame_end)
      {
         if (ctx->finish_tick < best)
            best = ctx->finish_tick;
      }
   }

   if (ctx->bus.attached && ctx->known_peers >= 2u &&
       ctx->known_self_id >= 0 && ctx->bus.grant != RETRO_LINK_UNBOUNDED)
   {
      uint8_t all_mask = link_sio_peer_mask(ctx);
      if (ctx->bus.frame_phase == LINK_PHASE_IN_FRAME &&
          now < ctx->bus.frame_end)
      {
         uint64_t sync_t = ctx->next_sync_tick;
         if (ctx->bus.grant < sync_t)
            sync_t = ctx->bus.grant;
         if (sync_t < best)
            best = sync_t;
      }
      if (ctx->peer_mode_acks != all_mask ||
          (ctx->lines_published && ctx->peer_line_acks != all_mask))
      {
         if (ctx->next_state_announce < best)
            best = ctx->next_state_announce;
      }
   }

   if (best == RETRO_LINK_UNBOUNDED)
      return ~0U;
   if (best <= now)
      return 0u;
   if (best - now >= (uint64_t)(~0U))
      return ~0U;
   return (u32)(best - now);
}

bool link_sio_ctx_update(struct link_sio_ctx *ctx, unsigned completed_cycles)
{
   bool irq_raised;
   if (!ctx)
      return false;

   /* 1. Advance monotonic link clock */
   ctx->bus.now += (uint64_t)completed_cycles;

   /* 2. Apply queued messages whose landing_tick <= bus.now */
   link_bus_apply_due(&ctx->bus, link_sio_on_msg, ctx);

   /* 3. Process pending register actions at exact bus.now */
   link_sio_process_pending_actions(ctx);

   /* 4. Latch pending peer XFER_START once ready */
   link_sio_latch_pending_start(ctx);

   /* 5. Repeat unacked MODE / LINES once per frame */
   if (ctx->bus.attached && ctx->known_peers >= 2u &&
       ctx->known_self_id >= 0 && ctx->bus.now >= ctx->next_state_announce)
      link_sio_announce_state(ctx, false, false);

   /* 6. Advance bus on sync grain or before finish_tick (strict < grant) */
   link_sio_sync_bus(ctx);

   /* Latch any peer XFER_START applied during bus advance before completion */
   link_sio_latch_pending_start(ctx);

   /* 7. Complete transfer when due and grant > finish_tick */
   irq_raised = link_sio_complete_transfer(ctx);

   return irq_raised;
}

static bool link_sio_find_bin(const u8 *src, const uint8_t **out_data,
      unsigned *out_len, bool *out_found)
{
   unsigned doclen;
   const u8 *p;
   unsigned bufsz;
   unsigned hdr_off;

   *out_data  = NULL;
   *out_len   = 0u;
   *out_found = false;

   if (!src)
      return false;

   doclen = bson_read_u32(src);
   if (doclen < 5u)
      return false;

   p = bson_find_key(src, LINK_SIO_STATE_KEY);
   if (!p)
      return true;

   *out_found = true;
   if (!bson_contains_key(src, LINK_SIO_STATE_KEY, BSON_TYPE_BIN))
      return false;

   if (p < src + 4 || (unsigned)(p - src) > doclen ||
       doclen - (unsigned)(p - src) < 5u)
      return false;

   bufsz = bson_read_u32(p);
   hdr_off = (unsigned)((p + 5) - src);
   if (bufsz > doclen - hdr_off)
      return false;

   *out_data = (const uint8_t *)(p + 5);
   *out_len  = bufsz;
   return true;
}

static bool link_sio_unpack_state(const uint8_t *data, unsigned len,
      struct link_sio_ctx *ctx)
{
   const uint8_t *rp;
   uint8_t version;
   uint64_t bus_now;
   uint64_t bus_frame_edge;
   uint64_t bus_frame_end;
   uint64_t bus_pub_safe;
   int32_t bus_self_id;
   uint32_t bus_peers;
   uint8_t bus_frame_edge_known;
   uint16_t qcount;
   uint16_t hcount;
   uint64_t sync_grain;
   uint64_t next_sync_tick;
   uint64_t active_until;
   uint64_t next_state_announce;
   uint64_t last_state_stamp;
   uint64_t pending_tick;
   uint64_t finish_tick;
   uint64_t word_ready_tick;
   uint32_t state_generation;
   uint32_t normal_data[4];
   int32_t known_self_id;
   uint32_t known_peers;
   uint16_t multi_data[4];
   uint16_t siocnt_written;
   uint16_t rcnt_written;
   uint8_t mode;
   uint8_t lines;
   uint8_t peer_modes[4];
   uint8_t peer_modes_seen;
   uint8_t peer_lines[4];
   uint8_t peer_lines_seen;
   uint8_t peer_cartridges_seen;
   uint8_t peer_mode_acks;
   uint8_t peer_line_acks;
   uint8_t received_mask;
   uint8_t pending_action_flags;
   uint8_t lines_published;
   uint8_t pending_start;
   uint8_t transfer_active;
   uint8_t fallback_active;
   uint8_t had_initial_topo;
   unsigned expected;
   unsigned i;

   if (!data || len < LINK_SIO_STATE_HEADER_SIZE)
      return false;

   rp      = data;
   version = link_take8(&rp);
   if (version != LINK_SIO_STATE_VERSION)
      return false;

   bus_now              = link_take64(&rp);
   bus_frame_edge       = link_take64(&rp);
   bus_frame_end        = link_take64(&rp);
   bus_pub_safe         = link_take64(&rp);
   bus_self_id          = (int32_t)link_take32(&rp);
   bus_peers            = link_take32(&rp);
   bus_frame_edge_known = link_take8(&rp);
   qcount               = link_take16(&rp);
   hcount               = link_take16(&rp);

   if (qcount > LINK_BUS_MAX_QUEUED || hcount > LINK_BUS_MAX_HELD)
      return false;
   if (bus_self_id < -1 || bus_self_id >= 4 || bus_peers > 4u ||
       (bus_self_id >= 0 && (uint32_t)bus_self_id >= bus_peers))
      return false;

   expected = LINK_SIO_STATE_HEADER_SIZE +
      ((unsigned)qcount + (unsigned)hcount) * LINK_SIO_STATE_ENTRY_SIZE;
   if (len != expected)
      return false;

   sync_grain          = link_take64(&rp);
   if (sync_grain == 0u || sync_grain > LINK_GBA_FRAME_SPAN)
      return false;
   next_sync_tick      = link_take64(&rp);
   active_until        = link_take64(&rp);
   next_state_announce = link_take64(&rp);
   last_state_stamp    = link_take64(&rp);
   pending_tick        = link_take64(&rp);
   finish_tick         = link_take64(&rp);
   word_ready_tick     = link_take64(&rp);

   state_generation    = link_take32(&rp);
   for (i = 0u; i < 4u; i++)
      normal_data[i] = link_take32(&rp);
   known_self_id       = (int32_t)link_take32(&rp);
   known_peers         = link_take32(&rp);
   if (known_self_id < -1 || known_self_id >= 4 || known_peers > 4u ||
       (known_self_id >= 0 && (uint32_t)known_self_id >= known_peers))
      return false;

   for (i = 0u; i < 4u; i++)
      multi_data[i] = link_take16(&rp);
   siocnt_written = link_take16(&rp);
   rcnt_written   = link_take16(&rp);

   mode = link_take8(&rp);
   lines = link_take8(&rp);
   for (i = 0u; i < 4u; i++)
      peer_modes[i] = link_take8(&rp);
   peer_modes_seen = link_take8(&rp);
   for (i = 0u; i < 4u; i++)
      peer_lines[i] = link_take8(&rp);
   peer_lines_seen      = link_take8(&rp);
   peer_cartridges_seen = link_take8(&rp);
   peer_mode_acks       = link_take8(&rp);
   peer_line_acks       = link_take8(&rp);
   received_mask        = link_take8(&rp);
   pending_action_flags = link_take8(&rp);

   lines_published  = link_take8(&rp);
   pending_start    = link_take8(&rp);
   transfer_active  = link_take8(&rp);
   fallback_active  = link_take8(&rp);
   had_initial_topo = link_take8(&rp);

   /* Validate queue and held entry lengths before mutating ctx */
   {
      const uint8_t *ep = rp;
      for (i = 0u; i < (unsigned)qcount + (unsigned)hcount; i++)
      {
         uint16_t elen;
         (void)link_take64(&ep);
         (void)link_take32(&ep);
         elen = link_take16(&ep);
         if (elen > LINK_SIO_SAVE_MSG_BYTES)
            return false;
         ep += LINK_SIO_SAVE_MSG_BYTES;
      }
   }

   if (!ctx)
      return true;

   ctx->bus.now                  = bus_now;
   ctx->bus.frame_edge           = bus_frame_edge;
   ctx->bus.frame_end            = bus_frame_end;
   ctx->bus.published_safe_until = bus_pub_safe;
   ctx->bus.self_id              = (int)bus_self_id;
   ctx->bus.peers                = (unsigned)bus_peers;
   ctx->bus.frame_edge_known     = (bus_frame_edge_known != 0u);
   ctx->bus.queue_count          = (size_t)qcount;
   ctx->bus.held_count           = (size_t)hcount;
   ctx->bus.grant                = RETRO_LINK_UNBOUNDED;
   ctx->bus.reported_local       = 0ULL;
   ctx->bus.reported_local_known = false;
   ctx->bus.frame_phase          = LINK_PHASE_AT_EDGE;

   ctx->sync_grain           = sync_grain;
   ctx->next_sync_tick       = next_sync_tick;
   ctx->active_until         = active_until;
   ctx->next_state_announce  = next_state_announce;
   ctx->last_state_stamp     = last_state_stamp;
   ctx->pending_tick         = pending_tick;
   ctx->finish_tick          = finish_tick;
   ctx->word_ready_tick      = word_ready_tick;
   ctx->state_generation     = state_generation;
   for (i = 0u; i < 4u; i++)
   {
      ctx->normal_data[i] = normal_data[i];
      ctx->multi_data[i]  = multi_data[i];
      ctx->peer_modes[i]  = peer_modes[i];
      ctx->peer_lines[i]  = peer_lines[i];
   }
   ctx->known_self_id        = (int)known_self_id;
   ctx->known_peers          = (unsigned)known_peers;
   ctx->siocnt_written       = siocnt_written;
   ctx->rcnt_written         = rcnt_written;
   ctx->mode                 = mode;
   ctx->lines                = lines;
   ctx->peer_modes_seen      = peer_modes_seen;
   ctx->peer_lines_seen      = peer_lines_seen;
   ctx->peer_cartridges_seen = peer_cartridges_seen;
   ctx->peer_mode_acks       = peer_mode_acks;
   ctx->peer_line_acks       = peer_line_acks;
   ctx->received_mask        = received_mask;
   ctx->pending_action_flags = pending_action_flags;
   ctx->lines_published      = (lines_published != 0u);
   ctx->pending_start        = (pending_start != 0u);
   ctx->transfer_active      = (transfer_active != 0u);
   ctx->fallback_active      = (fallback_active != 0u);
   ctx->had_initial_topo     = (had_initial_topo != 0u);

   memset(ctx->bus.queue, 0, sizeof(ctx->bus.queue));
   for (i = 0u; i < (unsigned)qcount; i++)
   {
      ctx->bus.queue[i].tick = link_take64(&rp);
      ctx->bus.queue[i].from = (unsigned)link_take32(&rp);
      ctx->bus.queue[i].len  = link_take16(&rp);
      if (ctx->bus.queue[i].len > 0u)
         memcpy(ctx->bus.queue[i].msg, rp, ctx->bus.queue[i].len);
      rp += LINK_SIO_SAVE_MSG_BYTES;
   }

   memset(ctx->bus.held, 0, sizeof(ctx->bus.held));
   for (i = 0u; i < (unsigned)hcount; i++)
   {
      ctx->bus.held[i].stamp = link_take64(&rp);
      ctx->bus.held[i].to    = (unsigned)link_take32(&rp);
      ctx->bus.held[i].len   = link_take16(&rp);
      if (ctx->bus.held[i].len > 0u)
         memcpy(ctx->bus.held[i].msg, rp, ctx->bus.held[i].len);
      rp += LINK_SIO_SAVE_MSG_BYTES;
   }

   return true;
}

bool link_sio_ctx_check_savestate(const u8 *src)
{
   const uint8_t *data;
   unsigned len;
   bool found;

   if (!link_sio_find_bin(src, &data, &len, &found))
      return false;
   if (!found)
      return true;
   return link_sio_unpack_state(data, len, NULL);
}

bool link_sio_ctx_read_savestate(struct link_sio_ctx *ctx, const u8 *src)
{
   const uint8_t *data;
   unsigned len;
   bool found;

   if (!ctx)
      return false;
   if (!link_sio_find_bin(src, &data, &len, &found))
      return false;
   if (!found)
   {
      link_sio_ctx_forget(ctx);
      return true;
   }
   if (!link_sio_unpack_state(data, len, ctx))
      return false;
   link_sio_refresh_regs(ctx);
   return true;
}

unsigned link_sio_ctx_write_savestate(const struct link_sio_ctx *ctx,
      u8 *dst, unsigned max_bytes)
{
   uint16_t qcount;
   uint16_t hcount;
   unsigned payload_len;
   unsigned total_len;
   uint8_t *wp;
   unsigned i;

   if (!ctx || !dst)
      return 0u;
   if (!ctx->bus.attached && !ctx->transfer_active &&
       ctx->pending_action_flags == 0u &&
       ctx->bus.queue_count == 0u && ctx->bus.held_count == 0u)
      return 0u;

   qcount = (uint16_t)(ctx->bus.queue_count <= LINK_BUS_MAX_QUEUED ?
         ctx->bus.queue_count : LINK_BUS_MAX_QUEUED);
   hcount = (uint16_t)(ctx->bus.held_count <= LINK_BUS_MAX_HELD ?
         ctx->bus.held_count : LINK_BUS_MAX_HELD);
   payload_len = LINK_SIO_STATE_HEADER_SIZE +
      ((unsigned)qcount + (unsigned)hcount) * LINK_SIO_STATE_ENTRY_SIZE;
   total_len = 1u + (unsigned)sizeof(LINK_SIO_STATE_KEY) + 4u + 1u + payload_len;

   if (total_len > max_bytes)
      return 0u;

   wp = dst;
   *wp++ = BSON_TYPE_BIN;
   memcpy(wp, LINK_SIO_STATE_KEY, sizeof(LINK_SIO_STATE_KEY));
   wp += sizeof(LINK_SIO_STATE_KEY);
   link_put32(&wp, (uint32_t)payload_len);
   *wp++ = 0u;

   link_put8(&wp, LINK_SIO_STATE_VERSION);
   link_put64(&wp, ctx->bus.now);
   link_put64(&wp, ctx->bus.frame_edge);
   link_put64(&wp, ctx->bus.frame_end);
   link_put64(&wp, ctx->bus.published_safe_until);
   link_put32(&wp, (uint32_t)(int32_t)ctx->bus.self_id);
   link_put32(&wp, (uint32_t)ctx->bus.peers);
   link_put8(&wp, ctx->bus.frame_edge_known ? 1u : 0u);
   link_put16(&wp, qcount);
   link_put16(&wp, hcount);

   link_put64(&wp, ctx->sync_grain);
   link_put64(&wp, ctx->next_sync_tick);
   link_put64(&wp, ctx->active_until);
   link_put64(&wp, ctx->next_state_announce);
   link_put64(&wp, ctx->last_state_stamp);
   link_put64(&wp, ctx->pending_tick);
   link_put64(&wp, ctx->finish_tick);
   link_put64(&wp, ctx->word_ready_tick);

   link_put32(&wp, ctx->state_generation);
   for (i = 0u; i < 4u; i++)
      link_put32(&wp, ctx->normal_data[i]);
   link_put32(&wp, (uint32_t)(int32_t)ctx->known_self_id);
   link_put32(&wp, (uint32_t)ctx->known_peers);

   for (i = 0u; i < 4u; i++)
      link_put16(&wp, ctx->multi_data[i]);
   link_put16(&wp, ctx->siocnt_written);
   link_put16(&wp, ctx->rcnt_written);

   link_put8(&wp, ctx->mode);
   link_put8(&wp, ctx->lines);
   for (i = 0u; i < 4u; i++)
      link_put8(&wp, ctx->peer_modes[i]);
   link_put8(&wp, ctx->peer_modes_seen);
   for (i = 0u; i < 4u; i++)
      link_put8(&wp, ctx->peer_lines[i]);
   link_put8(&wp, ctx->peer_lines_seen);
   link_put8(&wp, ctx->peer_cartridges_seen);
   link_put8(&wp, ctx->peer_mode_acks);
   link_put8(&wp, ctx->peer_line_acks);
   link_put8(&wp, ctx->received_mask);
   link_put8(&wp, ctx->pending_action_flags);

   link_put8(&wp, ctx->lines_published ? 1u : 0u);
   link_put8(&wp, ctx->pending_start ? 1u : 0u);
   link_put8(&wp, ctx->transfer_active ? 1u : 0u);
   link_put8(&wp, ctx->fallback_active ? 1u : 0u);
   link_put8(&wp, ctx->had_initial_topo ? 1u : 0u);

   for (i = 0u; i < (unsigned)qcount; i++)
   {
      uint16_t elen = ctx->bus.queue[i].len;
      if (elen > LINK_SIO_SAVE_MSG_BYTES)
         elen = LINK_SIO_SAVE_MSG_BYTES;
      link_put64(&wp, ctx->bus.queue[i].tick);
      link_put32(&wp, (uint32_t)ctx->bus.queue[i].from);
      link_put16(&wp, elen);
      if (elen > 0u)
         memcpy(wp, ctx->bus.queue[i].msg, elen);
      if (elen < LINK_SIO_SAVE_MSG_BYTES)
         memset(wp + elen, 0, LINK_SIO_SAVE_MSG_BYTES - elen);
      wp += LINK_SIO_SAVE_MSG_BYTES;
   }

   for (i = 0u; i < (unsigned)hcount; i++)
   {
      uint16_t elen = ctx->bus.held[i].len;
      if (elen > LINK_SIO_SAVE_MSG_BYTES)
         elen = LINK_SIO_SAVE_MSG_BYTES;
      link_put64(&wp, ctx->bus.held[i].stamp);
      link_put32(&wp, (uint32_t)ctx->bus.held[i].to);
      link_put16(&wp, elen);
      if (elen > 0u)
         memcpy(wp, ctx->bus.held[i].msg, elen);
      if (elen < LINK_SIO_SAVE_MSG_BYTES)
         memset(wp + elen, 0, LINK_SIO_SAVE_MSG_BYTES - elen);
      wp += LINK_SIO_SAVE_MSG_BYTES;
   }

   return (unsigned)(wp - dst);
}

void link_sio_set_active_ctx(struct link_sio_ctx *ctx)
{
   g_link_sio_active = ctx ? ctx : &g_link_sio;
}

void link_sio_init(void)
{
   link_sio_ctx_init(g_link_sio_active);
}

bool link_sio_open(retro_environment_t env_cb)
{
   return link_sio_ctx_open(g_link_sio_active, env_cb);
}

void link_sio_close(void)
{
   link_sio_ctx_close(g_link_sio_active);
}

bool link_sio_is_attached(void)
{
   return link_sio_ctx_is_attached(g_link_sio_active);
}

void link_sio_reset(void)
{
   link_sio_ctx_reset(g_link_sio_active);
}

void link_sio_frame_start(void)
{
   link_sio_ctx_frame_start(g_link_sio_active);
}

void link_sio_frame_end(void)
{
   link_sio_ctx_frame_end(g_link_sio_active);
}

cpu_alert_type link_sio_write_siocnt(u16 value)
{
   return link_sio_ctx_write_siocnt(g_link_sio_active, value);
}

cpu_alert_type link_sio_write_rcnt(u16 value)
{
   return link_sio_ctx_write_rcnt(g_link_sio_active, value);
}

u32 link_sio_next_event(void)
{
   return link_sio_ctx_next_event(g_link_sio_active);
}

bool link_sio_update(unsigned completed_cycles)
{
   return link_sio_ctx_update(g_link_sio_active, completed_cycles);
}

void link_sio_forget(void)
{
   link_sio_ctx_forget(g_link_sio_active);
}

bool link_sio_check_savestate(const u8 *src)
{
   return link_sio_ctx_check_savestate(src);
}

bool link_sio_read_savestate(const u8 *src)
{
   return link_sio_ctx_read_savestate(g_link_sio_active, src);
}

unsigned link_sio_write_savestate(u8 *dst, unsigned max_bytes)
{
   return link_sio_ctx_write_savestate(g_link_sio_active, dst, max_bytes);
}
