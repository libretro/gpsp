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

#include "common.h"
#include "link_bus.h"
#include "link_sio.h"

// Per-peer packet queue depth, sized for TCP bursts without dropping frames.
// The queues are rings (a power of two): packets are written once, where
// they arrive, and read in place.
#define RFU_PKT_QUEUE_SIZE 32
#define RFU_PKT_QUEUE_MASK (RFU_PKT_QUEUE_SIZE - 1)

// If a client's queue stays at or above RFU_PKT_STALE_MIN across
// RFU_PKT_STALE_READS reads, drop empty (all-zero payload) frames to drain
// standing latency without skipping numbered command packets.
#define RFU_PKT_STALE_READS 15
#define RFU_PKT_STALE_MIN    2

// Pace host packets to one per frame on clients (matching real hardware so
// clients do not drop button input under bursts), allowing a second read per
// frame when the backlog exceeds RFU_CLIENT_BACKLOG.
#define RFU_CLIENT_BACKLOG   4

// Let up to RFU_HOST_SLACK late answers queue before waiting (up to
// RFU_HOST_WAIT_FRAMES) for a steadily responding client.
#define RFU_HOST_SLACK       4
#define RFU_HOST_STEADY_MIN  14
#define RFU_HOST_WAIT_FRAMES 10

// Poll the network every ~0.24ms during wait events rather than every event.
#define RFU_POLL_CYCLES    4096
#define RFU_AIR_CYCLES     4096
#define RFU_PENDING_TX_MAX 16

#define RFU_STATE_KEY         "rfu-state"
#define RFU_STATE_VERSION     1u
#define RFU_STATE_HEADER_SIZE 130u

// Debug print logic:
#ifdef RFU_DEBUG
  #define RFU_DEBUG_LOG(...) printf(__VA_ARGS__)
#else
  #define RFU_DEBUG_LOG(...)
#endif

// Config knobs, update with care.
#define BCST_ANNOUNCE_VB               30   // Send broadcast twice per second.
#define MAX_RFU_PEERS  MAX_RFU_NETPLAYERS   // Do not allow more than 32 peers.

#define RFU_DEF_TIMEOUT              32   // Expressed as frames (~533ms)
#define RFU_DEF_RTXMAX                4   // Up to 4 transmissions per send


// Unpacks big endian integers used for signaling
static inline u32 upack32(const u8 *ptr) {
  return ptr[3] | (ptr[2] << 8) | (ptr[1] << 16) | ((u32)ptr[0] << 24);
}

static inline u16 upack16(const u8 *ptr) {
  return (u16)(((u16)ptr[0] << 8) | ptr[1]);
}

static inline void pack_be16(u8 *ptr, u16 val) {
  ptr[0] = (u8)(val >> 8);
  ptr[1] = (u8)(val & 0xff);
}

static inline void pack_be32(u8 *ptr, u32 val) {
  ptr[0] = (u8)(val >> 24);
  ptr[1] = (u8)((val >> 16) & 0xff);
  ptr[2] = (u8)((val >> 8) & 0xff);
  ptr[3] = (u8)(val & 0xff);
}

// Unpacks payload data, which is little-endian
static inline u32 leupack32(const u8 *ptr) {
  return ptr[0] | (ptr[1] << 8) | (ptr[2] << 16) | ((u32)ptr[3] << 24);
}

// The following commands, names and bit fields are not a 100% known.
// Most of them is guessed via reverse engineering the adapter and/or
// games that use it. Please take it with a grain of salt.
// You might wanna check:
// https://github.com/afska/gba-link-connection/
// https://blog.kuiper.dev/gba-wireless-adapter

#define RFU_CONN_INPROGRESS  0x01000000     // Connection ongoing
#define RFU_CONN_FAILED      0x02000000     // Connection failed

#define RFU_CONN_COMP_FAIL   0x01000000     // Failed to connect

#define RFU_CMD_INIT1        0x10   // Dummy after-init command
#define RFU_CMD_INIT2        0x3d   // Dummy after-init command
#define RFU_CMD_SYSCFG       0x17   // System configuration (comms. config)

#define RFU_CMD_LINKPWR      0x11   // Link/RF strength (0 to 0x16/0xFF)

// These are not really well documented.
#define RFU_CMD_SYSVER       0x12   // Return some 1 word with version info.
#define RFU_CMD_SYSSTAT      0x13   // System/Connection status.
#define RFU_CMD_SLOTSTAT     0x14   // Reads slot status information.
#define RFU_CMD_CFGSTAT      0x15   // Reads some sort of config state.

#define RFU_CMD_BCST_DATA    0x16   // Broadcast data setup

#define RFU_CMD_HOST_START   0x19   // Start broadcasting and accepting clients
#define RFU_CMD_HOST_ACCEPT  0x1a   // Poll for incoming connections
#define RFU_CMD_HOST_STOP    0x1b   // Stop accepting new connections

#define RFU_CMD_BCRD_START   0x1c   // Broadcast read session start
#define RFU_CMD_BCRD_FETCH   0x1d   // Broadcast read (actual data read)
#define RFU_CMD_BCRD_STOP    0x1e   // Broadcast read session end

#define RFU_CMD_CONNECT      0x1f   // Connect to host
#define RFU_CMD_ISCONNECTED  0x20   // Check for conection status
#define RFU_CMD_CONCOMPL     0x21   // Complete connection?

#define RFU_CMD_SEND_DATA    0x24   // Sends a data packet
#define RFU_CMD_SEND_DATAW   0x25   // Sends a data packet and waits
#define RFU_CMD_RECV_DATA    0x26   // Receive (poll) some data
#define RFU_CMD_WAIT         0x27   // Wait (for response or timeout)
#define RFU_CMD_RTX_WAIT     0x37   // Wait after some retransmit?

#define RFU_CMD_DISCONNECT   0x30   // Disconnects clients

// RFU commands for slave mode (~command responses)
#define RFU_CMD_RESP_TIMEO   0x27   // Timeout!
#define RFU_CMD_RESP_DATA    0x28   // There's data available
#define RFU_CMD_RESP_DISC    0x29   // Some clients disconnected


// These are internal FSM states for the communication steps.
#define RFU_COMSTATE_RESET       0    // Just out of reset
#define RFU_COMSTATE_HANDSHAKE   1    // Performing initial nintendo handshake
#define RFU_COMSTATE_WAITCMD     2    // Idle, waiting for a command
#define RFU_COMSTATE_WAITDAT     3    // Waiting for follow up data
#define RFU_COMSTATE_RESPCMD     4    // RFU to device response (cmd)
#define RFU_COMSTATE_RESPDAT     5    // RFU to device response (N words)
#define RFU_COMSTATE_RESPERR     6    // Send back the error command
#define RFU_COMSTATE_RESPERR2    7    // Send back the error code
#define RFU_COMSTATE_WAITEVENT   8    // Waiting for event or timeout
#define RFU_COMSTATE_WAITRESP    9    // Responding a wait command

// These FSM states describe the adapter wifi state.
#define RFU_STATE_IDLE            0
#define RFU_STATE_HOST            1    // Hosting (with broadcast)
#define RFU_STATE_CONNECTING      2    // Trying to connect to a parent
#define RFU_STATE_CLIENT          3    // Client, connected to a host


typedef struct {
  u8 valid;
  u8 ttl;            // When it reaches zero, entry is invalidated
  u16 device_id;     // Random ID generated by the RFU for each new session
  u32 data[6];       // Broadcast data (game+user data)
} t_client_broadcast;

struct rfu_pending_tx {
  uint16_t len;
  uint8_t msg[LINK_BUS_MAX_MSG];
};

struct rfu_ctx {
  u32 prev_data;
  u32 comstate, cnt, state;
  u32 buf[255];
  u8 cmd, plen;
  u32 timeout_cycles, resp_timeout;
  u32 late_cycles;   // How long the host may still wait for a client
  u32 poll_cycles;
  u8 timeout, rtx_max;
  u16 node_id;
  bool node_id_has_seat;

  struct {
    u32 buf[23];
    u8 blen;
  } tx_buf;

  struct {
    u16 devid;         // Device ID assigned to the host
    u8 tx_ttl;         // Internal counter for broadcast transmission
    u32 bdata[6];      // Data to broadcast other devices
    struct {
      u16 client_id;   // libretro client ID
      u16 node_id;     // RFU2 client node ID
      u16 devid;       // Host-assigned device ID
      u16 clttl;       // Client TTL (to check for disconnects)
      u8 qmin;         // Shortest queue during the last reads...
      u8 qreads;       // ...(how many)
      u8 qowed;        // Empty packets that may still be skipped
      u16 recent;      // A bit per read (newest lowest): an answer was there
      u8 slack;        // Late answers let queue up (RFU_HOST_SLACK)
      u8 qhead;        // Ring position of the oldest packet
      u8 qcount;       // Packets queued
      struct {
        u32 datalen;   // Byte count of data waiting to be polled.
        u8  data[16];  // Data received from client.
      } pkts[RFU_PKT_QUEUE_SIZE];
    } clients[4];      // Connected clients IDs (zero means empty slot).
  } host;

  struct {
    u16 devid;         // Device ID assigned to the client (by the host?)
    u16 clnum;         // Client number (0 to 3)
    u16 host_id;       // Client ID for the host device.
    u16 host_devid;    // RFU2 host device ID
    u8 frame_reads;    // Host packets the game read this frame.
    u8 qhead;          // Ring position of the oldest packet
    u8 qcount;         // Packets queued
    // Store host received packets
    struct {
      u16 hblen;       // Bytes received from the host.
      u8 hdata[128];   // Data received from the host (accumulated).
    } pkts[RFU_PKT_QUEUE_SIZE];
  } client;

  // The table is indexed by client_id under RFU1, or matched by device_id under RFU2
  t_client_broadcast peer_bcst[MAX_RFU_PEERS];

  struct link_bus_state bus;
  uint64_t next_sync_tick;
  bool had_initial_topo;
  bool in_transfer;
  bool pending_send;
  struct rfu_pending_tx pending_tx[RFU_PENDING_TX_MAX];
  uint8_t pending_tx_count;
};

static struct rfu_ctx g_rfu;
static struct rfu_ctx *g_rfu_active = &g_rfu;

#define rfu_prev_data        (g_rfu_active->prev_data)
#define rfu_comstate         (g_rfu_active->comstate)
#define rfu_cnt              (g_rfu_active->cnt)
#define rfu_state            (g_rfu_active->state)
#define rfu_buf              (g_rfu_active->buf)
#define rfu_cmd              (g_rfu_active->cmd)
#define rfu_plen             (g_rfu_active->plen)
#define rfu_timeout_cycles   (g_rfu_active->timeout_cycles)
#define rfu_resp_timeout     (g_rfu_active->resp_timeout)
#define rfu_late_cycles      (g_rfu_active->late_cycles)
#define rfu_poll_cycles      (g_rfu_active->poll_cycles)
#define rfu_timeout          (g_rfu_active->timeout)
#define rfu_rtx_max          (g_rfu_active->rtx_max)
#define rfu_node_id          (g_rfu_active->node_id)
#define rfu_node_id_has_seat (g_rfu_active->node_id_has_seat)
#define rfu_tx_buf           (g_rfu_active->tx_buf)
#define rfu_host             (g_rfu_active->host)
#define rfu_client           (g_rfu_active->client)

// The n-th queued packet (0 is the oldest)
#define rfu_host_pkt(c, n) \
  (rfu_host.clients[c].pkts[(rfu_host.clients[c].qhead + (n)) & RFU_PKT_QUEUE_MASK])
#define rfu_client_pkt(n) \
  (rfu_client.pkts[(rfu_client.qhead + (n)) & RFU_PKT_QUEUE_MASK])

// Byte count of the oldest queued packet (0 with none)
static inline u32 rfu_host_front_len(u32 c) {
  return rfu_host.clients[c].qcount ? rfu_host_pkt(c, 0).datalen : 0;
}

static inline u32 rfu_client_front_len(void) {
  return rfu_client.qcount ? rfu_client_pkt(0).hblen : 0;
}
#define rfu_peer_bcst        (g_rfu_active->peer_bcst)
#define rfu_bus              (g_rfu_active->bus)

// Constants used for the network protocol.

#define NET_RFU_HEADER          0x52465531       // RFU1
#define NET_RFU2_HEADER         0x52465532       // RFU2

#define NET_RFU_BROADCAST       0x00    // Host to everyone broadcast packet
#define NET_RFU_CONNECT_REQ     0x01    // Client connection request
#define NET_RFU_CONNECT_ACK     0x02    // Host connection response (accept)
#define NET_RFU_CONNECT_NACK    0x03    // Host connection response (reject)
#define NET_RFU_DISCONNECT      0x04    // Client/Host disconnect notice
#define NET_RFU_HOST_SEND       0x05    // Host to client data send
#define NET_RFU_CLIENT_SEND     0x06    // Client to host data send
#define NET_RFU_CLIENT_ACK      0x07    // Client ACKs host received data.

// Callbacks used to send and force-receive data.
void netpacket_send(uint16_t client_id, const void *buf, size_t len);
void netpacket_poll_receive();

static u16 new_devid(void);

static u16 rfu_bus_salt(void) {
  if (rfu_bus.attached && rfu_bus.self_id >= 0)
    return (u16)((u32)(rfu_bus.self_id + 1) * 0x9E37u);
  return 0u;
}

static u16 rfu_ensure_node_id(void) {
  if (!rfu_node_id) {
    rfu_node_id = new_devid();
    rfu_node_id_has_seat = (rfu_bus.attached && rfu_bus.self_id >= 0);
  }
  return rfu_node_id;
}

static void rfu2_emit_pkt(const uint8_t *pkt, size_t len) {
  if (g_rfu_active->in_transfer) {
    if (g_rfu_active->pending_tx_count < RFU_PENDING_TX_MAX &&
        len <= LINK_BUS_MAX_MSG) {
      struct rfu_pending_tx *tx =
        &g_rfu_active->pending_tx[g_rfu_active->pending_tx_count++];
      tx->len = (uint16_t)len;
      memcpy(tx->msg, pkt, len);
      g_rfu_active->pending_send = true;
    }
    return;
  }
  link_bus_send(&rfu_bus,
                link_bus_commit_tick(&rfu_bus, RFU_AIR_CYCLES),
                RETRO_LINK_BROADCAST, pkt, len);
}

static void rfu_net_send_cmd(int client_id, u16 src_devid, u16 dst_devid,
                             u32 ptype, u32 h) {
  if (rfu_bus.attached) {
    uint8_t pkt[16];
    pack_be32(&pkt[0], NET_RFU2_HEADER);
    pack_be32(&pkt[4], ptype);
    pack_be16(&pkt[8], src_devid);
    pack_be16(&pkt[10], dst_devid);
    pack_be32(&pkt[12], h);
    rfu2_emit_pkt(pkt, sizeof(pkt));
    return;
  }
  {
    u32 pkt[4] = {
      netorder32(NET_RFU_HEADER),  // RFU1 header
      netorder32(ptype),           // Message type
      netorder32(h),               // Header word
      0
    };
    netpacket_send(client_id, pkt, 16);
  }
}

static void rfu_net_send_bcast(u32 ptype, u32 h, const u32 *pload) {
  u32 i;
  uint8_t pkt[16 + 24];
  for (i = 0; i < 6; i++)
    pack_be32(&pkt[16 + i * 4], pload[i]);

  if (rfu_bus.attached) {
    pack_be32(&pkt[0], NET_RFU2_HEADER);
    pack_be32(&pkt[4], ptype);
    pack_be16(&pkt[8], rfu_host.devid);
    pack_be16(&pkt[10], 0);
    pack_be32(&pkt[12], h);
    rfu2_emit_pkt(pkt, sizeof(pkt));
    return;
  }

  pack_be32(&pkt[4], NET_RFU_HEADER);
  pack_be32(&pkt[8], ptype);
  pack_be32(&pkt[12], h);
  // Broadcast to all clients (ID=0xffff)
  netpacket_send(0xffff, &pkt[4], 36);
}

static void rfu_net_send_data(int client_id, u16 src_devid, u16 dst_devid,
                              u32 ptype, u32 h, const u32 *pload, unsigned plen) {
  u32 i;
  uint8_t pkt[16 + 92];
  // Data is sent in little endian format over the RF link (presumably)
  for (i = 0; i < plen; i++)
    pkt[16 + i] = pload[i / 4] >> (8 * (i & 3));
  memset(&pkt[16 + plen], 0, 92 - plen);

  if (rfu_bus.attached) {
    pack_be32(&pkt[0], NET_RFU2_HEADER);
    pack_be32(&pkt[4], ptype);
    pack_be16(&pkt[8], src_devid);
    pack_be16(&pkt[10], dst_devid);
    pack_be32(&pkt[12], h);
    rfu2_emit_pkt(pkt, sizeof(pkt));
    return;
  }

  pack_be32(&pkt[4], NET_RFU_HEADER);
  pack_be32(&pkt[8], ptype);
  pack_be32(&pkt[12], h);
  netpacket_send(client_id, &pkt[4], 104);
}

// This is called whenever the game uses the GPIO (pin D) to perform a reset
// pin flip in the external reset pin. We reset the device to a known state.
void rfu_reset() {
  RFU_DEBUG_LOG("RFU reset!\n");
  // Reset FSMs to a known state
  rfu_prev_data = 0;
  rfu_cnt = 0;
  rfu_state = RFU_STATE_IDLE;
  rfu_comstate = RFU_COMSTATE_RESET;
  rfu_timeout_cycles = 0;
  rfu_resp_timeout = 0;
  rfu_late_cycles = 0;
  rfu_poll_cycles = 0;
  rfu_timeout = RFU_DEF_TIMEOUT;
  rfu_rtx_max = RFU_DEF_RTXMAX;
  rfu_node_id = 0;
  rfu_node_id_has_seat = false;
  memset(&rfu_tx_buf, 0, sizeof(rfu_tx_buf));
  memset(&rfu_host, 0, sizeof(rfu_host));
  memset(&rfu_client, 0, sizeof(rfu_client));

  // Clear all the received broadcasts.
  memset(&rfu_peer_bcst, 0, sizeof(rfu_peer_bcst));
  g_rfu_active->pending_tx_count = 0;
  g_rfu_active->pending_send = false;

  if (rfu_bus.attached && rfu_bus.self_id < 0 &&
      rfu_bus.iface.peers && rfu_bus.handle) {
    unsigned count = 0;
    int id = rfu_bus.iface.peers(rfu_bus.handle, &count);
    if (id >= 0) {
      rfu_bus.self_id = id;
      rfu_bus.peers = count;
    }
  }

  // Re-seed random gen.  cpu_ticks is determined by the GBA program and
  // is therefore replay-reproducible; time(NULL) is not, and would break
  // record/replay or netplay rollback if used here.  The seed only needs
  // to vary across resets within a session, which cpu_ticks already
  // satisfies (rfu_reset is called from a GPIO pulse driven by the game).
  rand_seed(cpu_ticks);
  rfu_node_id = new_devid();
  rfu_node_id_has_seat = (rfu_bus.attached && rfu_bus.self_id >= 0);
}

static bool rfu_devid_in_use(u16 n) {
  u32 i;
  if (!rfu_bus.attached)
    return false;
  if (n == rfu_node_id ||
      (rfu_state == RFU_STATE_HOST && n == rfu_host.devid))
    return true;
  for (i = 0; i < 4; i++)
    if (rfu_host.clients[i].devid == n)
      return true;
  for (i = 0; i < MAX_RFU_PEERS; i++)
    if (rfu_peer_bcst[i].valid && rfu_peer_bcst[i].device_id == n)
      return true;
  return false;
}

static u16 new_devid(void) {
  u16 salt = rfu_bus_salt();
  while (1) {
    /* Mix in cpu_ticks (deterministic) rather than time(NULL) so the
     * generated device ID is reproducible across record/replay. */
    u16 n = rand_gen() ^ (u16)cpu_ticks ^ salt;
    if (n && !rfu_devid_in_use(n))
      return n;
  }
}

// Client slot `c` is about to be read: skips stale empty packets in its
// queue (see RFU_PKT_STALE_READS).
static void rfu_host_skip_stale(u32 c) {
  u32 n = rfu_host.clients[c].qcount, j;

  if (!rfu_host.clients[c].qreads || n < rfu_host.clients[c].qmin)
    rfu_host.clients[c].qmin = n;
  if (++rfu_host.clients[c].qreads >= RFU_PKT_STALE_READS) {
    rfu_host.clients[c].qreads = 0;
    rfu_host.clients[c].qowed = 0;
    if (rfu_host.clients[c].qmin >= RFU_PKT_STALE_MIN)
      rfu_host.clients[c].qowed = rfu_host.clients[c].qmin - 1;
  }

  j = 0;
  while (rfu_host.clients[c].qowed && j + 1 < n) {
    const u32 len = MIN(16, rfu_host_pkt(c, j).datalen);
    bool empty = len > 2;
    u32 k;
    for (k = 2; k < len && empty; k++)
      if (rfu_host_pkt(c, j).data[k])
        empty = false;
    if (!empty) {
      j++;
      continue;
    }
    RFU_DEBUG_LOG("Host skips a stale empty packet (client slot %d)\n", c);
    if (rfu_host.clients[c].slack)
      rfu_host.clients[c].slack--;
    // The packets before it move up one place (usually none: the oldest
    // packet is the stale one) and the ring starts one later.
    for (k = j; k; k--)
      rfu_host_pkt(c, k) = rfu_host_pkt(c, k - 1);
    rfu_host.clients[c].qhead = (rfu_host.clients[c].qhead + 1) & RFU_PKT_QUEUE_MASK;
    rfu_host.clients[c].qcount--;
    rfu_host.clients[c].qowed--;
    n--;
  }
}

// We have received a command in full (with a potential payload), process it
// and return the return command code (plus some payload too?).
static s32 rfu_process_command() {
  u32 i, j, cnt = 0;
  RFU_DEBUG_LOG("Processing command 0x%x (len %d)\n", rfu_cmd, rfu_plen);

  switch (rfu_cmd) {
  // These are not 100% supported, but they are OK as long as we ACK them.
  case RFU_CMD_INIT1:
  case RFU_CMD_INIT2:
    return 0;

  case RFU_CMD_SYSCFG:
    // Contains the slave timeout and retransmit count.
    rfu_timeout = rfu_buf[0];
    rfu_rtx_max = rfu_buf[0] >> 8;
    return 0;

  case RFU_CMD_SYSVER:
    rfu_buf[0] = 0x00830117;   // Likely some sort of firmware/hw version.
    return 1;

  case RFU_CMD_SYSSTAT:
    // Lower bits contain the DEVID, along with slot bits (if any) and some status code.
    if (rfu_state == RFU_STATE_HOST)
      rfu_buf[0] = (1 << 24) | rfu_host.devid;
    else if (rfu_state == RFU_STATE_CLIENT)
      rfu_buf[0] = (5 << 24) | ((1 << rfu_client.clnum) << 16) | rfu_client.devid;
    else
      rfu_buf[0] = 0;

    return 1;

  case RFU_CMD_SLOTSTAT:
    if (rfu_state == RFU_STATE_HOST) {
      // Just a list of connected devices it seems
      u32 cnt = 0;
      rfu_buf[cnt++] = 0;
      for (i = 0; i < 4; i++)
        if (rfu_host.clients[i].devid) {
          rfu_buf[0]++;
          rfu_buf[cnt++] = rfu_host.clients[i].devid | (i << 16);
        }
      return cnt;
    }
    return 0;

  case RFU_CMD_LINKPWR:
    // TODO: Return something better (ie. latency?)
    if (rfu_state == RFU_STATE_HOST)
      rfu_buf[0] = (rfu_host.clients[0].devid ? 0x000000ff : 0) |
                   (rfu_host.clients[1].devid ? 0x0000ff00 : 0) |
                   (rfu_host.clients[2].devid ? 0x00ff0000 : 0) |
                   (rfu_host.clients[3].devid ? 0xff000000 : 0);
    else if (rfu_state == RFU_STATE_CLIENT)
      rfu_buf[0] = 0xffffffff;
    else
      rfu_buf[0] = 0;
    return 1;

  // Process broadcast read sessions.
  // TODO return errors if outside of a session.
  case RFU_CMD_BCRD_START:
    return 0;   // Return an ACK immediately.

  case RFU_CMD_BCRD_STOP:
  case RFU_CMD_BCRD_FETCH:
    // We pick up to four random broadcasting peers.
    // This is not randomly fair but whatever :D
    i = rand_gen() % MAX_RFU_PEERS;
    for (j = 0, cnt = 0; cnt < 4*7 && j < MAX_RFU_PEERS; j++) {
      u32 entry = (i + j) % MAX_RFU_PEERS;
      if (rfu_peer_bcst[entry].valid) {
        // Header is just the device ID
        rfu_buf[cnt++] = rfu_peer_bcst[entry].device_id;
        memcpy(&rfu_buf[cnt], rfu_peer_bcst[entry].data,
               sizeof(rfu_peer_bcst[entry].data));
        cnt += 6;
      }
    }
    return cnt;

  // Sets the broadcast data to use on Host mode
  case RFU_CMD_BCST_DATA:
    if (rfu_plen == 6)
      memcpy(rfu_host.bdata, rfu_buf, sizeof(rfu_host.bdata));
    return 0;

  case RFU_CMD_HOST_START:
    if (rfu_state == RFU_STATE_CLIENT) {
      RFU_DEBUG_LOG("RFU error: Cannot start host, we are a client already\n");
      return -1;   // Return error if we are connected (state client)
    }

    if (rfu_state == RFU_STATE_IDLE) {
      // Generate a new ID if we don't have one already.
      rfu_host.devid = new_devid();
      memset(rfu_host.clients, 0, sizeof(rfu_host.clients));
      rfu_state = RFU_STATE_HOST;    // Host mode active
      RFU_DEBUG_LOG("Start hosting with device ID %02x\n", rfu_host.devid);
    }
    // Start broadcasting immediately.
    rfu_host.tx_ttl = 0xff;
    return 0;

  case RFU_CMD_HOST_STOP:
    if (rfu_state == RFU_STATE_IDLE)
      return -1;  // Return error if host mode is not active

    // This just "stops" accepting new clients, however if the host has no
    // clients, it will return to idle state (I think!).
    if (rfu_state == RFU_STATE_HOST) {
      for (i = 0; i < 4; i++)
        if (rfu_host.clients[i].devid)
          return 0;     // We stay in the host mode.

      rfu_state = RFU_STATE_IDLE;
    }

    return 0;

  case RFU_CMD_HOST_ACCEPT:
    if (rfu_state == RFU_STATE_IDLE)
      return -1;  // Return error if host mode is not active

    // This is actually a "list connected devices", not actually accept().
    // Return a list of IDs and a client number (slot number).
    for (i = 0; i < 4; i++)
      if (rfu_host.clients[i].devid)
        rfu_buf[cnt++] = rfu_host.clients[i].devid | (i << 16);
    return cnt;

  case RFU_CMD_CONNECT:
    if (rfu_state == RFU_STATE_HOST)
      return -1;  // Return error if host mode is active

    // The game specified a device ID, find the host.
    {
      u16 reqid = rfu_buf[0] & 0xffff;
      for (i = 0, cnt = 0; i < MAX_RFU_PEERS; i++) {
        if (rfu_peer_bcst[i].valid &&
            rfu_peer_bcst[i].device_id == reqid) {

          // Send a request to the host to connect
          rfu_client.host_id = i;
          rfu_client.host_devid = reqid;
          rfu_state = RFU_STATE_CONNECTING;
          rfu_net_send_cmd(i, rfu_ensure_node_id(), reqid,
                           NET_RFU_CONNECT_REQ, reqid);
          RFU_DEBUG_LOG("Requesting connection to client %d (%x)\n", i, reqid);
          return 0;
        }
      }
    }
    // If the ID cannot be found, just ACK for now, ISCONNECTED will fail.
    return 0;

  case RFU_CMD_ISCONNECTED:
    if (rfu_state == RFU_STATE_HOST)
      return -1;  // Return error if host mode is active

    if (rfu_state == RFU_STATE_CONNECTING)
      rfu_buf[0] = RFU_CONN_INPROGRESS;
    else if (rfu_state == RFU_STATE_IDLE)
      rfu_buf[0] = RFU_CONN_FAILED;
    else
      rfu_buf[0] = rfu_client.devid | (rfu_client.clnum << 16);

    return 1;

  case RFU_CMD_CONCOMPL:
    // Seems that this is also called even when no connection happened!
    if (rfu_state == RFU_STATE_HOST)
      return -1;

    // Returns ID, with slot number and can also indicate failure.
    if (rfu_state == RFU_STATE_CLIENT) {
      rfu_buf[0] = rfu_client.devid | (rfu_client.clnum << 16);
    } else {
      rfu_buf[0] = RFU_CONN_COMP_FAIL;
      rfu_state = RFU_STATE_IDLE;
    }

    return 1;

  case RFU_CMD_SEND_DATAW:
  case RFU_CMD_SEND_DATA:
    if (!rfu_plen)
      return 0;

    if (rfu_state == RFU_STATE_HOST) {
      // Read data to be sent into the TX buffer
      rfu_tx_buf.blen = rfu_buf[0] & 0x7F;
      // (The command length comes from the game: never past the buffer)
      memcpy(rfu_tx_buf.buf, &rfu_buf[1],
             MIN(rfu_plen - 1, sizeof(rfu_tx_buf.buf) / sizeof(u32)) * sizeof(u32));
    }
    else if (rfu_state == RFU_STATE_CLIENT) {
      // Same as above, but the header encoding is funny
      rfu_tx_buf.blen = (rfu_buf[0] >> (8 + rfu_client.clnum * 5)) & 0x1F;
      memcpy(rfu_tx_buf.buf, &rfu_buf[1],
             MIN(rfu_plen - 1, sizeof(rfu_tx_buf.buf) / sizeof(u32)) * sizeof(u32));
    }

    /* fallthrough */
  case RFU_CMD_RTX_WAIT:
    if (rfu_state == RFU_STATE_HOST) {
      // Host sends a package to all clients.
      RFU_DEBUG_LOG("Host sending %d bytes / %d words to clients\n",
                    rfu_tx_buf.blen, rfu_plen - 1);
      if (rfu_tx_buf.blen <= 90) {
        if (rfu_bus.attached) {
          bool has_clients = false;
          for (i = 0; i < 4; i++)
            if (rfu_host.clients[i].devid) {
              has_clients = true;
              break;
            }
          if (has_clients)
            rfu_net_send_data(0, rfu_host.devid, 0, NET_RFU_HOST_SEND,
              rfu_tx_buf.blen, rfu_tx_buf.buf, rfu_tx_buf.blen);
        } else {
          for (i = 0; i < 4; i++)
            if (rfu_host.clients[i].devid)
              rfu_net_send_data(rfu_host.clients[i].client_id,
                rfu_host.devid, rfu_host.clients[i].devid,
                NET_RFU_HOST_SEND, rfu_tx_buf.blen,
                rfu_tx_buf.buf, rfu_tx_buf.blen);
        }
      }
    }
    else if (rfu_state == RFU_STATE_CLIENT) {
      // Schedule data to be sent
      RFU_DEBUG_LOG("Client sending %d bytes / %d words to host\n",
                    rfu_tx_buf.blen, rfu_plen - 1);
      if (rfu_tx_buf.blen <= 16) {
        // Send it immediately! This is not really accurate.
        rfu_net_send_data(rfu_client.host_id, rfu_client.devid,
          rfu_client.host_devid, NET_RFU_CLIENT_SEND,
          (rfu_tx_buf.blen << 24) | (rfu_client.clnum << 16) | rfu_client.devid,
          rfu_tx_buf.buf, rfu_tx_buf.blen);
      }
    }
    else
      return -1;   // We are not connected nor a host
    break;

  case RFU_CMD_RECV_DATA:
    if (rfu_state == RFU_STATE_HOST) {
      // Receive data from clients: their packets go back to back, as
      // little-endian words, straight from the queues into rfu_buf.
      u32 cnt = 1, bufbytes = 0;
      rfu_buf[0] = 0;   // Header contains byte counts as a bitfield.
      for (i = 0; i < 4; i++) {
        u32 dlen;
        if (rfu_host.clients[i].devid)
          rfu_host_skip_stale(i);
        dlen = MIN(16, rfu_host_front_len(i));
        if (rfu_host.clients[i].devid)
          rfu_host.clients[i].recent = (rfu_host.clients[i].recent << 1) | (dlen != 0);
        if (rfu_host.clients[i].devid && dlen != 0) {
          const u8 *pdata = rfu_host_pkt(i, 0).data;
          RFU_DEBUG_LOG("Host reads data from client buffer (%d bytes)\n", dlen);
          for (j = 0; j < dlen; j++, bufbytes++) {
            u32 *word = &rfu_buf[1 + bufbytes / 4];
            if (!(bufbytes & 3))
              *word = 0;
            *word |= (u32)pdata[j] << (8 * (bufbytes & 3));
          }
          // Update byte count header for this client
          rfu_buf[0] |= dlen << (8 + i * 5);
          // Discard front packet
          rfu_host.clients[i].qhead = (rfu_host.clients[i].qhead + 1) & RFU_PKT_QUEUE_MASK;
          rfu_host.clients[i].qcount--;
        }
      }
      return cnt + (bufbytes + 3) / 4;
    }
    else if (rfu_state == RFU_STATE_CLIENT) {
      u32 cnt = 0;
      u32 dlen = rfu_client_front_len();
      if (dlen)
        rfu_client.frame_reads++;
      RFU_DEBUG_LOG("Client reads data from host buffer (%d bytes)\n", dlen);
      rfu_buf[cnt++] = dlen;   // Header contains byte count.
      for (j = 0; j < (dlen + 3) / 4; j++)
        rfu_buf[cnt++] = leupack32(&rfu_client_pkt(0).hdata[j*4]);

      // (Bytes past the packet are zero, not whatever the slot held before)
      if (dlen & 3)
        rfu_buf[cnt - 1] &= 0xFFFFFFFFu >> (8 * (4 - (dlen & 3)));

      // Move to the next packet
      if (dlen) {
        rfu_client.qhead = (rfu_client.qhead + 1) & RFU_PKT_QUEUE_MASK;
        rfu_client.qcount--;
      }
      return cnt;
    }
    break;

  case RFU_CMD_WAIT:
    // Do nothing, return no data (just ack).
    // The handler will deal with clock reversing.
    return 0;

  case RFU_CMD_DISCONNECT:
    if (rfu_state == RFU_STATE_CLIENT) {
      // Assuming self-disconnect?
      rfu_net_send_cmd(rfu_client.host_id, rfu_client.devid,
                       rfu_client.host_devid, NET_RFU_DISCONNECT,
                       rfu_client.devid | (rfu_client.clnum << 16));
      memset(&rfu_client, 0, sizeof(rfu_client));
      rfu_state = RFU_STATE_IDLE;
    } else if (rfu_state == RFU_STATE_HOST) {
      // We are disconnecing some client(s).
      for (i = 0; i < 4; i++)
        if ((rfu_buf[0] & (1 << i)) && rfu_host.clients[i].devid) {
          // Send disconnect notice, clear slot!
          rfu_net_send_cmd(rfu_host.clients[i].client_id, rfu_host.devid,
                           rfu_host.clients[i].devid, NET_RFU_DISCONNECT,
                           rfu_host.clients[i].devid | (i << 16));
          memset(&rfu_host.clients[i], 0, sizeof(rfu_host.clients[i]));
        }
    }
    return 0;

  default:
    RFU_DEBUG_LOG("Unknown RFU command %02x\n", rfu_cmd);
  };

  return 0;
}

// A client that answers steadily and has not answered this time yet.
static bool rfu_host_client_late(u32 c) {
  u32 bits = rfu_host.clients[c].recent, n = 0;
  if (!rfu_host.clients[c].devid || rfu_host_front_len(c))
    return false;
  for (; bits; bits &= bits - 1)
    n++;
  return n >= RFU_HOST_STEADY_MIN;
}

// True while the host waits for the late answer of a steady client.
static bool rfu_host_late() {
  u32 i;
  if (!rfu_late_cycles)
    return false;
  for (i = 0; i < 4; i++)
    if (rfu_host_client_late(i) && rfu_host.clients[i].slack >= RFU_HOST_SLACK)
      return true;
  return false;
}

// Returns true if a Wait event can finish due to new data being available.
static bool rfu_data_avail() {
  if (rfu_state == RFU_STATE_CLIENT) {
    if (!rfu_client_front_len())
      return false;
    if (!rfu_client.frame_reads)
      return true;
    return rfu_client.frame_reads < 2 && rfu_client.qcount > RFU_CLIENT_BACKLOG;
  }
  else if (rfu_state == RFU_STATE_HOST) {
    // Returns true if any data from any client is available (and no steady
    // client is still to answer, while the host may wait for it).
    u32 i;
    bool any = false;
    for (i = 0; i < 4; i++)
      if (rfu_host.clients[i].devid && rfu_host_front_len(i))
        any = true;
    return any && !rfu_host_late();
  }
  return false;
}

// Called whenever the game flips the SIOCNT:Start bit to transmit a value.
// We simulate the reception and response of said value (over the SPI bus).
u32 rfu_transfer(u32 sent_value) {
  u32 retval = 0x80000000;
  bool prev_in_transfer = g_rfu_active->in_transfer;
  g_rfu_active->in_transfer = true;

  switch (rfu_comstate) {
  case RFU_COMSTATE_RESET:
    // Start of sequence (check the low 16 bits)
    retval = 0;
    if ((sent_value & 0xFFFF) == 0x494E)
      rfu_comstate = RFU_COMSTATE_HANDSHAKE;

    break;

  case RFU_COMSTATE_HANDSHAKE:
    // Check for the last step of the sequence
    if (sent_value == 0xB0BB8001)
      rfu_comstate = RFU_COMSTATE_WAITCMD;

    retval = (sent_value << 16) | ((~rfu_prev_data) & 0xFFFF);
    break;

  case RFU_COMSTATE_WAITCMD:
    // Wait for a new command, verify its header.
    if ((sent_value >> 16) == 0x9966) {
      rfu_plen = (u8)(sent_value >> 8);
      rfu_cmd  = (u8)(sent_value);
      rfu_cnt = 0;
      if (!rfu_plen) {
        // Returns error code or response length
        s32 ret = rfu_process_command();
        if (ret < 0) {
          rfu_comstate = RFU_COMSTATE_RESPERR;
          rfu_cmd = (u32)(-ret); // Err code
          rfu_plen = 1;
        }
        else {
          rfu_comstate = RFU_COMSTATE_RESPCMD;
          rfu_plen = (u32)ret;
        }
      }
      else
        rfu_comstate = RFU_COMSTATE_WAITDAT;
    }
    break;

  case RFU_COMSTATE_WAITDAT:
    rfu_buf[rfu_cnt++] = sent_value;
    if (rfu_cnt == rfu_plen) {
      s32 ret = rfu_process_command();
      if (ret < 0) {
        rfu_comstate = RFU_COMSTATE_RESPERR;
        rfu_cmd = (u32)(-ret); // Err code
        rfu_plen = 1;
      }
      else {
        rfu_comstate = RFU_COMSTATE_RESPCMD;
        rfu_plen = (u32)ret;
      }
      rfu_cnt = 0;
    }
    break;

  case RFU_COMSTATE_RESPCMD:
    // Disregard the input value and respond with the ack'ed command
    retval = 0x99660080 | rfu_cmd | (rfu_plen << 8);

    // These commands are special: they do not have any response data
    // and reverse the clock roles (the RFU becomes master).
    if (rfu_cmd == RFU_CMD_WAIT || rfu_cmd == RFU_CMD_RTX_WAIT || rfu_cmd == RFU_CMD_SEND_DATAW) {
      rfu_comstate = RFU_COMSTATE_WAITEVENT;
      rfu_poll_cycles = RFU_POLL_CYCLES;   // Have a look right away
      rfu_timeout_cycles = rfu_timeout * (16777216 / 60);  // Frames to cycles
      rfu_resp_timeout = rfu_rtx_max * (16777216 / 60 / 6);  // RFU "frame" to cycles
      rfu_late_cycles = RFU_HOST_WAIT_FRAMES * (16777216 / 60);
      if (rfu_late_cycles >= rfu_timeout_cycles)
        rfu_late_cycles = rfu_timeout_cycles ? rfu_timeout_cycles - 1 : 0;
    } else {
      rfu_comstate = rfu_plen ? RFU_COMSTATE_RESPDAT : RFU_COMSTATE_WAITCMD;
    }
    break;

  case RFU_COMSTATE_RESPDAT:
    // Keep pushing data to the GBA
    retval = rfu_buf[rfu_cnt++];
    if (rfu_cnt == rfu_plen)
      rfu_comstate = RFU_COMSTATE_WAITCMD;
    break;

  case RFU_COMSTATE_WAITEVENT:
  case RFU_COMSTATE_WAITRESP:
    // TODO: this should not happen? Since we are master?
    break;

  case RFU_COMSTATE_RESPERR:
    // Return the error code command. Includes one error value
    retval = 0x996601ee;
    rfu_comstate = RFU_COMSTATE_RESPERR2;
    break;

  case RFU_COMSTATE_RESPERR2:
    retval = rfu_cmd;   // Some error code, not understood yet.
    rfu_comstate = RFU_COMSTATE_WAITCMD;
    break;
  };

  rfu_prev_data = sent_value;
  g_rfu_active->in_transfer = prev_in_transfer;
  return retval;
}

// Gets called every frame for basic device updates.
void rfu_frame_update() {
  rfu_client.frame_reads = 0;
  // If device is in reset state, do nothing really.
  if (rfu_comstate != RFU_COMSTATE_RESET) {
    u32 i;
    // Account for peer expiration.
    for (i = 0; i < MAX_RFU_PEERS; i++) {
      if (rfu_peer_bcst[i].valid) {
        if (--rfu_peer_bcst[i].ttl == 0)
          rfu_peer_bcst[i].valid = 0;
      }
    }

    // Broadcast host session periodically
    if (rfu_state == RFU_STATE_HOST) {
      if (rfu_host.tx_ttl++ >= BCST_ANNOUNCE_VB) {
        rfu_host.tx_ttl = 0;
        rfu_net_send_bcast(NET_RFU_BROADCAST, rfu_host.devid, rfu_host.bdata);
      }
    }

    // Account client TTL (to timeout clients)
    if (rfu_state == RFU_STATE_HOST) {
      for (i = 0; i < 4; i++) {
        if (rfu_host.clients[i].devid) {
          if (++rfu_host.clients[i].clttl >= 240 /* 4s */) {
            // The client hasn't sent stuff for a while, disconnect.
            RFU_DEBUG_LOG("Disconnect client slot %d due to timeout\n", i);
            memset(&rfu_host.clients[i], 0, sizeof(rfu_host.clients[i]));
          }
        }
      }
    }
  }
}

// Handle peer disconnect, or full session stop when client_id < 0.
void rfu_net_disconnect(int client_id) {
  u32 i;
  if (client_id < 0)
    memset(rfu_peer_bcst, 0, sizeof(rfu_peer_bcst));
  else if (client_id < MAX_RFU_PEERS)
    rfu_peer_bcst[client_id].valid = 0;

  if (rfu_state == RFU_STATE_CLIENT || rfu_state == RFU_STATE_CONNECTING) {
    if (client_id < 0 || client_id == rfu_client.host_id) {
      RFU_DEBUG_LOG("Host is gone, disconnecting\n");
      memset(&rfu_client, 0, sizeof(rfu_client));
      rfu_state = RFU_STATE_IDLE;
    }
  }
  else if (rfu_state == RFU_STATE_HOST) {
    for (i = 0; i < 4; i++) {
      if (rfu_host.clients[i].devid &&
          (client_id < 0 || rfu_host.clients[i].client_id == client_id)) {
        RFU_DEBUG_LOG("Client slot %d is gone, disconnecting\n", i);
        memset(&rfu_host.clients[i], 0, sizeof(rfu_host.clients[i]));
      }
    }
  }
}

void rfu_net_receive(const void* buf, size_t len, uint16_t client_id) {
  if (rfu_bus.attached)
    return;

  // RFU1 header, just some minor sanity check really.
  if (len >= 12 && upack32((const u8*)buf) == NET_RFU_HEADER) {
    u32 i, j;
    const u8 *buf8 = (const u8*)buf;
    const u8 *payl = &buf8[12];
    u32 ptype = upack32(&buf8[4]);
    u32 hdata = upack32(&buf8[8]);

    switch (ptype) {
    case NET_RFU_BROADCAST:
      // Fill the broadcast slot for the peer
      RFU_DEBUG_LOG("Got broadcast (client: #%d devID: %02x)\n", client_id, hdata);
      if (client_id < MAX_RFU_PEERS && len >= 12 + 6 * 4) {
        rfu_peer_bcst[client_id].device_id = hdata;
        rfu_peer_bcst[client_id].valid = 1;
        rfu_peer_bcst[client_id].ttl = 0xff;
        for (j = 0; j < 6; j++)
          rfu_peer_bcst[client_id].data[j] = upack32(&payl[j*4]);
      }
      break;

    case NET_RFU_CONNECT_REQ:
      RFU_DEBUG_LOG("Received Conn Req (client ID: %d)\n", client_id);
      if (rfu_state == RFU_STATE_HOST) {
        // Ensure this client is not already connected!
        for (i = 0; i < 4; i++)
          if (rfu_host.clients[i].devid &&
              rfu_host.clients[i].client_id == client_id) {

            RFU_DEBUG_LOG("Connection request ignored: already connected!\n");
            return;
          }

        // Find an empty connection slot
        for (i = 0; i < 4; i++)
          if (!rfu_host.clients[i].devid) {
            u16 newid = new_devid();
            rfu_host.clients[i].devid = newid;
            rfu_host.clients[i].client_id = client_id;
            RFU_DEBUG_LOG("Connected client: assigned new devID %02x\n", newid);

            // Respond with ACK
            rfu_net_send_cmd(client_id, rfu_host.devid, 0,
                             NET_RFU_CONNECT_ACK, newid | (i << 16));
            return;
          }
        
        // Not enough slots, NACK
        rfu_net_send_cmd(client_id, rfu_host.devid, 0,
                         NET_RFU_CONNECT_NACK, 0);
      } else {
        RFU_DEBUG_LOG("Conn Req ignored, device is not in Host mode\n");
        rfu_net_send_cmd(client_id, rfu_host.devid, 0,
                         NET_RFU_CONNECT_NACK, 0);
      }
      break;
      
    case NET_RFU_CONNECT_ACK:
      RFU_DEBUG_LOG("Received connection ACK from client ID: %d\n", client_id);
      // Only ok if we are not connected (not hosting)
      if (rfu_state == RFU_STATE_CONNECTING) {
        // Clear state and install device ID and slot number.
        memset(&rfu_client, 0, sizeof(rfu_client));
        rfu_client.devid = hdata & 0xffff;
        rfu_client.clnum = hdata >> 16;
        rfu_client.host_id = client_id;
        rfu_state = RFU_STATE_CLIENT;
        RFU_DEBUG_LOG("Client connected with slot ID %d\n", rfu_client.clnum);
      }
      break;

    case NET_RFU_CONNECT_NACK:
      // When receiving a NACK just return to Idle state.
      if (rfu_state == RFU_STATE_CONNECTING)
        rfu_state = RFU_STATE_IDLE;
      RFU_DEBUG_LOG("Received CONN NACK\n");
      break;

    case NET_RFU_DISCONNECT:
      if (rfu_state == RFU_STATE_HOST) {
        // Clear the client from the list
        u32 clnum = (hdata >> 16) & 0x3;
        u16 cldid = hdata & 0xffff;
        if (rfu_host.clients[clnum].devid == cldid)
          memset(&rfu_host.clients[clnum], 0, sizeof(rfu_host.clients[clnum]));
      }
      else if (rfu_state == RFU_STATE_CLIENT) {
        // Go back to idle state!
        memset(&rfu_client, 0, sizeof(rfu_client));
        rfu_state = RFU_STATE_IDLE;
      }
      break;

    case NET_RFU_HOST_SEND:
      // Only possible if we are a client
      if (rfu_state == RFU_STATE_CLIENT) {
        u32 blen = hdata & 0x7f;
        if (len >= blen + 12) {
          // ACK the reception (so they know we are alive!)
          rfu_net_send_cmd(client_id, rfu_client.devid, rfu_client.host_devid,
                           NET_RFU_CLIENT_ACK,
                           rfu_client.devid | (rfu_client.clnum << 16));
          // Receive data from the host. Queue the packet if possible
          // (an empty one carries nothing to queue)
          if (rfu_client.qcount < RFU_PKT_QUEUE_SIZE) {
            if (blen) {
              memcpy(&rfu_client_pkt(rfu_client.qcount).hdata, payl, blen);
              rfu_client_pkt(rfu_client.qcount).hblen = blen;
              rfu_client.qcount++;
              RFU_DEBUG_LOG("Recv host packet (%d bytes) Q[#%d]\n", blen, rfu_client.qcount - 1);
            }
            return;
          }
          RFU_DEBUG_LOG("Client dropped a host packet\n");
        }
      }
      break;

    case NET_RFU_CLIENT_SEND:
      // Only available when we are hosting
      if (rfu_state == RFU_STATE_HOST) {
        u16 cdevid = hdata & 0xffff;
        u32 clid = (hdata >> 16) & 0x3;
        u32 blen = hdata >> 24;

        // Validate the slot with device ID (and the size: the packet says
        // it, and a client never sends more than 16 bytes)
        if (cdevid && rfu_host.clients[clid].devid == cdevid &&
            blen <= sizeof(rfu_host.clients[clid].pkts[0].data) &&
            len >= blen + 12) {
          rfu_host.clients[clid].clttl = 0;   // Account for packet reception
          // (an empty packet carries nothing to queue)
          if (rfu_host.clients[clid].qcount < RFU_PKT_QUEUE_SIZE) {
            if (blen) {
              const u32 q = rfu_host.clients[clid].qcount;
              memcpy(rfu_host_pkt(clid, q).data, payl, blen);
              rfu_host_pkt(clid, q).datalen = blen;
              rfu_host.clients[clid].qcount++;
              RFU_DEBUG_LOG("Recv client packet (%d bytes) Q[#%d]\n", blen, q);
            }
            return;
          }
          RFU_DEBUG_LOG("Host dropped a client packet\n");
        }
      }
      break;

    case NET_RFU_CLIENT_ACK:
      // Should only happen when hosting
      if (rfu_state == RFU_STATE_HOST) {
        u32 devid = hdata & 0xffff;
        u32 clid = (hdata >> 16) & 0x3;

        if (devid && rfu_host.clients[clid].devid == devid)
          rfu_host.clients[clid].clttl = 0;   // Account for packet reception
      }
      break;
    };
  } else {
    RFU_DEBUG_LOG("Drop malformed packet\n");
  }
}

static u16 rfu_active_devid(void) {
  if (rfu_state == RFU_STATE_HOST)
    return rfu_host.devid;
  if (rfu_state == RFU_STATE_CLIENT)
    return rfu_client.devid;
  return rfu_node_id;
}

static void rfu_on_bus_msg(void *ctx, uint64_t tick, unsigned from,
                           const uint8_t *msg, size_t len) {
  u32 ptype, hdata;
  u16 src_devid, dst_devid, my_devid;
  const u8 *payl;
  size_t plen;
  u32 i, j;

  (void)ctx;
  (void)tick;

  if (rfu_bus.self_id >= 0 && from == (unsigned)rfu_bus.self_id)
    return;
  if (!msg || len < 16u || upack32(msg) != NET_RFU2_HEADER)
    return;

  ptype     = upack32(&msg[4]);
  src_devid = upack16(&msg[8]);
  dst_devid = upack16(&msg[10]);
  hdata     = upack32(&msg[12]);
  payl      = &msg[16];
  plen      = len - 16u;
  my_devid  = rfu_active_devid();

  if (!src_devid || src_devid == my_devid ||
      (rfu_node_id && src_devid == rfu_node_id))
    return;
  if (dst_devid != 0u && dst_devid != my_devid)
    return;

  switch (ptype) {
  case NET_RFU_BROADCAST:
    {
      u16 devid = (u16)(hdata & 0xffffu);
      int slot = -1;
      int free_slot = -1;
      int oldest_slot = 0;
      u8 min_ttl = 0xff;
      if (dst_devid != 0u || plen < 24u || !devid)
        break;
      for (i = 0; i < MAX_RFU_PEERS; i++) {
        if (rfu_peer_bcst[i].valid) {
          if (rfu_peer_bcst[i].device_id == devid) {
            slot = (int)i;
            break;
          }
          if (rfu_peer_bcst[i].ttl < min_ttl) {
            min_ttl = rfu_peer_bcst[i].ttl;
            oldest_slot = (int)i;
          }
        } else if (free_slot < 0) {
          free_slot = (int)i;
        }
      }
      if (slot < 0)
        slot = (free_slot >= 0) ? free_slot : oldest_slot;
      rfu_peer_bcst[slot].device_id = devid;
      rfu_peer_bcst[slot].valid = 1;
      rfu_peer_bcst[slot].ttl = 0xff;
      for (j = 0; j < 6; j++)
        rfu_peer_bcst[slot].data[j] = upack32(&payl[j * 4]);
    }
    break;

  case NET_RFU_CONNECT_REQ:
    if (dst_devid == 0u)
      break;
    if (rfu_state == RFU_STATE_HOST) {
      for (i = 0; i < 4; i++)
        if (rfu_host.clients[i].devid &&
            rfu_host.clients[i].node_id == src_devid)
          return;
      for (i = 0; i < 4; i++)
        if (!rfu_host.clients[i].devid) {
          u16 newid = new_devid();
          rfu_host.clients[i].devid = newid;
          rfu_host.clients[i].node_id = src_devid;
          rfu_host.clients[i].client_id = 0;
          rfu_net_send_cmd(0, rfu_host.devid, src_devid,
                           NET_RFU_CONNECT_ACK, newid | (i << 16));
          return;
        }
      rfu_net_send_cmd(0, rfu_host.devid, src_devid,
                       NET_RFU_CONNECT_NACK, 0);
    } else {
      rfu_net_send_cmd(0, my_devid, src_devid, NET_RFU_CONNECT_NACK, 0);
    }
    break;

  case NET_RFU_CONNECT_ACK:
    if (dst_devid == 0u)
      break;
    if (rfu_state == RFU_STATE_CONNECTING && src_devid == rfu_client.host_devid) {
      u16 newid = (u16)(hdata & 0xffffu);
      u16 slot = (u16)(hdata >> 16);
      if (newid && slot < 4u) {
        memset(&rfu_client, 0, sizeof(rfu_client));
        rfu_client.devid = newid;
        rfu_client.clnum = slot;
        rfu_client.host_devid = src_devid;
        rfu_state = RFU_STATE_CLIENT;
      }
    }
    break;

  case NET_RFU_CONNECT_NACK:
    if (dst_devid == 0u)
      break;
    if (rfu_state == RFU_STATE_CONNECTING && src_devid == rfu_client.host_devid) {
      memset(&rfu_client, 0, sizeof(rfu_client));
      rfu_state = RFU_STATE_IDLE;
    }
    break;

  case NET_RFU_DISCONNECT:
    if (dst_devid == 0u)
      break;
    if (rfu_state == RFU_STATE_HOST) {
      u32 clnum = (hdata >> 16) & 0x3u;
      u16 cldid = (u16)(hdata & 0xffffu);
      if (cldid && rfu_host.clients[clnum].devid == cldid &&
          src_devid == cldid)
        memset(&rfu_host.clients[clnum], 0, sizeof(rfu_host.clients[clnum]));
    } else if (rfu_state == RFU_STATE_CLIENT) {
      if (src_devid == rfu_client.host_devid &&
          (u16)(hdata & 0xffffu) == rfu_client.devid) {
        memset(&rfu_client, 0, sizeof(rfu_client));
        rfu_state = RFU_STATE_IDLE;
      }
    }
    break;

  case NET_RFU_HOST_SEND:
    if (rfu_state == RFU_STATE_CLIENT && src_devid == rfu_client.host_devid) {
      u32 blen = hdata & 0x7fu;
      if (blen <= 92u && plen >= blen) {
        rfu_net_send_cmd(0, rfu_client.devid, rfu_client.host_devid,
                         NET_RFU_CLIENT_ACK,
                         rfu_client.devid | (rfu_client.clnum << 16));
        if (rfu_client.qcount < RFU_PKT_QUEUE_SIZE) {
          if (blen > 0u) {
            memcpy(&rfu_client_pkt(rfu_client.qcount).hdata, payl, blen);
            rfu_client_pkt(rfu_client.qcount).hblen = (u16)blen;
            rfu_client.qcount++;
          }
          return;
        }
      }
    }
    break;

  case NET_RFU_CLIENT_SEND:
    if (dst_devid == 0u)
      break;
    if (rfu_state == RFU_STATE_HOST) {
      u16 cdevid = (u16)(hdata & 0xffffu);
      u32 clid = (hdata >> 16) & 0x3u;
      u32 blen = hdata >> 24;
      if (cdevid && src_devid == cdevid &&
          rfu_host.clients[clid].devid == cdevid &&
          blen <= sizeof(rfu_host.clients[clid].pkts[0].data) &&
          plen >= blen) {
        rfu_host.clients[clid].clttl = 0;
        if (rfu_host.clients[clid].qcount < RFU_PKT_QUEUE_SIZE) {
          if (blen > 0u) {
            const u32 q = rfu_host.clients[clid].qcount;
            memcpy(rfu_host_pkt(clid, q).data, payl, blen);
            rfu_host_pkt(clid, q).datalen = blen;
            rfu_host.clients[clid].qcount++;
          }
          return;
        }
      }
    }
    break;

  case NET_RFU_CLIENT_ACK:
    if (dst_devid == 0u)
      break;
    if (rfu_state == RFU_STATE_HOST) {
      u16 devid = (u16)(hdata & 0xffffu);
      u32 clid = (hdata >> 16) & 0x3u;
      if (devid && src_devid == devid && rfu_host.clients[clid].devid == devid)
        rfu_host.clients[clid].clttl = 0;
    }
    break;

  default:
    break;
  }
}

static uint64_t rfu_sync_grain(void) {
  if (!rfu_bus.attached || rfu_bus.peers < 2u || rfu_bus.self_id < 0 ||
      rfu_comstate == RFU_COMSTATE_RESET)
    return LINK_GBA_FRAME_SPAN;
  return RFU_AIR_CYCLES;
}

static uint64_t rfu_frame_safe_horizon(void) {
  if (!rfu_bus.attached || rfu_bus.peers < 2u || rfu_bus.self_id < 0)
    return RFU_AIR_CYCLES;
  if (rfu_comstate == RFU_COMSTATE_RESET)
    return LINK_GBA_FRAME_SPAN;
  return RFU_AIR_CYCLES;
}

static void rfu_on_topo(void *ctx, int self_id, unsigned peers, bool detached) {
  (void)ctx;
  g_rfu_active->had_initial_topo = true;

  if (detached || peers < 2u || self_id < 0) {
    rfu_net_disconnect(-1);
    g_rfu_active->pending_tx_count = 0;
    g_rfu_active->pending_send = false;
    return;
  }

  if (!rfu_node_id_has_seat && rfu_state == RFU_STATE_IDLE) {
    u16 salt = rfu_bus_salt();
    rfu_node_id ^= salt;
    if (!rfu_node_id)
      rfu_node_id = (u16)(salt ^ 0x5A5Au);
    rfu_node_id_has_seat = true;
  }
}

static void rfu_advance_to(uint64_t target) {
  link_bus_advance_to(&rfu_bus, target, rfu_frame_safe_horizon(),
                      rfu_on_topo, g_rfu_active);
  link_bus_apply_due(&rfu_bus, rfu_on_bus_msg, g_rfu_active);
  if (rfu_bus.attached && rfu_bus.peers >= 2u &&
      rfu_bus.self_id >= 0 && rfu_bus.grant != RETRO_LINK_UNBOUNDED)
    g_rfu_active->next_sync_tick = rfu_bus.grant;
  else
    g_rfu_active->next_sync_tick = rfu_bus.frame_end;
}

static void rfu_sync_bus(void) {
  if (!rfu_bus.attached || rfu_bus.frame_phase != LINK_PHASE_IN_FRAME ||
      rfu_bus.grant == RETRO_LINK_UNBOUNDED ||
      rfu_bus.now >= rfu_bus.frame_end)
    return;

  while (rfu_bus.attached && rfu_bus.frame_phase == LINK_PHASE_IN_FRAME &&
         rfu_bus.grant != RETRO_LINK_UNBOUNDED &&
         rfu_bus.now < rfu_bus.frame_end &&
         (rfu_bus.now >= g_rfu_active->next_sync_tick ||
          rfu_bus.now >= rfu_bus.grant)) {
    uint64_t prev = rfu_bus.grant;
    uint64_t grain = rfu_sync_grain();
    uint64_t tgt = rfu_bus.now + grain;
    if (tgt > rfu_bus.frame_end)
      tgt = rfu_bus.frame_end;
    rfu_advance_to(tgt);
    if (rfu_bus.grant == prev)
      break;
  }
}

static void rfu_flush_pending_tx(void) {
  uint8_t i;
  if (!rfu_bus.attached || !g_rfu_active->pending_tx_count)
    return;
  for (i = 0; i < g_rfu_active->pending_tx_count; i++) {
    uint64_t stamp = link_bus_commit_tick(&rfu_bus, RFU_AIR_CYCLES);
    link_bus_send(&rfu_bus, stamp, RETRO_LINK_BROADCAST,
                  g_rfu_active->pending_tx[i].msg,
                  g_rfu_active->pending_tx[i].len);
  }
  g_rfu_active->pending_tx_count = 0;
  g_rfu_active->pending_send = false;
}

// Account for consumed cycles and return if a serial IRQ should be raised.
bool rfu_update(unsigned cycles) {
  if (rfu_bus.attached) {
    rfu_bus.now += (uint64_t)cycles;
    link_bus_apply_due(&rfu_bus, rfu_on_bus_msg, g_rfu_active);
    rfu_flush_pending_tx();
    rfu_sync_bus();
  }

  if (rfu_comstate == RFU_COMSTATE_WAITEVENT) {
    if (!rfu_bus.attached) {
      /* Force receive packets so that we can perhaps abort the wait.
       * This helps minimize latency (otherwise we need to wait a full
       * frame!).
       *
       * REENTRANCY: netpacket_poll_receive synchronously dispatches to
       * the frontend's netplay code, which may then call back into our
       * netpacket_receive -> rfu_net_receive on the same thread.
       * rfu_net_receive freely mutates rfu_state, rfu_host, rfu_client,
       * rfu_peer_bcst[] and other rfu_* globals.  All reads below must
       * re-fetch these globals after this point - do NOT cache rfu_state
       * etc. into a local across this call. */
      rfu_poll_cycles += cycles;
      if (rfu_poll_cycles >= RFU_POLL_CYCLES) {
        rfu_poll_cycles = 0;
        netpacket_poll_receive();
      }
    }

    // Check if we are running our of time to respond.
    rfu_timeout_cycles -= MIN(cycles, rfu_timeout_cycles);
    rfu_resp_timeout   -= MIN(cycles, rfu_resp_timeout);
    rfu_late_cycles    -= MIN(cycles, rfu_late_cycles);

    // Wait for GBA to go into slave mode before finishing the wait!
    if ((read_ioreg(REG_SIOCNT) & 0x1) == 0) {
      if (rfu_state == RFU_STATE_IDLE) {
        // We are disconnected (most likely)
        rfu_buf[0] = 0x99660000 | (1 << 8) | RFU_CMD_RESP_DISC;
        rfu_buf[1] = 0xF;  // Reason disconnect (0), all slots disconnected?
        rfu_buf[2] = 0x80000000;
        rfu_cnt = 0;
        rfu_plen = 3;
        rfu_comstate = RFU_COMSTATE_WAITRESP;
        RFU_DEBUG_LOG("Wait command resp: disconnect\n");
      }
      else if (rfu_data_avail()) {
        // Some event is available!
        rfu_buf[0] = 0x99660000 | RFU_CMD_RESP_DATA;
        rfu_buf[1] = 0x80000000;
        rfu_cnt = 0;
        rfu_plen = 2;
        rfu_comstate = RFU_COMSTATE_WAITRESP;
      }
      else if (rfu_state == RFU_STATE_HOST && !rfu_resp_timeout && !rfu_host_late()) {
        // We "retransmitted" the message N times (not really, but the equivalent
        // time has elapsed) and we simulate a lack of client response.
        rfu_buf[0] = 0x99660000 | RFU_CMD_RESP_DATA | (1 << 8);
        rfu_buf[1] = 0x00000F0F;  // TODO: just using 4 slots for now
        rfu_buf[2] = 0x80000000;
        rfu_cnt = 0;
        rfu_plen = 3;
        // The late answers of steady clients will queue up (RFU_HOST_SLACK).
        {
          u32 i;
          for (i = 0; i < 4; i++)
            if (rfu_host_client_late(i) && rfu_host.clients[i].slack < 255)
              rfu_host.clients[i].slack++;
        }
        rfu_comstate = RFU_COMSTATE_WAITRESP;
      }
      else if (!rfu_timeout_cycles) {
        // We ran out of time, just return an "error" code
        rfu_buf[0] = 0x99660000 | RFU_CMD_RESP_TIMEO;
        rfu_buf[1] = 0x80000000;
        rfu_cnt = 0;
        rfu_plen = 2;
        rfu_comstate = RFU_COMSTATE_WAITRESP;
        RFU_DEBUG_LOG("Wait command resp: timeout\n");
      }
    }
  }

  if (rfu_comstate == RFU_COMSTATE_WAITRESP) {
    // Pushes command and data as an RFU-master back to the GBA.
    // Only if SO/SI are low and the device is active to receive stuff
    if ((read_ioreg(REG_SIOCNT) & 0xC) == 0 && (read_ioreg(REG_SIOCNT) & 0x80)) {
      // Write data into the "received" register and clear active bit.
      write_ioreg(REG_SIODATA32_H, rfu_buf[rfu_cnt] >> 16);
      write_ioreg(REG_SIODATA32_L, rfu_buf[rfu_cnt] & 0xffff);
      write_ioreg(REG_SIOCNT, (read_ioreg(REG_SIOCNT) & ~0x80));
      rfu_cnt++;
      // Go back to slave mode
      if (rfu_cnt == rfu_plen)
        rfu_comstate = RFU_COMSTATE_WAITCMD;
      return read_ioreg(REG_SIOCNT) & 0x4000;
    }
  }

  return false;
}

bool rfu_link_open(retro_environment_t env_cb) {
  struct retro_link_port_info info;
  rfu_link_close();
  rfu_ctx_init(g_rfu_active);
  memset(&info, 0, sizeof(info));
  info.port = 0u;
  info.protocol_id = "gba-rfu";
  info.desc = "GBA Wireless Adapter";
  info.clock_rate = LINK_GBA_CLOCK;
  info.max_ports = 32u;
  info.flags = RETRO_LINK_PORT_SHARED_MEDIUM;
  info.idle_ticks = 0u;

  if (!link_bus_open(&rfu_bus, env_cb, &info))
    return false;
  g_rfu_active->next_sync_tick = 0ULL;
  return true;
}

void rfu_link_close(void) {
  link_bus_close(&rfu_bus);
  g_rfu_active->next_sync_tick = 0ULL;
  g_rfu_active->had_initial_topo = false;
  g_rfu_active->in_transfer = false;
  g_rfu_active->pending_send = false;
  g_rfu_active->pending_tx_count = 0u;
}

bool rfu_link_is_attached(void) {
  return rfu_bus.attached;
}

void rfu_link_reset(void) {
  link_bus_reset_clock_edge(&rfu_bus);
  rfu_bus.queue_count = 0u;
  rfu_bus.held_count = 0u;
  g_rfu_active->next_sync_tick = rfu_bus.now;
  g_rfu_active->had_initial_topo = false;
  rfu_reset();
}

void rfu_link_frame_start(void) {
  if (!rfu_bus.attached)
    return;

  link_bus_frame_start(&rfu_bus, rfu_frame_safe_horizon(),
                       rfu_on_topo, g_rfu_active);

  if (!g_rfu_active->had_initial_topo && rfu_bus.iface.peers && rfu_bus.handle) {
    unsigned count = 0u;
    int id = rfu_bus.iface.peers(rfu_bus.handle, &count);
    if (id < 0)
      count = 0u;
    rfu_bus.self_id = id;
    rfu_bus.peers = count;
    rfu_on_topo(g_rfu_active, id, count, false);
  }

  link_bus_apply_due(&rfu_bus, rfu_on_bus_msg, g_rfu_active);

  if (rfu_bus.attached && rfu_bus.grant != RETRO_LINK_UNBOUNDED) {
    g_rfu_active->next_sync_tick = rfu_bus.grant;
    rfu_sync_bus();
  } else {
    g_rfu_active->next_sync_tick = rfu_bus.frame_end;
  }

  if (g_rfu_active == &g_rfu) {
    u32 nev = rfu_next_event();
    if (nev < execute_cycles)
      execute_cycles = nev;
  }
}

void rfu_link_frame_end(void) {
  if (!rfu_bus.attached)
    return;
  if (rfu_bus.frame_phase != LINK_PHASE_IN_FRAME)
    return;

  rfu_flush_pending_tx();
  link_bus_frame_end(&rfu_bus, rfu_frame_safe_horizon(),
                     rfu_on_topo, g_rfu_active);
  link_bus_apply_due(&rfu_bus, rfu_on_bus_msg, g_rfu_active);
}

u32 rfu_next_event(void) {
  uint64_t best = RETRO_LINK_UNBOUNDED;
  uint64_t now;
  uint64_t qtick;

  if (!rfu_bus.attached)
    return ~0U;
  if (g_rfu_active->pending_tx_count > 0u)
    return 0u;

  now = rfu_bus.now;

  qtick = link_bus_next_queue_tick(&rfu_bus);
  if (qtick < best)
    best = qtick;

  if (rfu_comstate == RFU_COMSTATE_WAITEVENT) {
    if (rfu_timeout_cycles > 0u && now + rfu_timeout_cycles < best)
      best = now + rfu_timeout_cycles;
    if (rfu_state == RFU_STATE_HOST) {
      if (rfu_resp_timeout > 0u && now + rfu_resp_timeout < best)
        best = now + rfu_resp_timeout;
      if (rfu_late_cycles > 0u && now + rfu_late_cycles < best)
        best = now + rfu_late_cycles;
    }
  }

  if (rfu_bus.grant != RETRO_LINK_UNBOUNDED &&
      rfu_bus.frame_phase == LINK_PHASE_IN_FRAME &&
      now < rfu_bus.frame_end) {
    uint64_t sync_t = g_rfu_active->next_sync_tick;
    if (rfu_bus.grant < sync_t)
      sync_t = rfu_bus.grant;
    if (sync_t < best)
      best = sync_t;
  }

  if (best == RETRO_LINK_UNBOUNDED)
    return ~0U;
  if (best <= now)
    return 0u;
  if (best - now >= (uint64_t)(~0U))
    return ~0U;
  return (u32)(best - now);
}

bool rfu_consume_pending_send(void) {
  bool had = g_rfu_active->pending_send;
  g_rfu_active->pending_send = false;
  return had;
}

size_t rfu_ctx_size(void) {
  return sizeof(struct rfu_ctx);
}

void rfu_ctx_init(struct rfu_ctx *ctx) {
  if (!ctx)
    return;
  memset(ctx, 0, sizeof(*ctx));
  link_bus_init(&ctx->bus);
  ctx->comstate = RFU_COMSTATE_RESET;
  ctx->state = RFU_STATE_IDLE;
  ctx->timeout = RFU_DEF_TIMEOUT;
  ctx->rtx_max = RFU_DEF_RTXMAX;
}

void rfu_set_active_ctx(struct rfu_ctx *ctx) {
  g_rfu_active = ctx ? ctx : &g_rfu;
}

u32 rfu_get_state(void) {
  return rfu_state;
}

u32 rfu_get_comstate(void) {
  return rfu_comstate;
}

u16 rfu_get_node_id(void) {
  return rfu_node_id;
}

u16 rfu_get_host_devid(void) {
  return rfu_host.devid;
}

u16 rfu_get_client_devid(void) {
  return rfu_client.devid;
}

u16 rfu_get_client_host_devid(void) {
  return rfu_client.host_devid;
}

const struct link_bus_state *rfu_get_link_bus(void) {
  return &rfu_bus;
}

static void rfu_clear_session_fields(struct rfu_ctx *ctx) {
  link_bus_forget(&ctx->bus);
  ctx->prev_data = 0u;
  ctx->comstate = RFU_COMSTATE_RESET;
  ctx->cnt = 0u;
  ctx->state = RFU_STATE_IDLE;
  memset(ctx->buf, 0, sizeof(ctx->buf));
  ctx->cmd = 0u;
  ctx->plen = 0u;
  ctx->timeout_cycles = 0u;
  ctx->resp_timeout = 0u;
  ctx->late_cycles = 0u;
  ctx->poll_cycles = 0u;
  ctx->timeout = RFU_DEF_TIMEOUT;
  ctx->rtx_max = RFU_DEF_RTXMAX;
  ctx->node_id = 0u;
  ctx->node_id_has_seat = false;
  memset(&ctx->tx_buf, 0, sizeof(ctx->tx_buf));
  memset(&ctx->host, 0, sizeof(ctx->host));
  memset(&ctx->client, 0, sizeof(ctx->client));
  memset(ctx->peer_bcst, 0, sizeof(ctx->peer_bcst));
  ctx->next_sync_tick = 0ULL;
  ctx->had_initial_topo = false;
  ctx->in_transfer = false;
  ctx->pending_send = false;
  memset(ctx->pending_tx, 0, sizeof(ctx->pending_tx));
  ctx->pending_tx_count = 0u;
}

static bool rfu_find_bin(const u8 *src, const uint8_t **out_data,
                         unsigned *out_len, bool *out_found) {
  unsigned doclen;
  const u8 *p;
  unsigned bufsz;
  unsigned hdr_off;

  *out_data = NULL;
  *out_len = 0u;
  *out_found = false;

  if (!src)
    return false;

  doclen = bson_read_u32(src);
  if (doclen < 5u)
    return false;

  p = bson_find_key(src, RFU_STATE_KEY);
  if (!p)
    return true;

  *out_found = true;
  if (!bson_contains_key(src, RFU_STATE_KEY, BSON_TYPE_BIN))
    return false;

  if (p < src + 4 || (unsigned)(p - src) > doclen ||
      doclen - (unsigned)(p - src) < 5u)
    return false;

  bufsz = bson_read_u32(p);
  hdr_off = (unsigned)((p + 5) - src);
  if (hdr_off > doclen || bufsz > doclen - hdr_off)
    return false;

  *out_data = (const uint8_t *)(p + 5);
  *out_len = bufsz;
  return true;
}

static bool rfu_unpack_state(const uint8_t *data, unsigned len,
                             struct rfu_ctx *ctx) {
  const uint8_t *rp;
  unsigned rem;
  u8 version;
  uint64_t bus_now;
  uint64_t bus_frame_edge;
  uint64_t bus_frame_end;
  uint64_t bus_pub_safe;
  int32_t bus_self_id;
  uint32_t bus_peers;
  u8 bus_frame_edge_known;
  uint64_t next_sync_tick;
  u8 had_initial_topo;
  u8 pending_send;
  u32 prev_data;
  u32 comstate;
  u32 cnt;
  u32 state;
  u8 cmd;
  u8 plen;
  u16 active_len;
  u32 timeout_cycles;
  u32 resp_timeout;
  u32 late_cycles;
  u32 poll_cycles;
  u8 timeout;
  u8 rtx_max;
  u16 node_id;
  u8 node_id_has_seat;
  u8 tx_blen;
  unsigned tx_words;
  u16 host_devid;
  u8 host_tx_ttl;
  u32 host_bdata[6];
  u16 client_devid;
  u16 client_clnum;
  u16 client_host_id;
  u16 client_host_devid;
  u8 client_frame_reads;
  const uint8_t *buf_ptr;
  const uint8_t *tx_ptr;
  const uint8_t *host_ptr;
  const uint8_t *cli_ptr;
  const uint8_t *bcst_ptr;
  const uint8_t *ptx_ptr;
  const uint8_t *q_ptr;
  size_t q_rem;
  size_t q_consumed;
  u8 client_pkt_count;
  u8 bcst_count;
  u8 ptx_count;
  uint32_t seen_slots;
  unsigned i;
  unsigned c;
  unsigned p;

  if (!data || len < RFU_STATE_HEADER_SIZE)
    return false;

  rp = data;
  rem = len;

  version = link_take8(&rp);
  if (version != RFU_STATE_VERSION)
    return false;

  bus_now = link_take64(&rp);
  bus_frame_edge = link_take64(&rp);
  bus_frame_end = link_take64(&rp);
  bus_pub_safe = link_take64(&rp);
  bus_self_id = (int32_t)link_take32(&rp);
  bus_peers = link_take32(&rp);
  bus_frame_edge_known = link_take8(&rp);
  if (bus_self_id < -1 || bus_self_id >= MAX_RFU_PEERS ||
      bus_peers > MAX_RFU_PEERS || bus_frame_edge_known > 1u ||
      (bus_self_id >= 0 && (uint32_t)bus_self_id >= bus_peers))
    return false;

  next_sync_tick = link_take64(&rp);
  had_initial_topo = link_take8(&rp);
  pending_send = link_take8(&rp);
  if (had_initial_topo > 1u || pending_send > 1u)
    return false;

  prev_data = link_take32(&rp);
  comstate = link_take32(&rp);
  cnt = link_take32(&rp);
  state = link_take32(&rp);
  cmd = link_take8(&rp);
  plen = link_take8(&rp);
  active_len = link_take16(&rp);

  if (comstate > RFU_COMSTATE_WAITRESP ||
      state > RFU_STATE_CLIENT ||
      cnt > 255u ||
      active_len > 255u)
    return false;

  if (comstate == RFU_COMSTATE_WAITDAT) {
    if (plen == 0u || cnt >= plen || active_len < cnt)
      return false;
  } else if (comstate == RFU_COMSTATE_RESPCMD) {
    if (cnt != 0u || active_len != plen)
      return false;
  } else if (comstate == RFU_COMSTATE_RESPDAT ||
             comstate == RFU_COMSTATE_WAITRESP) {
    if (plen == 0u || cnt >= plen || active_len != plen)
      return false;
  }

  timeout_cycles = link_take32(&rp);
  resp_timeout = link_take32(&rp);
  late_cycles = link_take32(&rp);
  poll_cycles = link_take32(&rp);
  timeout = link_take8(&rp);
  rtx_max = link_take8(&rp);
  node_id = link_take16(&rp);
  node_id_has_seat = link_take8(&rp);
  if (node_id_has_seat > 1u)
    return false;

  tx_blen = link_take8(&rp);
  if (tx_blen > 127u)
    return false;
  tx_words = ((unsigned)tx_blen + 3u) >> 2;
  if (tx_words > 23u)
    tx_words = 23u;

  host_devid = link_take16(&rp);
  host_tx_ttl = link_take8(&rp);
  for (i = 0u; i < 6u; i++)
    host_bdata[i] = link_take32(&rp);

  client_devid = link_take16(&rp);
  client_clnum = link_take16(&rp);
  client_host_id = link_take16(&rp);
  client_host_devid = link_take16(&rp);
  client_frame_reads = link_take8(&rp);
  if (client_clnum >= 4u)
    return false;

  rem -= RFU_STATE_HEADER_SIZE;

  if (rem < ((unsigned)active_len + tx_words) * 4u)
    return false;
  buf_ptr = rp;
  rp += (unsigned)active_len * 4u;
  tx_ptr = rp;
  rp += tx_words * 4u;
  rem -= ((unsigned)active_len + tx_words) * 4u;

  host_ptr = rp;
  for (c = 0u; c < 4u; c++) {
    u16 c_devid;
    u8 pkt_count;
    if (rem < 15u)
      return false;
    (void)link_take16(&rp); /* client_id */
    (void)link_take16(&rp); /* node_id */
    c_devid = link_take16(&rp);
    (void)link_take16(&rp); /* clttl */
    (void)link_take8(&rp);  /* qmin */
    (void)link_take8(&rp);  /* qreads */
    (void)link_take8(&rp);  /* qowed */
    (void)link_take16(&rp); /* recent */
    (void)link_take8(&rp);  /* slack */
    pkt_count = link_take8(&rp);
    rem -= 15u;

    if (pkt_count > RFU_PKT_QUEUE_SIZE)
      return false;
    if (c_devid == 0u && pkt_count != 0u)
      return false;

    for (p = 0u; p < pkt_count; p++) {
      u8 dlen;
      if (rem < 1u)
        return false;
      dlen = link_take8(&rp);
      rem -= 1u;
      if (dlen < 1u || dlen > 16u || (unsigned)dlen > rem)
        return false;
      rp += dlen;
      rem -= dlen;
    }
  }

  if (rem < 1u)
    return false;
  cli_ptr = rp;
  client_pkt_count = link_take8(&rp);
  rem -= 1u;
  if (client_pkt_count > RFU_PKT_QUEUE_SIZE)
    return false;
  for (p = 0u; p < client_pkt_count; p++) {
    u16 hblen;
    if (rem < 2u)
      return false;
    hblen = link_take16(&rp);
    rem -= 2u;
    if (hblen < 1u || hblen > sizeof(ctx->client.pkts[0].hdata) ||
        (unsigned)hblen > rem)
      return false;
    rp += hblen;
    rem -= hblen;
  }

  if (rem < 1u)
    return false;
  bcst_ptr = rp;
  bcst_count = link_take8(&rp);
  rem -= 1u;
  if (bcst_count > MAX_RFU_PEERS)
    return false;
  seen_slots = 0u;
  for (i = 0u; i < bcst_count; i++) {
    u8 slot;
    if (rem < 28u)
      return false;
    slot = link_take8(&rp);
    if (slot >= MAX_RFU_PEERS || (seen_slots & ((uint32_t)1u << slot)) != 0u)
      return false;
    seen_slots |= ((uint32_t)1u << slot);
    rp += 27u;
    rem -= 28u;
  }

  if (rem < 1u)
    return false;
  ptx_ptr = rp;
  ptx_count = link_take8(&rp);
  rem -= 1u;
  if (ptx_count > RFU_PENDING_TX_MAX)
    return false;
  for (i = 0u; i < ptx_count; i++) {
    u16 mlen;
    if (rem < 2u)
      return false;
    mlen = link_take16(&rp);
    rem -= 2u;
    if (mlen > LINK_BUS_MAX_MSG || (unsigned)mlen > rem)
      return false;
    rp += mlen;
    rem -= mlen;
  }

  q_ptr = rp;
  q_rem = (size_t)rem;
  q_consumed = 0u;
  if (!link_bus_load_queues(NULL, q_ptr, q_rem, &q_consumed))
    return false;
  if (q_consumed != q_rem)
    return false;

  if (!ctx)
    return true;

  /* Commit validated state into ctx without touching bus handle/iface/attached. */
  ctx->bus.now = bus_now;
  ctx->bus.frame_edge = bus_frame_edge;
  ctx->bus.frame_end = bus_frame_end;
  ctx->bus.published_safe_until = bus_pub_safe;
  ctx->bus.self_id = (int)bus_self_id;
  ctx->bus.peers = (unsigned)bus_peers;
  ctx->bus.frame_edge_known = (bus_frame_edge_known != 0u);
  ctx->bus.grant = RETRO_LINK_UNBOUNDED;
  ctx->bus.reported_local = 0ULL;
  ctx->bus.reported_local_known = false;
  ctx->bus.frame_phase = LINK_PHASE_AT_EDGE;

  ctx->next_sync_tick = next_sync_tick;
  ctx->had_initial_topo = (had_initial_topo != 0u);
  ctx->in_transfer = false;
  ctx->pending_send = (pending_send != 0u);

  ctx->prev_data = prev_data;
  ctx->comstate = comstate;
  ctx->cnt = cnt;
  ctx->state = state;
  ctx->cmd = cmd;
  ctx->plen = plen;
  ctx->timeout_cycles = timeout_cycles;
  ctx->resp_timeout = resp_timeout;
  ctx->late_cycles = late_cycles;
  ctx->poll_cycles = poll_cycles;
  ctx->timeout = timeout;
  ctx->rtx_max = rtx_max;
  ctx->node_id = node_id;
  ctx->node_id_has_seat = (node_id_has_seat != 0u);

  memset(ctx->buf, 0, sizeof(ctx->buf));
  rp = buf_ptr;
  for (i = 0u; i < (unsigned)active_len; i++)
    ctx->buf[i] = link_take32(&rp);

  memset(&ctx->tx_buf, 0, sizeof(ctx->tx_buf));
  ctx->tx_buf.blen = tx_blen;
  rp = tx_ptr;
  for (i = 0u; i < tx_words; i++)
    ctx->tx_buf.buf[i] = link_take32(&rp);

  memset(&ctx->host, 0, sizeof(ctx->host));
  ctx->host.devid = host_devid;
  ctx->host.tx_ttl = host_tx_ttl;
  for (i = 0u; i < 6u; i++)
    ctx->host.bdata[i] = host_bdata[i];

  rp = host_ptr;
  for (c = 0u; c < 4u; c++) {
    u8 pkt_count;
    ctx->host.clients[c].client_id = link_take16(&rp);
    ctx->host.clients[c].node_id = link_take16(&rp);
    ctx->host.clients[c].devid = link_take16(&rp);
    ctx->host.clients[c].clttl = link_take16(&rp);
    ctx->host.clients[c].qmin = link_take8(&rp);
    ctx->host.clients[c].qreads = link_take8(&rp);
    ctx->host.clients[c].qowed = link_take8(&rp);
    ctx->host.clients[c].recent = link_take16(&rp);
    ctx->host.clients[c].slack = link_take8(&rp);
    pkt_count = link_take8(&rp);
    ctx->host.clients[c].qhead = 0u;
    ctx->host.clients[c].qcount = pkt_count;
    for (p = 0u; p < pkt_count; p++) {
      u8 dlen = link_take8(&rp);
      ctx->host.clients[c].pkts[p].datalen = dlen;
      memcpy(ctx->host.clients[c].pkts[p].data, rp, dlen);
      rp += dlen;
    }
  }

  memset(&ctx->client, 0, sizeof(ctx->client));
  ctx->client.devid = client_devid;
  ctx->client.clnum = client_clnum;
  ctx->client.host_id = client_host_id;
  ctx->client.host_devid = client_host_devid;
  ctx->client.frame_reads = client_frame_reads;

  ctx->client.qhead = 0u;
  ctx->client.qcount = client_pkt_count;
  rp = cli_ptr + 1u;
  for (p = 0u; p < client_pkt_count; p++) {
    u16 hblen = link_take16(&rp);
    ctx->client.pkts[p].hblen = hblen;
    memcpy(ctx->client.pkts[p].hdata, rp, hblen);
    rp += hblen;
  }

  memset(ctx->peer_bcst, 0, sizeof(ctx->peer_bcst));
  rp = bcst_ptr + 1u;
  for (i = 0u; i < bcst_count; i++) {
    u8 slot = link_take8(&rp);
    ctx->peer_bcst[slot].valid = 1u;
    ctx->peer_bcst[slot].ttl = link_take8(&rp);
    ctx->peer_bcst[slot].device_id = link_take16(&rp);
    for (p = 0u; p < 6u; p++)
      ctx->peer_bcst[slot].data[p] = link_take32(&rp);
  }

  memset(ctx->pending_tx, 0, sizeof(ctx->pending_tx));
  ctx->pending_tx_count = ptx_count;
  rp = ptx_ptr + 1u;
  for (i = 0u; i < ptx_count; i++) {
    u16 mlen = link_take16(&rp);
    ctx->pending_tx[i].len = mlen;
    if (mlen > 0u) {
      memcpy(ctx->pending_tx[i].msg, rp, mlen);
      rp += mlen;
    }
  }

  link_bus_load_queues(&ctx->bus, q_ptr, q_rem, &q_consumed);
  return true;
}

bool rfu_check_savestate(const u8 *src) {
  const uint8_t *data;
  unsigned len;
  bool found;

  if (!rfu_find_bin(src, &data, &len, &found))
    return false;
  if (!found)
    return true;
  return rfu_unpack_state(data, len, NULL);
}

bool rfu_read_savestate(const u8 *src) {
  const uint8_t *data;
  unsigned len;
  bool found;

  if (!rfu_find_bin(src, &data, &len, &found))
    return false;
  if (!found) {
    rfu_clear_session_fields(g_rfu_active);
    return true;
  }
  return rfu_unpack_state(data, len, g_rfu_active);
}

unsigned rfu_write_savestate(u8 *dst, unsigned max_bytes) {
  const struct rfu_ctx *ctx = g_rfu_active;
  u16 active_len;
  u8 tx_blen;
  unsigned tx_words;
  u8 host_pkt_cnt[4];
  u8 cli_pkt_cnt;
  u8 bcst_cnt;
  u8 ptx_cnt;
  size_t q_bytes;
  unsigned payload_len;
  unsigned total_len;
  uint8_t *wp;
  size_t q_written;
  unsigned i;
  unsigned c;
  unsigned p;

  if (!ctx || !dst)
    return 0u;
  if (serial_mode == SERIAL_MODE_LINK_CABLE || link_sio_is_attached())
    return 0u;
  if (!ctx->bus.attached &&
      ctx->comstate == RFU_COMSTATE_RESET &&
      ctx->state == RFU_STATE_IDLE &&
      ctx->bus.queue_count == 0u &&
      ctx->bus.held_count == 0u &&
      ctx->pending_tx_count == 0u)
    return 0u;

  if (ctx->bus.self_id < -1 || ctx->bus.self_id >= MAX_RFU_PEERS ||
      ctx->bus.peers > MAX_RFU_PEERS ||
      ctx->comstate > RFU_COMSTATE_WAITRESP ||
      ctx->state > RFU_STATE_CLIENT ||
      ctx->client.clnum >= 4u ||
      ctx->pending_tx_count > RFU_PENDING_TX_MAX ||
      ctx->bus.queue_count > LINK_BUS_MAX_QUEUED ||
      ctx->bus.held_count > LINK_BUS_MAX_HELD)
    return 0u;

  if (ctx->comstate == RFU_COMSTATE_WAITDAT)
    active_len = (u16)MIN(ctx->cnt, 255u);
  else if (ctx->comstate == RFU_COMSTATE_RESPCMD ||
           ctx->comstate == RFU_COMSTATE_RESPDAT ||
           ctx->comstate == RFU_COMSTATE_WAITRESP)
    active_len = (u16)ctx->plen;
  else
    active_len = 0u;

  tx_blen = ctx->tx_buf.blen;
  if (tx_blen > 127u)
    return 0u;
  tx_words = ((unsigned)tx_blen + 3u) >> 2;
  if (tx_words > 23u)
    tx_words = 23u;

  payload_len = RFU_STATE_HEADER_SIZE + ((unsigned)active_len + tx_words) * 4u;

  for (c = 0u; c < 4u; c++) {
    u8 qcnt = ctx->host.clients[c].qcount;
    u8 qhead = ctx->host.clients[c].qhead;
    if (qcnt > RFU_PKT_QUEUE_SIZE)
      return 0u;
    payload_len += 15u;
    for (p = 0u; p < qcnt; p++) {
      unsigned idx = ((unsigned)qhead + p) & RFU_PKT_QUEUE_MASK;
      u32 dlen = ctx->host.clients[c].pkts[idx].datalen;
      if (dlen < 1u || dlen > 16u || ctx->host.clients[c].devid == 0u)
        return 0u;
      payload_len += 1u + (unsigned)dlen;
    }
    host_pkt_cnt[c] = qcnt;
  }

  if (ctx->client.qcount > RFU_PKT_QUEUE_SIZE)
    return 0u;
  cli_pkt_cnt = ctx->client.qcount;
  payload_len += 1u;
  for (p = 0u; p < cli_pkt_cnt; p++) {
    unsigned idx = ((unsigned)ctx->client.qhead + p) & RFU_PKT_QUEUE_MASK;
    u16 hblen = ctx->client.pkts[idx].hblen;
    if (hblen < 1u || hblen > sizeof(ctx->client.pkts[idx].hdata))
      return 0u;
    payload_len += 2u + (unsigned)hblen;
  }

  bcst_cnt = 0u;
  payload_len += 1u;
  for (i = 0u; i < MAX_RFU_PEERS; i++) {
    if (ctx->peer_bcst[i].valid) {
      bcst_cnt++;
      payload_len += 28u;
    }
  }

  ptx_cnt = ctx->pending_tx_count;
  payload_len += 1u;
  for (i = 0u; i < ptx_cnt; i++) {
    u16 mlen = ctx->pending_tx[i].len;
    if (mlen > LINK_BUS_MAX_MSG)
      return 0u;
    payload_len += 2u + (unsigned)mlen;
  }

  q_bytes = 4u;
  for (i = 0u; i < ctx->bus.queue_count; i++) {
    if (ctx->bus.queue[i].len > LINK_BUS_MAX_MSG)
      return 0u;
    q_bytes += 14u + (size_t)ctx->bus.queue[i].len;
  }
  for (i = 0u; i < ctx->bus.held_count; i++) {
    if (ctx->bus.held[i].len > LINK_BUS_MAX_MSG)
      return 0u;
    q_bytes += 14u + (size_t)ctx->bus.held[i].len;
  }
  payload_len += (unsigned)q_bytes;

  total_len = 1u + (unsigned)sizeof(RFU_STATE_KEY) + 4u + 1u + payload_len;
  if (total_len > max_bytes)
    return 0u;

  wp = dst;
  *wp++ = BSON_TYPE_BIN;
  memcpy(wp, RFU_STATE_KEY, sizeof(RFU_STATE_KEY));
  wp += sizeof(RFU_STATE_KEY);
  link_put32(&wp, (uint32_t)payload_len);
  *wp++ = 0u;

  link_put8(&wp, RFU_STATE_VERSION);
  link_put64(&wp, ctx->bus.now);
  link_put64(&wp, ctx->bus.frame_edge);
  link_put64(&wp, ctx->bus.frame_end);
  link_put64(&wp, ctx->bus.published_safe_until);
  link_put32(&wp, (uint32_t)(int32_t)ctx->bus.self_id);
  link_put32(&wp, (uint32_t)ctx->bus.peers);
  link_put8(&wp, ctx->bus.frame_edge_known ? 1u : 0u);

  link_put64(&wp, ctx->next_sync_tick);
  link_put8(&wp, ctx->had_initial_topo ? 1u : 0u);
  link_put8(&wp, ctx->pending_send ? 1u : 0u);

  link_put32(&wp, ctx->prev_data);
  link_put32(&wp, ctx->comstate);
  link_put32(&wp, ctx->cnt);
  link_put32(&wp, ctx->state);
  link_put8(&wp, ctx->cmd);
  link_put8(&wp, ctx->plen);
  link_put16(&wp, active_len);

  link_put32(&wp, ctx->timeout_cycles);
  link_put32(&wp, ctx->resp_timeout);
  link_put32(&wp, ctx->late_cycles);
  link_put32(&wp, ctx->poll_cycles);
  link_put8(&wp, ctx->timeout);
  link_put8(&wp, ctx->rtx_max);
  link_put16(&wp, ctx->node_id);
  link_put8(&wp, ctx->node_id_has_seat ? 1u : 0u);

  link_put8(&wp, tx_blen);

  link_put16(&wp, ctx->host.devid);
  link_put8(&wp, ctx->host.tx_ttl);
  for (i = 0u; i < 6u; i++)
    link_put32(&wp, ctx->host.bdata[i]);

  link_put16(&wp, ctx->client.devid);
  link_put16(&wp, ctx->client.clnum);
  link_put16(&wp, ctx->client.host_id);
  link_put16(&wp, ctx->client.host_devid);
  link_put8(&wp, ctx->client.frame_reads);

  for (i = 0u; i < (unsigned)active_len; i++)
    link_put32(&wp, ctx->buf[i]);
  for (i = 0u; i < tx_words; i++)
    link_put32(&wp, ctx->tx_buf.buf[i]);

  for (c = 0u; c < 4u; c++) {
    link_put16(&wp, ctx->host.clients[c].client_id);
    link_put16(&wp, ctx->host.clients[c].node_id);
    link_put16(&wp, ctx->host.clients[c].devid);
    link_put16(&wp, ctx->host.clients[c].clttl);
    link_put8(&wp, ctx->host.clients[c].qmin);
    link_put8(&wp, ctx->host.clients[c].qreads);
    link_put8(&wp, ctx->host.clients[c].qowed);
    link_put16(&wp, ctx->host.clients[c].recent);
    link_put8(&wp, ctx->host.clients[c].slack);
    link_put8(&wp, host_pkt_cnt[c]);
    {
      u8 qhead = ctx->host.clients[c].qhead;
      for (p = 0u; p < host_pkt_cnt[c]; p++) {
        unsigned idx = ((unsigned)qhead + p) & RFU_PKT_QUEUE_MASK;
        u32 dlen = ctx->host.clients[c].pkts[idx].datalen;
        link_put8(&wp, (u8)dlen);
        memcpy(wp, ctx->host.clients[c].pkts[idx].data, dlen);
        wp += dlen;
      }
    }
  }

  link_put8(&wp, cli_pkt_cnt);
  for (p = 0u; p < cli_pkt_cnt; p++) {
    unsigned idx = ((unsigned)ctx->client.qhead + p) & RFU_PKT_QUEUE_MASK;
    u16 hblen = ctx->client.pkts[idx].hblen;
    link_put16(&wp, hblen);
    memcpy(wp, ctx->client.pkts[idx].hdata, hblen);
    wp += hblen;
  }

  link_put8(&wp, bcst_cnt);
  for (i = 0u; i < MAX_RFU_PEERS; i++) {
    if (ctx->peer_bcst[i].valid) {
      link_put8(&wp, (u8)i);
      link_put8(&wp, ctx->peer_bcst[i].ttl);
      link_put16(&wp, ctx->peer_bcst[i].device_id);
      for (p = 0u; p < 6u; p++)
        link_put32(&wp, ctx->peer_bcst[i].data[p]);
    }
  }

  link_put8(&wp, ptx_cnt);
  for (i = 0u; i < ptx_cnt; i++) {
    u16 mlen = ctx->pending_tx[i].len;
    link_put16(&wp, mlen);
    if (mlen > 0u) {
      memcpy(wp, ctx->pending_tx[i].msg, mlen);
      wp += mlen;
    }
  }

  q_written = link_bus_save_queues(&ctx->bus, wp, q_bytes);
  if (q_written != q_bytes)
    return 0u;
  wp += q_written;

  return (unsigned)(wp - dst);
}

