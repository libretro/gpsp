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

#ifndef LINK_SIO_H
#define LINK_SIO_H

#include "link_bus.h"
#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LINK_SIO_MSG_MODE       1u
#define LINK_SIO_MSG_XFER_START 2u
#define LINK_SIO_MSG_XFER_DATA  3u
#define LINK_SIO_MSG_LINES      4u
#define LINK_SIO_MSG_STATE_ACK  5u

#define LINK_SIO_MODE_NORMAL_8  0u
#define LINK_SIO_MODE_NORMAL_32 1u
#define LINK_SIO_MODE_MULTI     2u
#define LINK_SIO_MODE_UART      3u
#define LINK_SIO_MODE_GPIO      8u
#define LINK_SIO_MODE_JOY       12u

#define LINK_SIO_TOKEN_CARTRIDGE       0x80000000u
#define LINK_SIO_TOKEN_MULTIBOOT_READY 0x40000000u

#define LINK_SIO_PENDING_MODE   (1u << 0)
#define LINK_SIO_PENDING_LINES  (1u << 1)
#define LINK_SIO_PENDING_START  (1u << 2)

struct link_sio_ctx
{
   struct link_bus_state bus;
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
   uint16_t multi_data[4];
   uint16_t siocnt_written;
   uint16_t rcnt_written;
   int known_self_id;
   unsigned known_peers;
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
   bool lines_published;
   bool pending_start;
   bool transfer_active;
   bool fallback_active;
   bool had_initial_topo;
};

void link_sio_init(void);
bool link_sio_open(retro_environment_t env_cb);
void link_sio_close(void);
bool link_sio_is_attached(void);
void link_sio_reset(void);
void link_sio_frame_start(void);
void link_sio_frame_end(void);
cpu_alert_type link_sio_write_siocnt(u16 value);
cpu_alert_type link_sio_write_rcnt(u16 value);
u32 link_sio_next_event(void);
bool link_sio_update(unsigned completed_cycles);
void link_sio_forget(void);
bool link_sio_check_savestate(const u8 *src);
bool link_sio_read_savestate(const u8 *src);
unsigned link_sio_write_savestate(u8 *dst, unsigned max_bytes);

void link_sio_ctx_init(struct link_sio_ctx *ctx);
bool link_sio_ctx_open(struct link_sio_ctx *ctx, retro_environment_t env_cb);
void link_sio_ctx_close(struct link_sio_ctx *ctx);
bool link_sio_ctx_is_attached(const struct link_sio_ctx *ctx);
void link_sio_ctx_reset(struct link_sio_ctx *ctx);
void link_sio_ctx_frame_start(struct link_sio_ctx *ctx);
void link_sio_ctx_frame_end(struct link_sio_ctx *ctx);
cpu_alert_type link_sio_ctx_write_siocnt(struct link_sio_ctx *ctx, u16 value);
cpu_alert_type link_sio_ctx_write_rcnt(struct link_sio_ctx *ctx, u16 value);
u32 link_sio_ctx_next_event(const struct link_sio_ctx *ctx);
bool link_sio_ctx_update(struct link_sio_ctx *ctx, unsigned completed_cycles);
void link_sio_ctx_forget(struct link_sio_ctx *ctx);
bool link_sio_ctx_check_savestate(const u8 *src);
bool link_sio_ctx_read_savestate(struct link_sio_ctx *ctx, const u8 *src);
unsigned link_sio_ctx_write_savestate(const struct link_sio_ctx *ctx,
      u8 *dst, unsigned max_bytes);
void link_sio_set_active_ctx(struct link_sio_ctx *ctx);

#ifdef __cplusplus
}
#endif

#endif
