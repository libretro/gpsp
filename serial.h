/* gameplaySP
 *
 * Copyright (C) 2023 David Guillen Fandos <david@davidgf.net>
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

#define SERIAL_MODE_DISABLED      0
#define SERIAL_MODE_GBP           1  // Connected to the GB Player
#define SERIAL_MODE_RFU           2  // Wifi Adapter
#define SERIAL_MODE_SERIAL_POKE   3  // Connected to serial cable (Pokemon emulation mode)
#define SERIAL_MODE_SERIAL_AW1    4  // Connected to serial cable (AdvWars emulation mode)
#define SERIAL_MODE_SERIAL_AW2    5  // Connected to serial cable (AdvWars emulation mode)
#define SERIAL_MODE_AUTO          6  // Choose best fit automatically
#define SERIAL_MODE_LINK_CABLE    7  // Connected to link cable (env 109 / gba-sio)

extern int serial_mode;

// Register writes
cpu_alert_type write_siocnt(u16 value);
cpu_alert_type write_rcnt(u16 value);

// Serial IRQ interface
u32 serial_next_event();
bool update_serial(unsigned cycles);

// Savestate accessors
u32 serial_get_irq_cycles(void);
void serial_set_irq_cycles(u32 v);

struct link_bus_state;
struct rfu_ctx;

// RFU interface
void rfu_reset(void);
bool rfu_update(unsigned cycles);
u32 rfu_transfer(u32 value);
void rfu_frame_update(void);
void rfu_net_receive(const void* buf, size_t len, uint16_t client_id);
void rfu_net_disconnect(int client_id);
bool rfu_link_open(retro_environment_t env_cb);
void rfu_link_close(void);
bool rfu_link_is_attached(void);
void rfu_link_reset(void);
void rfu_link_frame_start(void);
void rfu_link_frame_end(void);
u32 rfu_next_event(void);
bool rfu_consume_pending_send(void);
size_t rfu_ctx_size(void);
void rfu_ctx_init(struct rfu_ctx *ctx);
void rfu_set_active_ctx(struct rfu_ctx *ctx);
u32 rfu_get_state(void);
u32 rfu_get_comstate(void);
u16 rfu_get_node_id(void);
u16 rfu_get_host_devid(void);
u16 rfu_get_client_devid(void);
u16 rfu_get_client_host_devid(void);
const struct link_bus_state *rfu_get_link_bus(void);
bool rfu_check_savestate(const u8 *src);
bool rfu_read_savestate(const u8 *src);
unsigned rfu_write_savestate(u8 *dst, unsigned max_bytes);

// Serial implementations
void serialproto_reset(void);

void serialpoke_frame_update(void);
void serialpoke_master_send(void);
bool serialpoke_update(unsigned cycles);
void serialpoke_net_receive(const void* buf, size_t len, uint16_t client_id);

void serialaw_frame_update(void);
void serialaw_master_send(void);
bool serialaw_update(unsigned cycles);
void serialaw_net_receive(const void* buf, size_t len, uint16_t client_id);

// GBP interface
u32 gbp_transfer(u32 value);
void gbp_reset(void);
u32 gbp_get_state(void);
void gbp_set_state(u32 v);

