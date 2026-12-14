/* Link bus & GBA serial regression harness.
 * Usage: link_test <bus|bus_shared|serial_fix|sio_multi|sio_normal|sio_gpio|sio_topo|sio_state|core_lifecycle|rfu_bus|rfu_state> */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libretro.h"
#include "link_bus.h"
#include "link_sio.h"
#include "common.h"

#define LINK_TEST_ROM_PATH "link_test_rom.gba"

extern cpu_alert_type __real_write_siocnt(u16 value);
extern u32 function_cc __real_update_gba(int remaining_cycles);

#define MAX_MOCK_ADVANCES 64
#define MAX_MOCK_SENT     64
#define MAX_MOCK_INBOX    64
#define MAX_APPLIED       64
#define MAX_TOPO_EVENTS   32

struct mock_advance_rec
{
   uint64_t local_tick;
   uint64_t safe_tick;
   uint64_t request_tick;
   uint64_t grant;
   uint32_t wake_flags;
};

struct mock_sent_rec
{
   uint64_t stamp;
   unsigned to;
   size_t len;
   uint8_t data[RETRO_LINK_MAX_PAYLOAD];
   unsigned advance_count_at_send;
};

struct mock_inbox_rec
{
   uint64_t tick;
   unsigned from;
   size_t len;
   uint8_t data[256];
};

struct mock_link_env
{
   bool allow_link;
   bool attached;
   bool in_frame;
   bool cabled_to_nothing;
   bool force_detached;
   int self_id;
   unsigned peers;
   uint32_t pending_wake;

   bool env_port_list_valid;
   unsigned env_port_num;
   char env_protocol_id[32];
   uint64_t env_clock_rate;
   unsigned env_max_ports;
   unsigned env_flags;

   unsigned attach_calls;
   unsigned detach_calls;
   unsigned frame_advances;

   bool has_last_local;
   uint64_t last_local;
   bool has_last_safe;
   uint64_t last_safe;
   bool has_last_grant;
   uint64_t last_grant;
   uint64_t last_request;

   bool has_frame_start;
   uint64_t frame_start_local;
   bool has_prev_frame_end;
   uint64_t prev_frame_end_local;
   bool span_valid;
   uint64_t frame_span;
   uint64_t frame_anchor;

   struct {
      uint64_t start_local;
      uint64_t end_local;
      uint64_t end_request;
      unsigned advances;
   } frame_records[16];
   unsigned frame_record_count;

   unsigned breaches;

   struct mock_advance_rec advances[MAX_MOCK_ADVANCES];
   unsigned advance_count;

   struct mock_sent_rec sent[MAX_MOCK_SENT];
   unsigned sent_count;

   struct mock_inbox_rec inbox[MAX_MOCK_INBOX];
   unsigned inbox_count;
};

struct test_applied_rec
{
   uint64_t tick;
   unsigned from;
   size_t len;
   uint8_t data[LINK_BUS_MAX_MSG];
};

struct test_topo_rec
{
   int self_id;
   unsigned peers;
   bool detached;
};

struct test_cb_log
{
   struct test_applied_rec applied[MAX_APPLIED];
   unsigned applied_count;
   struct test_topo_rec topo[MAX_TOPO_EVENTS];
   unsigned topo_count;
};

static struct mock_link_env g_mock;
static int g_mock_port_handle = 1;
static int fails = 0;

static void check(const char *what, int cond)
{
   printf("%s %s\n", cond ? "ok  " : "FAIL", what);
   if (!cond)
      fails++;
}

static void mock_reset(bool allow_link)
{
   memset(&g_mock, 0, sizeof(g_mock));
   g_mock.allow_link = allow_link;
   g_mock.self_id    = -1;
   g_mock.peers      = 0;
}

static void mock_begin_frame(void)
{
   g_mock.in_frame        = true;
   g_mock.has_frame_start = false;
   g_mock.frame_advances  = 0;
}

static void mock_end_frame(void)
{
   if (g_mock.has_frame_start && g_mock.has_last_local)
   {
      if (g_mock.frame_record_count < 16)
      {
         unsigned idx = g_mock.frame_record_count++;
         g_mock.frame_records[idx].start_local = g_mock.frame_start_local;
         g_mock.frame_records[idx].end_local   = g_mock.last_local;
         g_mock.frame_records[idx].end_request = g_mock.last_request;
         g_mock.frame_records[idx].advances    = g_mock.frame_advances;
      }
      g_mock.prev_frame_end_local = g_mock.last_local;
      g_mock.has_prev_frame_end   = true;
      if (g_mock.last_local > g_mock.frame_start_local)
      {
         g_mock.frame_span = g_mock.last_local - g_mock.frame_start_local;
         g_mock.span_valid = true;
      }
   }
   g_mock.in_frame = false;
}

static void mock_enqueue_msg(uint64_t tick, unsigned from,
      const void *data, size_t len)
{
   unsigned pos;
   unsigned i;
   if (g_mock.inbox_count >= MAX_MOCK_INBOX || len > sizeof(g_mock.inbox[0].data))
      return;
   pos = g_mock.inbox_count;
   for (i = 0; i < g_mock.inbox_count; i++)
   {
      if (tick < g_mock.inbox[i].tick ||
          (tick == g_mock.inbox[i].tick && from < g_mock.inbox[i].from))
      {
         pos = i;
         break;
      }
   }
   if (pos < g_mock.inbox_count)
      memmove(&g_mock.inbox[pos + 1], &g_mock.inbox[pos],
            (g_mock.inbox_count - pos) * sizeof(g_mock.inbox[0]));
   g_mock.inbox[pos].tick = tick;
   g_mock.inbox[pos].from = from;
   g_mock.inbox[pos].len  = len;
   if (len > 0 && data)
      memcpy(g_mock.inbox[pos].data, data, len);
   g_mock.inbox_count++;
}

static retro_link_port_t *RETRO_CALLCONV mock_attach(unsigned port,
      const char *protocol_id, uint64_t clock_rate)
{
   if (!g_mock.allow_link || !protocol_id || clock_rate == 0)
      return NULL;
   if (!g_mock.env_port_list_valid ||
       g_mock.env_port_num != port ||
       strcmp(g_mock.env_protocol_id, protocol_id) != 0 ||
       g_mock.env_clock_rate != clock_rate)
   {
      g_mock.breaches++;
      return NULL;
   }
   g_mock.attached = true;
   g_mock.attach_calls++;
   return (retro_link_port_t *)&g_mock_port_handle;
}

static void RETRO_CALLCONV mock_detach(retro_link_port_t *handle)
{
   if (handle != (retro_link_port_t *)&g_mock_port_handle || !g_mock.attached)
   {
      g_mock.breaches++;
      return;
   }
   g_mock.attached = false;
   g_mock.detach_calls++;
}

static int RETRO_CALLCONV mock_peers(retro_link_port_t *handle, unsigned *count)
{
   if (handle != (retro_link_port_t *)&g_mock_port_handle || !g_mock.attached)
   {
      if (count)
         *count = 0;
      return -1;
   }
   if (g_mock.cabled_to_nothing || g_mock.self_id < 0)
   {
      if (count)
         *count = 0;
      return -1;
   }
   if (count)
      *count = g_mock.peers;
   return g_mock.self_id;
}

static bool RETRO_CALLCONV mock_send_msg(retro_link_port_t *handle,
      uint64_t tick, unsigned to, const void *buf, size_t len)
{
   if (handle != (retro_link_port_t *)&g_mock_port_handle || !g_mock.attached)
   {
      g_mock.breaches++;
      return false;
   }
   if (!g_mock.in_frame)
      g_mock.breaches++;
   if (len > RETRO_LINK_MAX_PAYLOAD || (!buf && len > 0))
   {
      g_mock.breaches++;
      return false;
   }
   if (g_mock.has_last_local && tick < g_mock.last_local)
      g_mock.breaches++;
   if (g_mock.has_last_safe && tick < g_mock.last_safe)
      g_mock.breaches++;

   if (g_mock.sent_count < MAX_MOCK_SENT)
   {
      struct mock_sent_rec *rec = &g_mock.sent[g_mock.sent_count++];
      rec->stamp                 = tick;
      rec->to                    = to;
      rec->len                   = len;
      rec->advance_count_at_send = g_mock.advance_count;
      if (len > 0)
         memcpy(rec->data, buf, len);
   }
   return true;
}

static bool mock_msg_receivable(const struct mock_inbox_rec *m)
{
   if (!g_mock.has_last_grant)
      return false;
   if (g_mock.last_grant == RETRO_LINK_UNBOUNDED)
      return true;
   return m->tick < g_mock.last_grant;
}

static bool RETRO_CALLCONV mock_recv_msg(retro_link_port_t *handle,
      uint64_t *tick, unsigned *from, void *buf, size_t *len)
{
   struct mock_inbox_rec *m;
   if (handle != (retro_link_port_t *)&g_mock_port_handle || !g_mock.attached)
   {
      g_mock.breaches++;
      if (len)
         *len = 0;
      return false;
   }
   if (!g_mock.in_frame)
      g_mock.breaches++;
   if (g_mock.inbox_count == 0 || !mock_msg_receivable(&g_mock.inbox[0]))
   {
      if (len)
         *len = 0;
      return false;
   }
   m = &g_mock.inbox[0];
   if (!buf)
   {
      if (tick)
         *tick = m->tick;
      if (from)
         *from = m->from;
      g_mock.inbox_count--;
      if (g_mock.inbox_count > 0)
         memmove(&g_mock.inbox[0], &g_mock.inbox[1],
               g_mock.inbox_count * sizeof(g_mock.inbox[0]));
      return true;
   }
   if (!len)
      return false;
   if (*len < m->len)
   {
      *len = m->len;
      return false;
   }
   if (m->len > 0)
      memcpy(buf, m->data, m->len);
   *len = m->len;
   if (tick)
      *tick = m->tick;
   if (from)
      *from = m->from;
   g_mock.inbox_count--;
   if (g_mock.inbox_count > 0)
      memmove(&g_mock.inbox[0], &g_mock.inbox[1],
            g_mock.inbox_count * sizeof(g_mock.inbox[0]));
   return true;
}

static uint64_t RETRO_CALLCONV mock_advance(retro_link_port_t *handle,
      uint64_t local_tick, uint64_t safe_tick, uint64_t request_tick,
      uint32_t *wake_flags)
{
   uint64_t grant;
   uint32_t out_wake = RETRO_LINK_WAKE_NONE;

   if (handle != (retro_link_port_t *)&g_mock_port_handle || !g_mock.attached)
   {
      g_mock.breaches++;
      if (wake_flags)
         *wake_flags = RETRO_LINK_WAKE_DETACHED;
      return RETRO_LINK_UNBOUNDED;
   }
   if (!g_mock.in_frame)
      g_mock.breaches++;
   if (safe_tick < local_tick)
      g_mock.breaches++;
   if (request_tick < local_tick)
      g_mock.breaches++;
   if (g_mock.has_last_local && local_tick < g_mock.last_local)
      g_mock.breaches++;
   if (g_mock.has_last_safe && safe_tick < g_mock.last_safe)
      g_mock.breaches++;
   if (request_tick > safe_tick)
      g_mock.breaches++;

   if (!g_mock.has_frame_start)
   {
      g_mock.has_frame_start   = true;
      g_mock.frame_start_local = local_tick;
      g_mock.frame_anchor      = local_tick;
      if (g_mock.has_prev_frame_end && local_tick != g_mock.prev_frame_end_local)
         g_mock.breaches++;
   }
   if (g_mock.span_valid &&
       request_tick > g_mock.frame_anchor + g_mock.frame_span)
   {
      g_mock.breaches++;
   }

   if (g_mock.force_detached)
   {
      grant = RETRO_LINK_UNBOUNDED;
      if (wake_flags)
         out_wake = RETRO_LINK_WAKE_DETACHED;
   }
   else if (g_mock.cabled_to_nothing)
   {
      grant = RETRO_LINK_UNBOUNDED;
      if (wake_flags)
      {
         out_wake            = g_mock.pending_wake;
         g_mock.pending_wake = RETRO_LINK_WAKE_NONE;
      }
   }
   else
   {
      grant = request_tick;
      if (g_mock.has_last_grant &&
          g_mock.last_grant != RETRO_LINK_UNBOUNDED &&
          grant < g_mock.last_grant)
         grant = g_mock.last_grant;

      if (g_mock.inbox_count > 0 && g_mock.inbox[0].tick < grant)
         g_mock.pending_wake |= RETRO_LINK_WAKE_MESSAGE;

      if (wake_flags)
      {
         out_wake            = g_mock.pending_wake;
         g_mock.pending_wake = RETRO_LINK_WAKE_NONE;
      }
   }

   if (wake_flags)
      *wake_flags = out_wake;

   g_mock.last_local     = local_tick;
   g_mock.has_last_local = true;
   g_mock.last_safe      = safe_tick;
   g_mock.has_last_safe  = true;
   g_mock.last_grant     = grant;
   g_mock.has_last_grant = true;
   g_mock.last_request   = request_tick;
   g_mock.frame_advances++;

   if (g_mock.advance_count < MAX_MOCK_ADVANCES)
   {
      struct mock_advance_rec *rec = &g_mock.advances[g_mock.advance_count++];
      rec->local_tick   = local_tick;
      rec->safe_tick    = safe_tick;
      rec->request_tick = request_tick;
      rec->grant        = grant;
      rec->wake_flags   = out_wake;
   }

   return grant;
}

static void RETRO_CALLCONV mock_advance_multi(
      struct retro_link_wait *const *waits, unsigned count)
{
   unsigned i;
   for (i = 0; i < count; i++)
   {
      uint32_t wake = waits[i]->wake_flags;
      waits[i]->grant = mock_advance(waits[i]->handle,
            waits[i]->local_tick, waits[i]->safe_tick,
            waits[i]->request_tick,
            wake != RETRO_LINK_WAKE_NONE ? &wake : NULL);
      if (waits[i]->wake_flags != RETRO_LINK_WAKE_NONE)
         waits[i]->wake_flags = wake;
   }
}

static const void *RETRO_CALLCONV mock_peek(retro_link_port_t *handle,
      uint64_t *tick, unsigned *from, size_t *len)
{
   const struct mock_inbox_rec *m;
   if (handle != (retro_link_port_t *)&g_mock_port_handle || !g_mock.attached)
   {
      if (len)
         *len = 0;
      return NULL;
   }
   if (g_mock.inbox_count == 0 || !mock_msg_receivable(&g_mock.inbox[0]))
   {
      if (len)
         *len = 0;
      return NULL;
   }
   m = &g_mock.inbox[0];
   if (tick)
      *tick = m->tick;
   if (from)
      *from = m->from;
   if (len)
      *len = m->len;
   return m->data;
}

static bool RETRO_CALLCONV mock_env_cb(unsigned cmd, void *data)
{
   if (cmd == RETRO_ENVIRONMENT_GET_LINK_INTERFACE)
   {
      struct retro_link_interface *iface = (struct retro_link_interface *)data;
      if (!g_mock.allow_link || !iface || iface->interface_version == 0)
         return false;
      if (iface->ports && iface->ports[0] && !iface->ports[1])
      {
         g_mock.env_port_list_valid = true;
         g_mock.env_port_num        = iface->ports[0]->port;
         snprintf(g_mock.env_protocol_id, sizeof(g_mock.env_protocol_id),
               "%s", iface->ports[0]->protocol_id ? iface->ports[0]->protocol_id : "");
         g_mock.env_clock_rate      = iface->ports[0]->clock_rate;
         g_mock.env_max_ports       = iface->ports[0]->max_ports;
         g_mock.env_flags           = iface->ports[0]->flags;
      }
      iface->interface_version = RETRO_LINK_INTERFACE_VERSION;
      iface->attach            = mock_attach;
      iface->detach            = mock_detach;
      iface->peers             = mock_peers;
      iface->send_msg          = mock_send_msg;
      iface->recv_msg          = mock_recv_msg;
      iface->advance           = mock_advance;
      iface->advance_multi     = mock_advance_multi;
      iface->peek              = mock_peek;
      return true;
   }
   return false;
}

static void test_msg_cb(void *ctx, uint64_t tick, unsigned from,
      const uint8_t *msg, size_t len)
{
   struct test_cb_log *log = (struct test_cb_log *)ctx;
   if (log->applied_count < MAX_APPLIED)
   {
      struct test_applied_rec *r = &log->applied[log->applied_count++];
      r->tick = tick;
      r->from = from;
      r->len  = len;
      if (len > 0 && msg && len <= sizeof(r->data))
         memcpy(r->data, msg, len);
   }
}

static void test_topo_cb(void *ctx, int self_id, unsigned peers, bool detached)
{
   struct test_cb_log *log = (struct test_cb_log *)ctx;
   if (log->topo_count < MAX_TOPO_EVENTS)
   {
      struct test_topo_rec *r = &log->topo[log->topo_count++];
      r->self_id  = self_id;
      r->peers    = peers;
      r->detached = detached;
   }
}

static void test_bus_frame_span_and_overshoot(void)
{
   static struct link_bus_state st;
   static struct test_cb_log log;
   struct retro_link_port_info info;
   const uint8_t msg1[4] = { 1, 2, 3, 4 };
   const uint8_t msg2[4] = { 5, 6, 7, 8 };
   unsigned fstart_idx[3];
   unsigned fend_idx[3];
   int f;

   mock_reset(true);
   g_mock.self_id = 0;
   g_mock.peers   = 2;
   memset(&log, 0, sizeof(log));
   memset(&info, 0, sizeof(info));
   info.port        = 0;
   info.protocol_id = RETRO_LINK_PROTOCOL_GBA_SIO;
   info.desc        = "GBA Link Cable";
   info.clock_rate  = LINK_GBA_CLOCK;
   info.max_ports   = 4;

   link_bus_init(&st);
   check("open succeeds", link_bus_open(&st, mock_env_cb, &info));

   for (f = 0; f < 3; f++)
   {
      mock_begin_frame();
      fstart_idx[f] = g_mock.advance_count;
      link_bus_frame_start(&st, 64, test_topo_cb, &log);

      if (f == 0)
      {
         /* Frame 1: advance by 280930 (+34 overshoot), send during overshoot */
         st.now += 280930ULL;
         link_bus_advance_to(&st, st.now, 64, test_topo_cb, &log);
         link_bus_send(&st, st.now, RETRO_LINK_BROADCAST, msg1, sizeof(msg1));
         check("overshoot send is held in frame 1",
               g_mock.sent_count == 0 && st.held_count == 1);
      }
      else if (f == 1)
      {
         /* Frame 2: verify both held sends flushed immediately after frame 2 start */
         check("held sends flushed right after frame 2 start",
               g_mock.sent_count == 2 && st.held_count == 0);
         check("held send 1 flushed after frame 2 start advance with safe stamp",
               g_mock.sent_count >= 1 &&
               g_mock.sent[0].advance_count_at_send == fstart_idx[1] + 1 &&
               g_mock.sent[0].stamp >= st.published_safe_until);
         check("held send 2 flushed after frame 2 start advance with safe stamp",
               g_mock.sent_count >= 2 &&
               g_mock.sent[1].advance_count_at_send == fstart_idx[1] + 1 &&
               g_mock.sent[1].stamp >= st.published_safe_until);
         st.now += LINK_GBA_FRAME_SPAN;
         link_bus_advance_to(&st, st.now, 64, test_topo_cb, &log);
      }
      else
      {
         st.now = (uint64_t)(f + 1) * LINK_GBA_FRAME_SPAN;
         link_bus_advance_to(&st, st.now, 64, test_topo_cb, &log);
      }

      fend_idx[f] = g_mock.advance_count;
      link_bus_frame_end(&st, 64, test_topo_cb, &log);
      mock_end_frame();

      if (f == 0)
      {
         /* Also test send outside frame between frame 1 end and frame 2 start */
         link_bus_send(&st, st.now + 10, RETRO_LINK_BROADCAST, msg2, sizeof(msg2));
         check("out-of-frame send is held",
               g_mock.sent_count == 0 && st.held_count == 2);
      }
   }

   check("frame 1 start local_tick == 0",
         g_mock.advances[fstart_idx[0]].local_tick == 0);
   check("frame 2 start local_tick == 280896",
         g_mock.advances[fstart_idx[1]].local_tick == 280896ULL);
   check("frame 3 start local_tick == 561792",
         g_mock.advances[fstart_idx[2]].local_tick == 561792ULL);

   check("frame 1 end local == request == 280896",
         g_mock.advances[fend_idx[0]].local_tick == 280896ULL &&
         g_mock.advances[fend_idx[0]].request_tick == 280896ULL);
   check("frame 2 end local == request == 561792",
         g_mock.advances[fend_idx[1]].local_tick == 561792ULL &&
         g_mock.advances[fend_idx[1]].request_tick == 561792ULL);
   check("frame 3 end local == request == 842688",
         g_mock.advances[fend_idx[2]].local_tick == 842688ULL &&
         g_mock.advances[fend_idx[2]].request_tick == 842688ULL);

   check("zero env 109 breaches in frame span & overshoot test",
         g_mock.breaches == 0);

   link_bus_close(&st);
}

static void test_bus_landing_order_and_strict_grant(void)
{
   static struct link_bus_state st;
   static struct test_cb_log log;
   struct retro_link_port_info info;
   const uint8_t m500[4] = { 0x50, 0x05, 0, 1 };
   const uint8_t m400[4] = { 0x40, 0x04, 0, 2 };
   const uint8_t m450_big[LINK_BUS_MAX_MSG + 4] = { 0xFF };
   const uint8_t m460a[4] = { 0xA1, 0, 0, 0 };
   const uint8_t m460b[4] = { 0xB2, 0, 0, 0 };

   mock_reset(true);
   g_mock.self_id = 0;
   g_mock.peers   = 3;
   memset(&log, 0, sizeof(log));
   memset(&info, 0, sizeof(info));
   info.port        = 0;
   info.protocol_id = RETRO_LINK_PROTOCOL_GBA_SIO;
   info.desc        = "GBA Link Cable";
   info.clock_rate  = LINK_GBA_CLOCK;
   info.max_ports   = 4;

   link_bus_init(&st);
   check("open succeeds (landing order)", link_bus_open(&st, mock_env_cb, &info));

   mock_enqueue_msg(500, 1, m500, sizeof(m500));
   mock_enqueue_msg(400, 2, m400, sizeof(m400));

   mock_begin_frame();
   link_bus_frame_start(&st, 1000, test_topo_cb, &log);
   check("nothing queued at frame start grant 0", st.queue_count == 0);

   link_bus_advance_to(&st, 400, 1000, test_topo_cb, &log);
   check("advance to 400 does NOT deliver tick 400 (strict < grant)",
         st.queue_count == 0);

   link_bus_advance_to(&st, 401, 1000, test_topo_cb, &log);
   check("advance to 401 delivers tick 400 only",
         st.queue_count == 1 &&
         st.queue[0].tick == 400 &&
         st.queue[0].from == 2);

   st.now = 399;
   link_bus_apply_due(&st, test_msg_cb, &log);
   check("apply_due does not apply tick 400 before st.now == 400",
         log.applied_count == 0 && st.queue_count == 1);

   st.now = 400;
   link_bus_apply_due(&st, test_msg_cb, &log);
   check("apply_due applies tick 400 at st.now == 400",
         log.applied_count == 1 &&
         log.applied[0].tick == 400 &&
         log.applied[0].from == 2 &&
         log.applied[0].data[0] == 0x40 &&
         st.queue_count == 0);

   /* Also verify oversized drain + same-(tick, from) arrival order preservation */
   mock_enqueue_msg(450, 1, m450_big, sizeof(m450_big));
   mock_enqueue_msg(460, 1, m460a, sizeof(m460a));
   mock_enqueue_msg(460, 1, m460b, sizeof(m460b));

   link_bus_advance_to(&st, 500, 1000, test_topo_cb, &log);
   check("advance to 500 delivers 460s after draining oversized 450, not 500",
         st.queue_count == 2 &&
         st.queue[0].tick == 460 && st.queue[0].msg[0] == 0xA1 &&
         st.queue[1].tick == 460 && st.queue[1].msg[0] == 0xB2);

   check("next_queue_tick reports earliest queued tick",
         link_bus_next_queue_tick(&st) == 460);

   st.now = 460;
   link_bus_apply_due(&st, test_msg_cb, &log);
   check("same-(tick,from) arrival order preserved on apply",
         log.applied_count == 3 &&
         log.applied[1].data[0] == 0xA1 &&
         log.applied[2].data[0] == 0xB2);

   link_bus_advance_to(&st, 501, 1000, test_topo_cb, &log);
   check("advance to 501 delivers tick 500",
         st.queue_count == 1 && st.queue[0].tick == 500);

   st.now = 499;
   link_bus_apply_due(&st, test_msg_cb, &log);
   check("tick 500 waits until st.now >= 500", log.applied_count == 3);

   st.now = 500;
   link_bus_apply_due(&st, test_msg_cb, &log);
   check("tick 500 applied at st.now == 500",
         log.applied_count == 4 &&
         log.applied[3].tick == 500 &&
         log.applied[3].from == 1 &&
         log.applied[3].data[0] == 0x50);

   check("next_queue_tick is UNBOUNDED when empty",
         link_bus_next_queue_tick(&st) == RETRO_LINK_UNBOUNDED);

   st.now = LINK_GBA_FRAME_SPAN;
   link_bus_frame_end(&st, 64, test_topo_cb, &log);
   mock_end_frame();
   check("zero env 109 breaches in landing order test", g_mock.breaches == 0);

   link_bus_close(&st);
}

static void test_bus_topology_and_detach(void)
{
   static struct link_bus_state st;
   static struct test_cb_log log;
   struct retro_link_port_info info;
   uint8_t buf[16];
   uint8_t *wp;
   const uint8_t *rp;
   uint64_t g;

   mock_reset(true);
   g_mock.cabled_to_nothing = true;
   g_mock.self_id           = -1;
   g_mock.peers             = 0;
   memset(&log, 0, sizeof(log));
   memset(&info, 0, sizeof(info));
   info.port        = 0;
   info.protocol_id = RETRO_LINK_PROTOCOL_GBA_SIO;
   info.desc        = "GBA Link Cable";
   info.clock_rate  = LINK_GBA_CLOCK;
   info.max_ports   = 4;

   link_bus_init(&st);
   check("open succeeds (topology)", link_bus_open(&st, mock_env_cb, &info));

   mock_begin_frame();
   link_bus_frame_start(&st, 64, test_topo_cb, &log);
   check("cabled to nothing grants UNBOUNDED", st.grant == RETRO_LINK_UNBOUNDED);
   st.now += LINK_GBA_FRAME_SPAN;
   link_bus_frame_end(&st, 64, test_topo_cb, &log);
   mock_end_frame();

   /* Frame 2: join bus with self_id = 1, peers = 3 via WAKE_TOPOLOGY */
   g_mock.cabled_to_nothing = false;
   g_mock.self_id           = 1;
   g_mock.peers             = 3;
   g_mock.pending_wake      = RETRO_LINK_WAKE_TOPOLOGY;

   mock_begin_frame();
   link_bus_frame_start(&st, 64, test_topo_cb, &log);
   check("WAKE_TOPOLOGY updates state and invokes topo_cb",
         log.topo_count == 1 &&
         log.topo[0].self_id == 1 &&
         log.topo[0].peers == 3 &&
         !log.topo[0].detached &&
         st.self_id == 1 &&
         st.peers == 3 &&
         st.grant != RETRO_LINK_UNBOUNDED);

   /* Mid-frame release via WAKE_DETACHED */
   g_mock.force_detached = true;
   st.now += 1000;
   g = link_bus_advance_to(&st, st.now + 64, 64, test_topo_cb, &log);
   check("WAKE_DETACHED notifies topo_cb and sets grant UNBOUNDED",
         g == RETRO_LINK_UNBOUNDED &&
         st.grant == RETRO_LINK_UNBOUNDED &&
         st.attached &&
         log.topo_count == 2 &&
         log.topo[1].detached);

   st.now = 2 * LINK_GBA_FRAME_SPAN;
   link_bus_frame_end(&st, 64, test_topo_cb, &log);
   mock_end_frame();

   /* Verify commit_tick, reset_clock_edge, forget, and LE pack helpers */
   st.published_safe_until = st.now + 50;
   check("commit_tick clamps below published_safe_until",
         link_bus_commit_tick(&st, 20) == st.now + 50);
   check("commit_tick advances when past published_safe_until",
         link_bus_commit_tick(&st, 80) == st.now + 80);

   link_bus_reset_clock_edge(&st);
   check("reset_clock_edge clears bounds and keeps attached",
         !st.frame_edge_known && !st.reported_local_known &&
         st.published_safe_until == 0 &&
         st.grant == RETRO_LINK_UNBOUNDED && st.attached);

   st.now         = 999;
   st.queue_count = 1;
   st.held_count  = 1;
   link_bus_forget(&st);
   check("forget zeroes now/queues and keeps attached",
         st.now == 0 && st.queue_count == 0 && st.held_count == 0 && st.attached);

   wp = buf;
   link_put8(&wp, 0xAB);
   link_put16(&wp, 0xCDEFu);
   link_put32(&wp, 0x12345678u);
   link_put64(&wp, 0x0102030405060708ULL);
   check("pack wrote 15 bytes", (size_t)(wp - buf) == 15);

   rp = buf;
   check("take8 roundtrips",  link_take8(&rp)  == 0xAB);
   check("take16 roundtrips", link_take16(&rp) == 0xCDEFu);
   check("take32 roundtrips", link_take32(&rp) == 0x12345678u);
   check("take64 roundtrips", link_take64(&rp) == 0x0102030405060708ULL);
   check("unpack consumed 15 bytes", (size_t)(rp - buf) == 15);

   check("zero env 109 breaches in topology & detach test", g_mock.breaches == 0);
   link_bus_close(&st);
   check("close detaches port", !st.attached && !g_mock.attached);

   /* Verify overlong protocol_id rejection and desc NUL-truncation */
   {
      char long_proto[65];
      char long_desc[90];
      memset(long_proto, 'p', 64);
      long_proto[64] = '\0';
      memset(long_desc, 'd', 89);
      long_desc[89] = '\0';

      mock_reset(true);
      memset(&info, 0, sizeof(info));
      info.port        = 0;
      info.protocol_id = long_proto;
      info.desc        = long_desc;
      info.clock_rate  = LINK_GBA_CLOCK;
      info.max_ports   = 4;
      link_bus_init(&st);
      check("link_bus_open rejects overlong protocol_id",
            !link_bus_open(&st, mock_env_cb, &info) && !st.attached);

      info.protocol_id = RETRO_LINK_PROTOCOL_GBA_SIO;
      check("link_bus_open accepts valid protocol_id with long desc",
            link_bus_open(&st, mock_env_cb, &info) && st.attached);
      check("link_bus_open truncates desc into internal desc_buf",
            st.port_info.desc == st.desc_buf &&
            strlen(st.port_info.desc) == sizeof(st.desc_buf) - 1);
      link_bus_close(&st);
   }

   /* Verify WAKE_DETACHED at frame_start clears held frames before flush */
   {
      const uint8_t stale[4] = { 0xDE, 0xAD, 0xBE, 0xEF };
      mock_reset(true);
      g_mock.self_id = 0;
      g_mock.peers   = 2;
      memset(&log, 0, sizeof(log));
      memset(&info, 0, sizeof(info));
      info.port        = 0;
      info.protocol_id = RETRO_LINK_PROTOCOL_GBA_SIO;
      info.desc        = "GBA Link Cable";
      info.clock_rate  = LINK_GBA_CLOCK;
      info.max_ports   = 4;

      link_bus_init(&st);
      check("open succeeds (held wake discard)",
            link_bus_open(&st, mock_env_cb, &info));
      mock_begin_frame();
      link_bus_frame_start(&st, 64, test_topo_cb, &log);
      st.now += LINK_GBA_FRAME_SPAN;
      link_bus_advance_to(&st, st.now, 64, test_topo_cb, &log);
      link_bus_frame_end(&st, 64, test_topo_cb, &log);
      mock_end_frame();

      link_bus_send(&st, st.now + 10, RETRO_LINK_BROADCAST,
            stale, sizeof(stale));
      check("out-of-frame send queued into held before WAKE_DETACHED",
            st.held_count == 1 && g_mock.sent_count == 0);

      g_mock.force_detached = true;
      mock_begin_frame();
      link_bus_frame_start(&st, 64, test_topo_cb, &log);
      check("WAKE_DETACHED at frame_start discards held frames without flushing",
            st.held_count == 0 && g_mock.sent_count == 0);
      st.now += LINK_GBA_FRAME_SPAN;
      link_bus_frame_end(&st, 64, test_topo_cb, &log);
      mock_end_frame();
      link_bus_close(&st);
   }
}

static void test_bus_shared_medium_108b_and_oversized(void)
{
   static struct link_bus_state st;
   static struct test_cb_log log;
   struct retro_link_port_info info;
   uint8_t tx16[16];
   uint8_t tx40[40];
   uint8_t tx108[108];
   uint8_t rx16[16];
   uint8_t rx40[40];
   uint8_t rx108[108];
   uint8_t rx_big[200];
   uint8_t rx40_after[40];
   size_t i;

   for (i = 0; i < sizeof(tx16); i++)
      tx16[i] = (uint8_t)(0x10u + i);
   for (i = 0; i < sizeof(tx40); i++)
      tx40[i] = (uint8_t)(0x40u + i);
   for (i = 0; i < sizeof(tx108); i++)
      tx108[i] = (uint8_t)(0x80u + i);
   for (i = 0; i < sizeof(rx16); i++)
      rx16[i] = (uint8_t)(0xA0u + i);
   for (i = 0; i < sizeof(rx40); i++)
      rx40[i] = (uint8_t)(0xB0u + i);
   for (i = 0; i < sizeof(rx108); i++)
      rx108[i] = (uint8_t)(0xC0u + i);
   for (i = 0; i < sizeof(rx_big); i++)
      rx_big[i] = (uint8_t)(0xD0u + i);
   for (i = 0; i < sizeof(rx40_after); i++)
      rx40_after[i] = (uint8_t)(0xE0u + i);

   mock_reset(true);
   g_mock.self_id      = 0;
   g_mock.peers        = 5;
   g_mock.pending_wake = RETRO_LINK_WAKE_TOPOLOGY;
   memset(&log, 0, sizeof(log));
   memset(&info, 0, sizeof(info));
   info.port        = 0;
   info.protocol_id = "gba-rfu";
   info.desc        = "GBA Wireless Adapter";
   info.clock_rate  = LINK_GBA_CLOCK;
   info.max_ports   = 32;
   info.flags       = RETRO_LINK_PORT_SHARED_MEDIUM;

   link_bus_init(&st);
   check("shared-medium open succeeds", link_bus_open(&st, mock_env_cb, &info));
   check("env 109 forwarded gba-rfu max_ports=32 SHARED_MEDIUM",
         g_mock.env_port_list_valid &&
         g_mock.env_port_num == 0 &&
         strcmp(g_mock.env_protocol_id, "gba-rfu") == 0 &&
         g_mock.env_clock_rate == LINK_GBA_CLOCK &&
         g_mock.env_max_ports == 32u &&
         g_mock.env_flags == RETRO_LINK_PORT_SHARED_MEDIUM);

   mock_begin_frame();
   link_bus_frame_start(&st, 256, test_topo_cb, &log);
   check("shared-medium topology reports 5 peers",
         log.topo_count == 1 && st.self_id == 0 && st.peers == 5);

   link_bus_send(&st, 256, RETRO_LINK_BROADCAST, tx16, sizeof(tx16));
   link_bus_send(&st, 256, RETRO_LINK_BROADCAST, tx40, sizeof(tx40));
   link_bus_send(&st, 256, RETRO_LINK_BROADCAST, tx108, sizeof(tx108));
   check("sent 16B, 40B, 108B broadcast frames",
         g_mock.sent_count == 3 &&
         g_mock.sent[0].to == RETRO_LINK_BROADCAST &&
         g_mock.sent[0].len == sizeof(tx16) &&
         memcmp(g_mock.sent[0].data, tx16, sizeof(tx16)) == 0 &&
         g_mock.sent[1].to == RETRO_LINK_BROADCAST &&
         g_mock.sent[1].len == sizeof(tx40) &&
         memcmp(g_mock.sent[1].data, tx40, sizeof(tx40)) == 0 &&
         g_mock.sent[2].to == RETRO_LINK_BROADCAST &&
         g_mock.sent[2].len == sizeof(tx108) &&
         memcmp(g_mock.sent[2].data, tx108, sizeof(tx108)) == 0);

   mock_enqueue_msg(100, 1, rx16, sizeof(rx16));
   mock_enqueue_msg(200, 2, rx40, sizeof(rx40));
   mock_enqueue_msg(300, 3, rx108, sizeof(rx108));

   st.now = 256;
   link_bus_advance_to(&st, st.now, 256, test_topo_cb, &log);
   st.now = 400;
   link_bus_advance_to(&st, st.now, 256, test_topo_cb, &log);
   link_bus_apply_due(&st, test_msg_cb, &log);
   check("received 16B, 40B, 108B broadcast frames intact",
         log.applied_count == 3 &&
         log.applied[0].len == sizeof(rx16) &&
         memcmp(log.applied[0].data, rx16, sizeof(rx16)) == 0 &&
         log.applied[1].len == sizeof(rx40) &&
         memcmp(log.applied[1].data, rx40, sizeof(rx40)) == 0 &&
         log.applied[2].len == sizeof(rx108) &&
         memcmp(log.applied[2].data, rx108, sizeof(rx108)) == 0);

   mock_enqueue_msg(500, 4, rx_big, sizeof(rx_big));
   mock_enqueue_msg(600, 1, rx40_after, sizeof(rx40_after));

   st.now = 656;
   link_bus_advance_to(&st, st.now, 256, test_topo_cb, &log);
   link_bus_apply_due(&st, test_msg_cb, &log);
   check("200B oversized frame drained without stalling next 40B frame",
         g_mock.inbox_count == 0 &&
         log.applied_count == 4 &&
         log.applied[3].tick == 600 &&
         log.applied[3].from == 1 &&
         log.applied[3].len == sizeof(rx40_after) &&
         memcmp(log.applied[3].data, rx40_after, sizeof(rx40_after)) == 0);

   st.now = LINK_GBA_FRAME_SPAN;
   link_bus_frame_end(&st, 256, test_topo_cb, &log);
   mock_end_frame();
   check("zero env 109 breaches in shared-medium test", g_mock.breaches == 0);
   link_bus_close(&st);
}

static void test_bus_compact_queue_roundtrip(void)
{
   static struct link_bus_state st1;
   static struct link_bus_state st2;
   uint8_t buf[512];
   size_t packed;
   size_t consumed = 0;
   size_t i;
   const uint16_t lens[3] = { 16u, 40u, 108u };
   uint8_t bad[512];
   uint8_t *wp;

   link_bus_init(&st1);
   link_bus_init(&st2);

   st1.queue_count = 3;
   for (i = 0; i < 3; i++)
   {
      size_t j;
      st1.queue[i].tick = 1000ULL + (uint64_t)i * 250ULL;
      st1.queue[i].from = (unsigned)(i + 1u);
      st1.queue[i].len  = lens[i];
      for (j = 0; j < lens[i]; j++)
         st1.queue[i].msg[j] = (uint8_t)((i * 37u + j) & 0xFFu);
   }

   packed = link_bus_save_queues(&st1, buf, sizeof(buf));
   check("compact queue pack succeeds and is < 256 bytes",
         packed > 0 && packed < 256u);

   check("compact queue dry-run validation succeeds",
         link_bus_load_queues(NULL, buf, packed, &consumed) &&
         consumed == packed);

   consumed = 0;
   check("compact queue unpack succeeds",
         link_bus_load_queues(&st2, buf, packed, &consumed) &&
         consumed == packed &&
         st2.queue_count == 3 &&
         st2.held_count == 0);

   check("compact queue entries match identically",
         st2.queue[0].tick == st1.queue[0].tick &&
         st2.queue[0].from == st1.queue[0].from &&
         st2.queue[0].len == 16u &&
         memcmp(st2.queue[0].msg, st1.queue[0].msg, 16u) == 0 &&
         st2.queue[1].tick == st1.queue[1].tick &&
         st2.queue[1].from == st1.queue[1].from &&
         st2.queue[1].len == 40u &&
         memcmp(st2.queue[1].msg, st1.queue[1].msg, 40u) == 0 &&
         st2.queue[2].tick == st1.queue[2].tick &&
         st2.queue[2].from == st1.queue[2].from &&
         st2.queue[2].len == 108u &&
         memcmp(st2.queue[2].msg, st1.queue[2].msg, 108u) == 0);

   /* Also verify held roundtrip and strict rejection of crafted/truncated inputs */
   st1.held_count    = 1;
   st1.held[0].stamp = 4242ULL;
   st1.held[0].to    = 7u;
   st1.held[0].len   = 12u;
   for (i = 0; i < 12u; i++)
      st1.held[0].msg[i] = (uint8_t)(0x5Au ^ i);

   packed = link_bus_save_queues(&st1, buf, sizeof(buf));
   check("compact pack with queued + held succeeds",
         packed > 0 &&
         link_bus_save_queues(&st1, buf, packed - 1u) == 0 &&
         link_bus_load_queues(&st2, buf, packed, NULL) &&
         st2.queue_count == 3 &&
         st2.held_count == 1 &&
         st2.held[0].stamp == 4242ULL &&
         st2.held[0].to == 7u &&
         st2.held[0].len == 12u &&
         memcmp(st2.held[0].msg, st1.held[0].msg, 12u) == 0);

   /* Truncated input must fail without mutating st2 */
   check("truncated compact queue buffer rejected without mutating st2",
         !link_bus_load_queues(&st2, buf, packed - 1u, NULL) &&
         st2.queue_count == 3 && st2.held_count == 1);

   /* Crafted qcount > LINK_BUS_MAX_QUEUED */
   memcpy(bad, buf, packed);
   wp = bad;
   link_put16(&wp, LINK_BUS_MAX_QUEUED + 1u);
   check("crafted qcount > MAX_QUEUED rejected",
         !link_bus_load_queues(&st2, bad, packed, NULL) &&
         st2.queue_count == 3 && st2.held_count == 1);

   /* Crafted entry len > LINK_BUS_MAX_MSG (first entry len at offset 4 + 12) */
   memcpy(bad, buf, packed);
   wp = bad + 4 + 12;
   link_put16(&wp, LINK_BUS_MAX_MSG + 1u);
   check("crafted entry len > MAX_MSG rejected",
         !link_bus_load_queues(&st2, bad, packed, NULL) &&
         st2.queue_count == 3 && st2.held_count == 1);
}

static int g_wrap_siocnt_halt_active = 0;
static int g_siocnt_writes = 0;
static u32 g_siocnt_write_pc = 0;
static int g_update_gba_calls = 0;
static int g_update_gba_rem[64];
static u32 g_update_gba_pc[64];
static u32 g_update_gba_halt_state[64];
static int g_update_at_siocnt_index = -1;

cpu_alert_type __wrap_write_siocnt(u16 value)
{
   cpu_alert_type ret = __real_write_siocnt(value);
   if (g_wrap_siocnt_halt_active)
   {
      g_siocnt_writes++;
      g_siocnt_write_pc = reg[REG_PC];
      reg[CPU_HALT_STATE] = CPU_ACTIVE;
      ret |= CPU_ALERT_HALT;
   }
   return ret;
}

u32 function_cc __wrap_update_gba(int remaining_cycles)
{
   if (g_wrap_siocnt_halt_active && g_update_gba_calls < 64)
   {
      int idx = g_update_gba_calls;
      g_update_gba_rem[idx]        = remaining_cycles;
      g_update_gba_pc[idx]         = reg[REG_PC];
      g_update_gba_halt_state[idx] = reg[CPU_HALT_STATE];
      if (g_siocnt_writes > 0 && g_update_at_siocnt_index < 0)
         g_update_at_siocnt_index = idx;
      g_update_gba_calls++;
   }
   return __real_update_gba(remaining_cycles);
}

static void core_log_cb(enum retro_log_level l, const char *f, ...)
{
   (void)l;
   (void)f;
}

static bool RETRO_CALLCONV core_env_cb(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *v = (struct retro_variable *)data;
         v->value = NULL;
         if (!strcmp(v->key, "gpsp_bios"))
            v->value = "builtin";
         else if (!strcmp(v->key, "gpsp_drc"))
            v->value = "disabled";
         else if (!strcmp(v->key, "gpsp_rtc"))
            v->value = "disabled";
         return v->value != NULL;
      }
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback *)data)->log = core_log_cb;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = ".";
         return true;
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         return true;
      default:
         break;
   }
   return false;
}

static void core_video_cb(const void *d, unsigned w, unsigned h, size_t p)
{
   (void)d; (void)w; (void)h; (void)p;
}
static s16 *g_audio_cap_buf;
static size_t g_audio_cap_max_samples;
static size_t g_audio_cap_samples;

static void core_audio_cb(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t core_audio_batch_cb(const int16_t *d, size_t f)
{
   if (g_audio_cap_buf && d && f > 0u)
   {
      size_t want = f * 2u;
      size_t rem = (g_audio_cap_samples < g_audio_cap_max_samples) ?
         (g_audio_cap_max_samples - g_audio_cap_samples) : 0u;
      if (want > rem)
         want = rem;
      if (want > 0u)
      {
         memcpy(g_audio_cap_buf + g_audio_cap_samples, d, want * sizeof(int16_t));
         g_audio_cap_samples += want;
      }
   }
   return f;
}
static void core_poll_cb(void) { }
static int16_t core_state_cb(unsigned a, unsigned b, unsigned c, unsigned d)
{
   (void)a; (void)b; (void)c; (void)d;
   return 0;
}

static void put_le32(unsigned char *p, uint32_t v)
{
   p[0] = (unsigned char)(v & 0xFFu);
   p[1] = (unsigned char)((v >> 8) & 0xFFu);
   p[2] = (unsigned char)((v >> 16) & 0xFFu);
   p[3] = (unsigned char)((v >> 24) & 0xFFu);
}

static void write_test_arm_rom(void)
{
   static unsigned char rom[0x10000];
   unsigned i;
   unsigned char c = 0;
   FILE *f;

   memset(rom, 0, sizeof(rom));
   /* 0x08000000: b 0x080000E0 */
   put_le32(rom + 0x00, 0xEA000036u);
   memcpy(rom + 0xA0, "LINKTEST    ZZZZ", 16);
   rom[0xB2] = 0x96;
   for (i = 0xA0; i < 0xBD; i++)
      c -= rom[i];
   rom[0xBD] = (unsigned char)(c - 0x19);

   /* 0x080000E0: write REG_SIOCNT (0x04000128) then 3 NOPs then b . */
   put_le32(rom + 0xE0, 0xE3A00301u); /* mov r0, #0x04000000 */
   put_le32(rom + 0xE4, 0xE2800F4Au); /* add r0, r0, #0x128 */
   put_le32(rom + 0xE8, 0xE3A01080u); /* mov r1, #0x80 */
   put_le32(rom + 0xEC, 0xE1C010B0u); /* strh r1, [r0] */
   put_le32(rom + 0xF0, 0xE1A00000u); /* nop */
   put_le32(rom + 0xF4, 0xE1A00000u); /* nop */
   put_le32(rom + 0xF8, 0xE1A00000u); /* nop */
   put_le32(rom + 0xFC, 0xEAFFFFFEu); /* b . */

   f = fopen(LINK_TEST_ROM_PATH, "wb");
   if (!f || fwrite(rom, 1, sizeof(rom), f) != sizeof(rom))
      exit(2);
   fclose(f);
}

static void test_write_rcnt_mode_args(void)
{
   memset(io_registers, 0, sizeof(io_registers));
   netplay_client_id = 0;
   serial_mode = SERIAL_MODE_SERIAL_POKE;

   /* Start in GPIO mode (RCNT bit 15) with SIOCNT MULTI bit (0x2000) armed */
   write_ioreg(REG_SIOCNT, 0x2000);
   write_ioreg(REG_RCNT, 0x8000);

   /* Switch RCNT from GPIO (0x8000) to MULTI (0x0000) */
   write_rcnt(0x0000);

   check("write_rcnt updates REG_RCNT to 0x0000",
         read_ioreg(REG_RCNT) == 0x0000);
   check("write_rcnt detects MULTI mode and sets ready bit (0x0008) in REG_SIOCNT",
         (read_ioreg(REG_SIOCNT) & 0x0008u) == 0x0008u &&
         read_ioreg(REG_SIOCNT) == 0x2008u);
}

static void test_interp_alert_halt_active_reschedules(void)
{
   struct retro_game_info gi;

   write_test_arm_rom();
   memset(&gi, 0, sizeof(gi));
   gi.path = LINK_TEST_ROM_PATH;

   retro_set_environment(core_env_cb);
   retro_set_video_refresh(core_video_cb);
   retro_set_audio_sample(core_audio_cb);
   retro_set_audio_sample_batch(core_audio_batch_cb);
   retro_set_input_poll(core_poll_cb);
   retro_set_input_state(core_state_cb);
   retro_init();
   if (!retro_load_game(&gi))
   {
      printf("FAIL retro_load_game\n");
      fails++;
      remove(LINK_TEST_ROM_PATH);
      return;
   }

   g_siocnt_writes          = 0;
   g_siocnt_write_pc        = 0;
   g_update_gba_calls       = 0;
   g_update_at_siocnt_index = -1;
   g_wrap_siocnt_halt_active = 1;

   retro_run();

   g_wrap_siocnt_halt_active = 0;

   check("in-memory ARM ROM wrote REG_SIOCNT once",
         g_siocnt_writes == 1 && g_siocnt_write_pc == 0x080000F0u);
   check("update_gba invoked after CPU_ALERT_HALT store",
         g_update_at_siocnt_index >= 0);
   check("update_gba fired mid-scanline with remaining_cycles > 800 (not 0)",
         g_update_at_siocnt_index >= 0 &&
         g_update_gba_rem[g_update_at_siocnt_index] > 800 &&
         g_update_gba_rem[g_update_at_siocnt_index] < 960);
   check("update_gba fired at exact store return PC (before NOPs/b .)",
         g_update_at_siocnt_index >= 0 &&
         g_update_gba_pc[g_update_at_siocnt_index] == 0x080000F0u);
   check("CPU_HALT_STATE remained CPU_ACTIVE at immediate reschedule",
         g_update_at_siocnt_index >= 0 &&
         g_update_gba_halt_state[g_update_at_siocnt_index] == CPU_ACTIVE);

   retro_unload_game();
   retro_deinit();
   remove(LINK_TEST_ROM_PATH);
}

/* =========================================================================
 * Multi-console (up to 4P) deterministic mock link bus for gba-sio tests
 * ========================================================================= */

#define NET_MAX_CONSOLES 4
#define NET_MAX_INBOX    256
#define NET_MAX_SENT     256
#define NET_MAX_WIRE     512
#define NET_MAX_EVENTS   32

enum net_step_order
{
   NET_ORDER_LOWEST   = 0,
   NET_ORDER_REVERSED = 1
};

struct net_sent_rec
{
   uint64_t stamp;
   unsigned from;
   unsigned to;
   size_t len;
   uint8_t data[LINK_BUS_MAX_MSG];
};

struct net_slot
{
   unsigned index;
   bool attached;
   bool in_frame;
   bool cabled;
   bool detached;
   int self_id;
   unsigned peers;
   uint32_t pending_wake;

   bool has_last_local;
   uint64_t last_local;
   bool has_last_safe;
   uint64_t last_safe;
   bool has_last_grant;
   uint64_t last_grant;

   bool has_frame_start;
   uint64_t frame_anchor;
   bool has_prev_frame_end;
   uint64_t prev_frame_end_local;
   bool span_valid;
   uint64_t frame_span;

   unsigned advance_count;
   struct mock_inbox_rec inbox[NET_MAX_INBOX];
   unsigned inbox_count;
   struct net_sent_rec sent[NET_MAX_SENT];
   unsigned sent_count;
};

struct net_console
{
   struct link_sio_ctx sio;
   u16 io[512];
   unsigned irq_count;
   uint64_t last_irq_tick;
   unsigned overshoot_cycles;
};

struct net_event
{
   unsigned console;
   uint64_t tick;
   int kind; /* 0 = write_siocnt, 1 = write_rcnt, 2 = write_ioreg */
   u32 reg_idx;
   u16 val;
   bool fired;
};

struct net_bus
{
   unsigned num_consoles;
   unsigned breaches;
   unsigned open_idx;
   struct net_slot slots[NET_MAX_CONSOLES];
   struct net_console cons[NET_MAX_CONSOLES];
   struct net_sent_rec wire_log[NET_MAX_WIRE];
   unsigned wire_count;
};

static struct net_bus *g_net = NULL;

static void net_con_enter(struct net_bus *net, unsigned idx)
{
   memcpy(io_registers, net->cons[idx].io, sizeof(io_registers));
}

static void net_con_leave(struct net_bus *net, unsigned idx)
{
   memcpy(net->cons[idx].io, io_registers, sizeof(io_registers));
}

static void net_reset_bus(struct net_bus *net, unsigned count, bool linked)
{
   unsigned i;
   memset(net, 0, sizeof(*net));
   net->num_consoles = count;
   for (i = 0; i < count; i++)
   {
      net->slots[i].index = i;
      if (linked && count >= 2)
      {
         net->slots[i].cabled       = true;
         net->slots[i].self_id      = (int)i;
         net->slots[i].peers        = count;
         net->slots[i].pending_wake = RETRO_LINK_WAKE_TOPOLOGY;
      }
      else
      {
         net->slots[i].cabled       = false;
         net->slots[i].self_id      = -1;
         net->slots[i].peers        = 0;
         net->slots[i].pending_wake = RETRO_LINK_WAKE_NONE;
      }
      memset(net->cons[i].io, 0, sizeof(net->cons[i].io));
      net->cons[i].io[REG_RCNT] = eswap16(0x8000u);
      link_sio_ctx_init(&net->cons[i].sio);
   }
}

static void net_enqueue_inbox(struct net_slot *dst, uint64_t tick,
      unsigned from, const void *buf, size_t len)
{
   unsigned pos;
   unsigned i;
   if (dst->inbox_count >= NET_MAX_INBOX || len > sizeof(dst->inbox[0].data))
      return;
   pos = dst->inbox_count;
   for (i = 0; i < dst->inbox_count; i++)
   {
      if (tick < dst->inbox[i].tick ||
          (tick == dst->inbox[i].tick && from < dst->inbox[i].from))
      {
         pos = i;
         break;
      }
   }
   if (pos < dst->inbox_count)
      memmove(&dst->inbox[pos + 1], &dst->inbox[pos],
            (dst->inbox_count - pos) * sizeof(dst->inbox[0]));
   dst->inbox[pos].tick = tick;
   dst->inbox[pos].from = from;
   dst->inbox[pos].len  = len;
   if (len > 0 && buf)
      memcpy(dst->inbox[pos].data, buf, len);
   dst->inbox_count++;
}

static retro_link_port_t *RETRO_CALLCONV net_attach(unsigned port,
      const char *protocol_id, uint64_t clock_rate)
{
   struct net_slot *slot;
   if (!g_net || g_net->open_idx >= g_net->num_consoles)
      return NULL;
   if (port != 0 || !protocol_id ||
       strcmp(protocol_id, RETRO_LINK_PROTOCOL_GBA_SIO) != 0 ||
       clock_rate != LINK_GBA_CLOCK)
   {
      g_net->breaches++;
      return NULL;
   }
   slot = &g_net->slots[g_net->open_idx];
   slot->attached = true;
   return (retro_link_port_t *)slot;
}

static void RETRO_CALLCONV net_detach(retro_link_port_t *handle)
{
   struct net_slot *slot = (struct net_slot *)handle;
   if (!g_net || !slot || !slot->attached)
   {
      if (g_net)
         g_net->breaches++;
      return;
   }
   slot->attached = false;
}

static int RETRO_CALLCONV net_peers(retro_link_port_t *handle, unsigned *count)
{
   struct net_slot *slot = (struct net_slot *)handle;
   if (!slot || !slot->attached || slot->detached || !slot->cabled ||
       slot->self_id < 0)
   {
      if (count)
         *count = 0;
      return -1;
   }
   if (count)
      *count = slot->peers;
   return slot->self_id;
}

static bool RETRO_CALLCONV net_send_msg(retro_link_port_t *handle,
      uint64_t tick, unsigned to, const void *buf, size_t len)
{
   struct net_slot *slot = (struct net_slot *)handle;
   unsigned i;
   bool delivered = false;

   if (!g_net || !slot || !slot->attached)
   {
      if (g_net)
         g_net->breaches++;
      return false;
   }
   if (!slot->in_frame)
      g_net->breaches++;
   if (len > RETRO_LINK_MAX_PAYLOAD || (!buf && len > 0))
   {
      g_net->breaches++;
      return false;
   }
   if (slot->has_last_local && tick < slot->last_local)
      g_net->breaches++;
   if (slot->has_last_safe && tick < slot->last_safe)
      g_net->breaches++;

   if (slot->sent_count < NET_MAX_SENT && len <= LINK_BUS_MAX_MSG)
   {
      struct net_sent_rec *sr = &slot->sent[slot->sent_count++];
      sr->stamp = tick;
      sr->from  = slot->self_id >= 0 ? (unsigned)slot->self_id : slot->index;
      sr->to    = to;
      sr->len   = len;
      if (len > 0)
         memcpy(sr->data, buf, len);
   }
   if (g_net->wire_count < NET_MAX_WIRE && len <= LINK_BUS_MAX_MSG)
   {
      struct net_sent_rec *wr = &g_net->wire_log[g_net->wire_count++];
      wr->stamp = tick;
      wr->from  = slot->self_id >= 0 ? (unsigned)slot->self_id : slot->index;
      wr->to    = to;
      wr->len   = len;
      if (len > 0)
         memcpy(wr->data, buf, len);
   }

   if (slot->detached || !slot->cabled || slot->self_id < 0 || slot->peers < 2)
      return true;

   if (to == RETRO_LINK_BROADCAST)
   {
      for (i = 0; i < g_net->num_consoles; i++)
      {
         struct net_slot *dst = &g_net->slots[i];
         if (dst == slot || !dst->attached || dst->detached ||
             !dst->cabled || dst->self_id < 0)
            continue;
         net_enqueue_inbox(dst, tick, (unsigned)slot->self_id, buf, len);
      }
      return true;
   }

   for (i = 0; i < g_net->num_consoles; i++)
   {
      struct net_slot *dst = &g_net->slots[i];
      if (dst != slot && dst->attached && !dst->detached &&
          dst->cabled && dst->self_id == (int)to)
      {
         net_enqueue_inbox(dst, tick, (unsigned)slot->self_id, buf, len);
         delivered = true;
         break;
      }
   }
   if (!delivered)
      g_net->breaches++;
   return delivered;
}

static bool net_msg_receivable(const struct net_slot *slot,
      const struct mock_inbox_rec *m)
{
   if (!slot->has_last_grant)
      return false;
   if (slot->last_grant == RETRO_LINK_UNBOUNDED)
      return true;
   return m->tick < slot->last_grant;
}

static bool RETRO_CALLCONV net_recv_msg(retro_link_port_t *handle,
      uint64_t *tick, unsigned *from, void *buf, size_t *len)
{
   struct net_slot *slot = (struct net_slot *)handle;
   struct mock_inbox_rec *m;
   if (!g_net || !slot || !slot->attached)
   {
      if (g_net)
         g_net->breaches++;
      if (len)
         *len = 0;
      return false;
   }
   if (!slot->in_frame)
      g_net->breaches++;
   if (slot->inbox_count == 0 || !net_msg_receivable(slot, &slot->inbox[0]))
   {
      if (len)
         *len = 0;
      return false;
   }
   m = &slot->inbox[0];
   if (!buf)
   {
      if (tick) *tick = m->tick;
      if (from) *from = m->from;
      slot->inbox_count--;
      if (slot->inbox_count > 0)
         memmove(&slot->inbox[0], &slot->inbox[1],
               slot->inbox_count * sizeof(slot->inbox[0]));
      return true;
   }
   if (!len)
      return false;
   if (*len < m->len)
   {
      *len = m->len;
      return false;
   }
   if (m->len > 0)
      memcpy(buf, m->data, m->len);
   *len = m->len;
   if (tick) *tick = m->tick;
   if (from) *from = m->from;
   slot->inbox_count--;
   if (slot->inbox_count > 0)
      memmove(&slot->inbox[0], &slot->inbox[1],
            slot->inbox_count * sizeof(slot->inbox[0]));
   return true;
}

static uint64_t RETRO_CALLCONV net_advance(retro_link_port_t *handle,
      uint64_t local_tick, uint64_t safe_tick, uint64_t request_tick,
      uint32_t *wake_flags)
{
   struct net_slot *slot = (struct net_slot *)handle;
   uint64_t grant;
   uint32_t out_wake = RETRO_LINK_WAKE_NONE;
   unsigned i;

   if (!g_net || !slot || !slot->attached)
   {
      if (g_net)
         g_net->breaches++;
      if (wake_flags)
         *wake_flags = RETRO_LINK_WAKE_DETACHED;
      return RETRO_LINK_UNBOUNDED;
   }
   if (!slot->in_frame)
      g_net->breaches++;
   if (safe_tick < local_tick || request_tick < local_tick ||
       request_tick > safe_tick)
      g_net->breaches++;
   if (slot->has_last_local && local_tick < slot->last_local)
      g_net->breaches++;
   if (slot->has_last_safe && safe_tick < slot->last_safe)
      g_net->breaches++;

   if (!slot->has_frame_start)
   {
      slot->has_frame_start = true;
      slot->frame_anchor    = local_tick;
      if (slot->has_prev_frame_end && local_tick != slot->prev_frame_end_local)
         g_net->breaches++;
   }
   if (slot->span_valid &&
       request_tick > slot->frame_anchor + slot->frame_span)
      g_net->breaches++;

   slot->last_local     = local_tick;
   slot->has_last_local = true;
   slot->last_safe      = safe_tick;
   slot->has_last_safe  = true;

   if (slot->detached)
   {
      grant = RETRO_LINK_UNBOUNDED;
      if (wake_flags)
         out_wake = RETRO_LINK_WAKE_DETACHED;
   }
   else if (!slot->cabled || slot->self_id < 0 || slot->peers < 2u)
   {
      grant = RETRO_LINK_UNBOUNDED;
      if (wake_flags)
      {
         out_wake           = slot->pending_wake;
         slot->pending_wake = RETRO_LINK_WAKE_NONE;
      }
   }
   else
   {
      grant = request_tick;
      for (i = 0; i < g_net->num_consoles; i++)
      {
         const struct net_slot *peer = &g_net->slots[i];
         if (peer == slot || !peer->attached || peer->detached ||
             !peer->cabled || peer->self_id < 0)
            continue;
         if (!peer->has_frame_start)
         {
            uint64_t edge = peer->has_prev_frame_end ?
               peer->prev_frame_end_local : 0;
            if (edge < grant)
               grant = edge;
         }
         else if (peer->has_last_safe && peer->last_safe < grant)
         {
            grant = peer->last_safe;
         }
      }
      if (grant < local_tick)
         grant = local_tick;
      if (slot->has_last_grant &&
          slot->last_grant != RETRO_LINK_UNBOUNDED &&
          grant < slot->last_grant)
         grant = slot->last_grant;

      if (slot->inbox_count > 0 && slot->inbox[0].tick < grant)
         slot->pending_wake |= RETRO_LINK_WAKE_MESSAGE;

      if (wake_flags)
      {
         out_wake           = slot->pending_wake;
         slot->pending_wake = RETRO_LINK_WAKE_NONE;
      }
   }

   if (wake_flags)
      *wake_flags = out_wake;

   slot->last_grant     = grant;
   slot->has_last_grant = true;
   slot->advance_count++;
   return grant;
}

static void RETRO_CALLCONV net_advance_multi(
      struct retro_link_wait *const *waits, unsigned count)
{
   unsigned i;
   for (i = 0; i < count; i++)
   {
      uint32_t wake = waits[i]->wake_flags;
      waits[i]->grant = net_advance(waits[i]->handle,
            waits[i]->local_tick, waits[i]->safe_tick,
            waits[i]->request_tick,
            wake != RETRO_LINK_WAKE_NONE ? &wake : NULL);
      if (waits[i]->wake_flags != RETRO_LINK_WAKE_NONE)
         waits[i]->wake_flags = wake;
   }
}

static const void *RETRO_CALLCONV net_peek(retro_link_port_t *handle,
      uint64_t *tick, unsigned *from, size_t *len)
{
   struct net_slot *slot = (struct net_slot *)handle;
   const struct mock_inbox_rec *m;
   if (!slot || !slot->attached || slot->inbox_count == 0 ||
       !net_msg_receivable(slot, &slot->inbox[0]))
   {
      if (len)
         *len = 0;
      return NULL;
   }
   m = &slot->inbox[0];
   if (tick) *tick = m->tick;
   if (from) *from = m->from;
   if (len)  *len  = m->len;
   return m->data;
}

static bool RETRO_CALLCONV net_env_cb(unsigned cmd, void *data)
{
   if (cmd == RETRO_ENVIRONMENT_GET_LINK_INTERFACE)
   {
      struct retro_link_interface *iface = (struct retro_link_interface *)data;
      if (!g_net || !iface || iface->interface_version == 0)
         return false;
      if (!iface->ports || !iface->ports[0] || iface->ports[1] ||
          iface->ports[0]->port != 0 ||
          strcmp(iface->ports[0]->protocol_id, RETRO_LINK_PROTOCOL_GBA_SIO) != 0 ||
          iface->ports[0]->clock_rate != LINK_GBA_CLOCK ||
          iface->ports[0]->max_ports != 4 ||
          iface->ports[0]->flags != 0 ||
          iface->flags != 0)
      {
         g_net->breaches++;
         return false;
      }
      iface->interface_version = RETRO_LINK_INTERFACE_VERSION;
      iface->attach            = net_attach;
      iface->detach            = net_detach;
      iface->peers             = net_peers;
      iface->send_msg          = net_send_msg;
      iface->recv_msg          = net_recv_msg;
      iface->advance           = net_advance;
      iface->advance_multi     = net_advance_multi;
      iface->peek              = net_peek;
      return true;
   }
   return false;
}

static void net_open_all(struct net_bus *net)
{
   unsigned i;
   g_net = net;
   for (i = 0; i < net->num_consoles; i++)
   {
      bool ok;
      net->open_idx = i;
      net_con_enter(net, i);
      ok = link_sio_ctx_open(&net->cons[i].sio, net_env_cb);
      net_con_leave(net, i);
      check("net_open_all opens port", ok);
   }
}

static void net_close_all(struct net_bus *net)
{
   unsigned i;
   g_net = net;
   for (i = 0; i < net->num_consoles; i++)
   {
      net_con_enter(net, i);
      link_sio_ctx_close(&net->cons[i].sio);
      net_con_leave(net, i);
   }
   g_net = NULL;
}

static void net_begin_frame(struct net_bus *net, enum net_step_order order)
{
   unsigned k;
   g_net = net;
   for (k = 0; k < net->num_consoles; k++)
   {
      unsigned i = (order == NET_ORDER_REVERSED) ?
         (net->num_consoles - 1u - k) : k;
      net->slots[i].in_frame        = true;
      net->slots[i].has_frame_start = false;
      net_con_enter(net, i);
      link_sio_ctx_frame_start(&net->cons[i].sio);
      net_con_leave(net, i);
   }
}

static void net_end_frame(struct net_bus *net, enum net_step_order order)
{
   unsigned k;
   g_net = net;
   for (k = 0; k < net->num_consoles; k++)
   {
      unsigned i = (order == NET_ORDER_REVERSED) ?
         (net->num_consoles - 1u - k) : k;
      net_con_enter(net, i);
      link_sio_ctx_frame_end(&net->cons[i].sio);
      net_con_leave(net, i);
      if (net->slots[i].has_last_local)
      {
         net->slots[i].has_prev_frame_end   = true;
         net->slots[i].prev_frame_end_local = net->slots[i].last_local;
         if (net->slots[i].has_frame_start &&
             net->slots[i].last_local > net->slots[i].frame_anchor)
         {
            net->slots[i].frame_span =
               net->slots[i].last_local - net->slots[i].frame_anchor;
            net->slots[i].span_valid = true;
         }
      }
      net->slots[i].in_frame        = false;
      net->slots[i].has_frame_start = false;
   }
}

static void net_fire_events_at_now(struct net_bus *net, unsigned idx,
      struct net_event *ev, unsigned ev_count)
{
   unsigned e;
   for (e = 0; e < ev_count; e++)
   {
      if (!ev[e].fired && ev[e].console == idx &&
          ev[e].tick <= net->cons[idx].sio.bus.now)
      {
         ev[e].fired = true;
         net_con_enter(net, idx);
         if (ev[e].kind == 0)
            link_sio_ctx_write_siocnt(&net->cons[idx].sio, ev[e].val);
         else if (ev[e].kind == 1)
            link_sio_ctx_write_rcnt(&net->cons[idx].sio, ev[e].val);
         else
            write_ioreg(ev[e].reg_idx, ev[e].val);
         link_sio_ctx_update(&net->cons[idx].sio, 0);
         net_con_leave(net, idx);
      }
   }
}

static uint64_t net_next_event_tick(const struct net_bus *net, unsigned idx,
      const struct net_event *ev, unsigned ev_count, uint64_t target)
{
   uint64_t now = net->cons[idx].sio.bus.now;
   uint64_t best = target;
   u32 sio_dt;
   unsigned e;

   sio_dt = link_sio_ctx_next_event(&net->cons[idx].sio);
   if (sio_dt != ~0U && now + (uint64_t)sio_dt < best)
      best = now + (uint64_t)sio_dt;

   for (e = 0; e < ev_count; e++)
   {
      if (!ev[e].fired && ev[e].console == idx && ev[e].tick < best)
         best = ev[e].tick;
   }
   return best;
}

static void net_run_slice(struct net_bus *net, const uint64_t *targets,
      struct net_event *ev, unsigned ev_count, enum net_step_order order)
{
   unsigned iter = 0;
   g_net = net;

   for (;;)
   {
      int chosen = -1;
      uint64_t chosen_dt = 0;
      bool any_remaining = false;
      unsigned k;

      for (k = 0; k < net->num_consoles; k++)
      {
         unsigned i = (order == NET_ORDER_REVERSED) ?
            (net->num_consoles - 1u - k) : k;
         uint64_t now;
         uint64_t next_t;
         u32 dt;
         uint64_t prev_grant;

         net_fire_events_at_now(net, i, ev, ev_count);
         now = net->cons[i].sio.bus.now;
         if (now >= targets[i])
            continue;
         any_remaining = true;

         dt = link_sio_ctx_next_event(&net->cons[i].sio);
         if (dt == 0)
         {
            prev_grant = net->cons[i].sio.bus.grant;
            net_con_enter(net, i);
            if (link_sio_ctx_update(&net->cons[i].sio, 0))
            {
               net->cons[i].irq_count++;
               net->cons[i].last_irq_tick = net->cons[i].sio.bus.now;
            }
            net_con_leave(net, i);
            net_fire_events_at_now(net, i, ev, ev_count);
            if (net->cons[i].sio.bus.grant != prev_grant ||
                link_sio_ctx_next_event(&net->cons[i].sio) > 0)
            {
               chosen = (int)i;
               chosen_dt = 0;
               break;
            }
            continue;
         }

         next_t = net_next_event_tick(net, i, ev, ev_count, targets[i]);
         if (next_t > now)
         {
            uint64_t step = next_t - now;
            if (net->cons[i].sio.bus.grant != RETRO_LINK_UNBOUNDED &&
                now + step > net->cons[i].sio.bus.grant)
            {
               if (net->cons[i].sio.bus.grant > now)
                  step = net->cons[i].sio.bus.grant - now;
               else
                  step = 0;
            }
            if (step > 0)
            {
               if (order == NET_ORDER_LOWEST)
               {
                  if (chosen < 0 || now < net->cons[chosen].sio.bus.now)
                  {
                     chosen = (int)i;
                     chosen_dt = step;
                  }
               }
               else
               {
                  chosen = (int)i;
                  chosen_dt = step;
                  break;
               }
            }
         }
      }

      if (!any_remaining)
         break;
      if (chosen < 0)
      {
         /* No console could move: safety check against bus stall/deadlock */
         g_net->breaches++;
         break;
      }
      if (chosen_dt > 0)
      {
         unsigned c = (unsigned)chosen;
         uint64_t step = chosen_dt + net->cons[c].overshoot_cycles;
         net_con_enter(net, c);
         if (link_sio_ctx_update(&net->cons[c].sio, (unsigned)step))
         {
            net->cons[c].irq_count++;
            net->cons[c].last_irq_tick = net->cons[c].sio.bus.now;
         }
         net_con_leave(net, c);
         net_fire_events_at_now(net, c, ev, ev_count);
      }
      if (++iter > 200000u)
      {
         g_net->breaches++;
         break;
      }
   }
}

static void net_run_frame(struct net_bus *net, struct net_event *ev,
      unsigned ev_count, enum net_step_order order)
{
   uint64_t targets[NET_MAX_CONSOLES];
   unsigned i;
   net_begin_frame(net, order);
   for (i = 0; i < net->num_consoles; i++)
      targets[i] = net->cons[i].sio.bus.frame_end;
   net_run_slice(net, targets, ev, ev_count, order);
   net_end_frame(net, order);
}

static u16 net_read_io(const struct net_bus *net, unsigned idx, u32 reg_idx)
{
   return eswap16(net->cons[idx].io[reg_idx]);
}

static u32 net_read_io32(const struct net_bus *net, unsigned idx, u32 reg_idx)
{
   return (u32)net_read_io(net, idx, reg_idx) |
      ((u32)net_read_io(net, idx, reg_idx + 1) << 16);
}

static unsigned net_count_wire_kind(const struct net_bus *net, unsigned from,
      uint8_t kind)
{
   unsigned i;
   unsigned n = 0;
   for (i = 0; i < net->wire_count; i++)
   {
      if (net->wire_log[i].from == from && net->wire_log[i].len == 12 &&
          net->wire_log[i].data[0] == kind)
         n++;
   }
   return n;
}

static int cmp_wire_rec(const struct net_sent_rec *a,
      const struct net_sent_rec *b)
{
   size_t len;
   if (a->stamp != b->stamp)
      return a->stamp < b->stamp ? -1 : 1;
   if (a->from != b->from)
      return a->from < b->from ? -1 : 1;
   if (a->to != b->to)
      return a->to < b->to ? -1 : 1;
   if (a->len != b->len)
      return a->len < b->len ? -1 : 1;
   len = a->len;
   if (len > 0)
      return memcmp(a->data, b->data, len);
   return 0;
}

static int wire_logs_equal(const struct net_bus *a, const struct net_bus *b)
{
   unsigned c;
   unsigned i;
   unsigned j;
   static struct net_sent_rec sa[NET_MAX_WIRE];
   static struct net_sent_rec sb[NET_MAX_WIRE];

   if (a->num_consoles != b->num_consoles || a->wire_count != b->wire_count)
      return 0;

   /* Per-console emitted order and stamps must match exactly */
   for (c = 0; c < a->num_consoles; c++)
   {
      if (a->slots[c].sent_count != b->slots[c].sent_count)
         return 0;
      for (i = 0; i < a->slots[c].sent_count; i++)
      {
         if (cmp_wire_rec(&a->slots[c].sent[i], &b->slots[c].sent[i]) != 0)
            return 0;
      }
   }

   /* Canonical global wire trace sorted by (stamp, from, to) must match */
   memcpy(sa, a->wire_log, a->wire_count * sizeof(sa[0]));
   memcpy(sb, b->wire_log, b->wire_count * sizeof(sb[0]));
   for (i = 0; i < a->wire_count; i++)
   {
      for (j = i + 1; j < a->wire_count; j++)
      {
         if (cmp_wire_rec(&sa[j], &sa[i]) < 0)
         {
            struct net_sent_rec tmp = sa[i];
            sa[i] = sa[j];
            sa[j] = tmp;
         }
         if (cmp_wire_rec(&sb[j], &sb[i]) < 0)
         {
            struct net_sent_rec tmp = sb[i];
            sb[i] = sb[j];
            sb[j] = tmp;
         }
      }
   }
   for (i = 0; i < a->wire_count; i++)
   {
      if (cmp_wire_rec(&sa[i], &sb[i]) != 0)
         return 0;
   }
   return 1;
}

static void test_sio_multi_2p_and_4p(void)
{
   static struct net_bus bus_low;
   static struct net_bus bus_rev;
   int pass;

   /* Part A: 2P Multiplayer @ 115200 baud + back-to-back word_ready_tick */
   for (pass = 0; pass < 2; pass++)
   {
      struct net_bus *net = (pass == 0) ? &bus_low : &bus_rev;
      enum net_step_order ord = (pass == 0) ?
         NET_ORDER_LOWEST : NET_ORDER_REVERSED;
      struct net_event ev[8];
      uint64_t t_done;
      unsigned i;

      net_reset_bus(net, 2, true);
      net_open_all(net);

      memset(ev, 0, sizeof(ev));
      /* Both enter MULTI @ 115200 with IRQ enabled (0x6003) at tick 100 */
      for (i = 0; i < 2; i++)
      {
         ev[i * 2 + 0].console = i; ev[i * 2 + 0].tick = 100;
         ev[i * 2 + 0].kind = 1;    ev[i * 2 + 0].val = 0x0000u;
         ev[i * 2 + 1].console = i; ev[i * 2 + 1].tick = 100;
         ev[i * 2 + 1].kind = 0;    ev[i * 2 + 1].val = 0x6003u;
      }
      /* Write send words at tick 5500, start transfer at tick 6000 (after MODE
       * settled at 4608 and sync_grain = 359) */
      ev[4].console = 0; ev[4].tick = 5500; ev[4].kind = 2;
      ev[4].reg_idx = REG_SIOMLT_SEND; ev[4].val = 0x1111u;
      ev[5].console = 1; ev[5].tick = 5500; ev[5].kind = 2;
      ev[5].reg_idx = REG_SIOMLT_SEND; ev[5].val = 0x2222u;
      ev[6].console = 0; ev[6].tick = 6000; ev[6].kind = 0; ev[6].val = 0x6083u;

      net_run_frame(net, ev, 7, ord);

      check("2P Multi seat 0 ID=0, Slave=0, SD=1, not busy",
            (net_read_io(net, 0, REG_SIOCNT) & 0x00FCu) == 0x0008u);
      check("2P Multi seat 1 ID=1, Slave=1, SD=1, not busy",
            (net_read_io(net, 1, REG_SIOCNT) & 0x00FCu) == 0x001Cu);
      check("2P Multi RCNT pins mirrored (master 0x0B, child 0x0F)",
            (net_read_io(net, 0, REG_RCNT) & 0x000Fu) == 0x000Bu &&
            (net_read_io(net, 1, REG_RCNT) & 0x000Fu) == 0x000Fu);
      check("2P Multi seat 0 received both words",
            net_read_io(net, 0, REG_SIOMULTI0) == 0x1111u &&
            net_read_io(net, 0, REG_SIOMULTI1) == 0x2222u &&
            net_read_io(net, 0, REG_SIOMULTI2) == 0xFFFFu &&
            net_read_io(net, 0, REG_SIOMULTI3) == 0xFFFFu);
      check("2P Multi seat 1 received both words",
            net_read_io(net, 1, REG_SIOMULTI0) == 0x1111u &&
            net_read_io(net, 1, REG_SIOMULTI1) == 0x2222u &&
            net_read_io(net, 1, REG_SIOMULTI2) == 0xFFFFu &&
            net_read_io(net, 1, REG_SIOMULTI3) == 0xFFFFu);
      check("2P Multi IRQ_SERIAL fired on both seats",
            net->cons[0].irq_count == 1 && net->cons[1].irq_count == 1);
      check("2P Multi XFER_START duration == 5755 cycles",
            net_count_wire_kind(net, 0, LINK_SIO_MSG_XFER_START) == 1 &&
            net->cons[0].sio.finish_tick == 6000ULL + 359ULL + 5755ULL);

      /* Frame 2: Back-to-back transfer testing word_ready_tick on child */
      memset(ev, 0, sizeof(ev));
      /* Seat 0 writes next word and immediately starts at frame 2 + 1000 */
      ev[0].console = 0; ev[0].tick = LINK_GBA_FRAME_SPAN + 1000ULL;
      ev[0].kind = 2; ev[0].reg_idx = REG_SIOMLT_SEND; ev[0].val = 0x3333u;
      ev[1].console = 0; ev[1].tick = LINK_GBA_FRAME_SPAN + 1000ULL;
      ev[1].kind = 0; ev[1].val = 0x6083u;
      /* Seat 1 updates its send word after XFER_START stamp but before word_ready */
      ev[2].console = 1; ev[2].tick = LINK_GBA_FRAME_SPAN + 1100ULL;
      ev[2].kind = 2; ev[2].reg_idx = REG_SIOMLT_SEND; ev[2].val = 0x4444u;
      net_run_frame(net, ev, 3, ord);
      check("2P Multi back-to-back xfer updated words",
            net_read_io(net, 0, REG_SIOMULTI0) == 0x3333u &&
            net_read_io(net, 0, REG_SIOMULTI1) == 0x4444u &&
            net_read_io(net, 1, REG_SIOMULTI0) == 0x3333u &&
            net_read_io(net, 1, REG_SIOMULTI1) == 0x4444u);

      /* Frame 3: Immediate back-to-back transfer at completion tick */
      memset(ev, 0, sizeof(ev));
      t_done = 2ULL * LINK_GBA_FRAME_SPAN + 1000ULL;
      ev[0].console = 0; ev[0].tick = t_done;
      ev[0].kind = 2; ev[0].reg_idx = REG_SIOMLT_SEND; ev[0].val = 0x6666u;
      ev[1].console = 0; ev[1].tick = t_done;
      ev[1].kind = 0; ev[1].val = 0x6083u;
      ev[2].console = 1; ev[2].tick = t_done;
      ev[2].kind = 2; ev[2].reg_idx = REG_SIOMLT_SEND; ev[2].val = 0x7777u;
      ev[3].console = 0; ev[3].tick = t_done + 359ULL + 5755ULL;
      ev[3].kind = 2; ev[3].reg_idx = REG_SIOMLT_SEND; ev[3].val = 0x8888u;
      ev[4].console = 0; ev[4].tick = t_done + 359ULL + 5755ULL;
      ev[4].kind = 0; ev[4].val = 0x6083u;
      ev[5].console = 1; ev[5].tick = t_done + 359ULL + 5755ULL + 50ULL;
      ev[5].kind = 2; ev[5].reg_idx = REG_SIOMLT_SEND; ev[5].val = 0x9999u;
      net_run_frame(net, ev, 6, ord);

      check("2P Multi back-to-back after IRQ updated words",
            net_read_io(net, 0, REG_SIOMULTI0) == 0x8888u &&
            net_read_io(net, 0, REG_SIOMULTI1) == 0x9999u &&
            net_read_io(net, 1, REG_SIOMULTI0) == 0x8888u &&
            net_read_io(net, 1, REG_SIOMULTI1) == 0x9999u);
      check("2P Multi zero bus breaches", net->breaches == 0);
      net_close_all(net);
   }

   check("2P Multi reversed order matches lowest registers",
         net_read_io(&bus_low, 0, REG_SIOMULTI0) ==
         net_read_io(&bus_rev, 0, REG_SIOMULTI0) &&
         net_read_io(&bus_low, 0, REG_SIOMULTI1) ==
         net_read_io(&bus_rev, 0, REG_SIOMULTI1) &&
         net_read_io(&bus_low, 1, REG_SIOCNT) ==
         net_read_io(&bus_rev, 1, REG_SIOCNT));
   check("2P Multi reversed order produces identical wire logs",
         wire_logs_equal(&bus_low, &bus_rev));

   /* Verify child word_ready_tick defers latching until now >= word_ready_tick
    * even when master's XFER_START lands earlier than child's word_ready_tick */
   {
      struct net_bus *net = &bus_low;
      struct net_event ev[6];
      uint64_t t_a = LINK_GBA_FRAME_SPAN + 1000ULL;
      uint64_t t_fin_a = t_a + 359ULL + 5755ULL;
      uint64_t targets[2];
      net_reset_bus(net, 2, true);
      net_open_all(net);

      memset(ev, 0, sizeof(ev));
      ev[0].console = 0; ev[0].tick = 100; ev[0].kind = 1; ev[0].val = 0x0000u;
      ev[1].console = 0; ev[1].tick = 100; ev[1].kind = 0; ev[1].val = 0x6003u;
      ev[2].console = 1; ev[2].tick = 100; ev[2].kind = 1; ev[2].val = 0x0000u;
      ev[3].console = 1; ev[3].tick = 100; ev[3].kind = 0; ev[3].val = 0x6003u;
      net_run_frame(net, ev, 4, NET_ORDER_LOWEST);

      net_begin_frame(net, NET_ORDER_LOWEST);
      net->cons[1].overshoot_cycles = 20;
      memset(ev, 0, sizeof(ev));
      ev[0].console = 0; ev[0].tick = t_a;
      ev[0].kind = 2; ev[0].reg_idx = REG_SIOMLT_SEND; ev[0].val = 0x1010u;
      ev[1].console = 0; ev[1].tick = t_a;
      ev[1].kind = 0; ev[1].val = 0x6083u;
      ev[2].console = 1; ev[2].tick = t_a;
      ev[2].kind = 2; ev[2].reg_idx = REG_SIOMLT_SEND; ev[2].val = 0x2020u;
      targets[0] = t_fin_a + 5ULL;
      targets[1] = t_fin_a + 5ULL;
      net_run_slice(net, targets, ev, 3, NET_ORDER_LOWEST);
      net->cons[1].overshoot_cycles = 0;

      /* Child overshot t_fin_a to t_fin_a + 20 -> word_ready_tick = t_fin_a + 379.
       * Master starts B at t_fin_a + 5 -> t_start_b = t_fin_a + 364 (< 379).
       * Child writes 0x4040 at t_fin_a + 370 (after t_start_b, before 379). */
      memset(ev, 0, sizeof(ev));
      ev[0].console = 0; ev[0].tick = t_fin_a + 5ULL;
      ev[0].kind = 2; ev[0].reg_idx = REG_SIOMLT_SEND; ev[0].val = 0x3030u;
      ev[1].console = 0; ev[1].tick = t_fin_a + 5ULL;
      ev[1].kind = 0; ev[1].val = 0x6083u;
      ev[2].console = 1; ev[2].tick = t_fin_a + 370ULL;
      ev[2].kind = 2; ev[2].reg_idx = REG_SIOMLT_SEND; ev[2].val = 0x4040u;
      targets[0] = t_fin_a + 372ULL;
      targets[1] = t_fin_a + 372ULL;
      net_run_slice(net, targets, ev, 3, NET_ORDER_LOWEST);
      check("2P Multi child holds pending_start while now < word_ready_tick",
            net->cons[1].sio.pending_start &&
            net->cons[1].sio.bus.now < net->cons[1].sio.word_ready_tick);

      targets[0] = 2ULL * LINK_GBA_FRAME_SPAN;
      targets[1] = 2ULL * LINK_GBA_FRAME_SPAN;
      net_run_slice(net, targets, ev, 3, NET_ORDER_LOWEST);
      net_end_frame(net, NET_ORDER_LOWEST);

      check("2P Multi child word_ready_tick defers latch past t_start_b",
            net_read_io(net, 0, REG_SIOMULTI0) == 0x3030u &&
            net_read_io(net, 0, REG_SIOMULTI1) == 0x4040u &&
            net_read_io(net, 1, REG_SIOMULTI0) == 0x3030u &&
            net_read_io(net, 1, REG_SIOMULTI1) == 0x4040u);
      check("2P Multi word_ready_tick test zero breaches", net->breaches == 0);
      net_close_all(net);
   }

   /* Part B: 4P Multiplayer @ 9600 baud */
   for (pass = 0; pass < 2; pass++)
   {
      struct net_bus *net = (pass == 0) ? &bus_low : &bus_rev;
      enum net_step_order ord = (pass == 0) ?
         NET_ORDER_LOWEST : NET_ORDER_REVERSED;
      struct net_event ev[16];
      unsigned i;
      unsigned evn = 0;

      net_reset_bus(net, 4, true);
      net_open_all(net);

      memset(ev, 0, sizeof(ev));
      for (i = 0; i < 4; i++)
      {
         ev[evn].console = i; ev[evn].tick = 100; ev[evn].kind = 1; ev[evn].val = 0x0000u; evn++;
         ev[evn].console = i; ev[evn].tick = 100; ev[evn].kind = 0; ev[evn].val = 0x6000u; evn++;
         ev[evn].console = i; ev[evn].tick = 5500; ev[evn].kind = 2;
         ev[evn].reg_idx = REG_SIOMLT_SEND; ev[evn].val = (u16)(0xA000u + i * 0x1111u); evn++;
      }
      /* Seat 0 starts 4P @ 9600 baud at tick 6000 */
      ev[evn].console = 0; ev[evn].tick = 6000; ev[evn].kind = 0; ev[evn].val = 0x6080u; evn++;

      net_run_frame(net, ev, evn, ord);

      for (i = 0; i < 4; i++)
      {
         u16 cnt = net_read_io(net, i, REG_SIOCNT);
         u16 exp_slave = (i == 0) ? 0u : 0x0004u;
         check("4P Multi SIOCNT ID/Slave/SD/not-busy",
               (cnt & 0x00FCu) == (u16)((i << 4) | exp_slave | 0x0008u));
         check("4P Multi all 4 SIOMULTI words received",
               net_read_io(net, i, REG_SIOMULTI0) == 0xA000u &&
               net_read_io(net, i, REG_SIOMULTI1) == 0xB111u &&
               net_read_io(net, i, REG_SIOMULTI2) == 0xC222u &&
               net_read_io(net, i, REG_SIOMULTI3) == 0xD333u);
         check("4P Multi IRQ fired once", net->cons[i].irq_count == 1);
      }
      check("4P Multi 9600 duration == 125829",
            net->cons[0].sio.finish_tick - (6000ULL + 655ULL) == 125829ULL);
      check("4P Multi zero breaches", net->breaches == 0);
      net_close_all(net);
   }
   check("4P Multi reversed order produces identical wire logs",
         wire_logs_equal(&bus_low, &bus_rev));
}

static void test_sio_normal8_2mhz_and_normal32_chain(void)
{
   static struct net_bus net;
   struct net_event ev[8];
   unsigned f;

   /* Part A: 2P Normal 8-bit @ 2 MHz (64 cycles, sync_grain = 32, no idle grain)
    * with 16-cycle instruction overshoot across completion */
   net_reset_bus(&net, 2, true);
   net_open_all(&net);

   memset(ev, 0, sizeof(ev));
   ev[0].console = 0; ev[0].tick = 100; ev[0].kind = 1; ev[0].val = 0x0000u;
   ev[1].console = 0; ev[1].tick = 100; ev[1].kind = 0; ev[1].val = 0x4003u; /* Norm8 master 2MHz IRQ */
   ev[2].console = 1; ev[2].tick = 100; ev[2].kind = 1; ev[2].val = 0x0000u;
   ev[3].console = 1; ev[3].tick = 100; ev[3].kind = 0; ev[3].val = 0x4082u; /* Norm8 slave armed IRQ */
   net_run_frame(&net, ev, 4, NET_ORDER_LOWEST);

   /* Run 60 frames (~1 second) idle to confirm Normal mode NEVER uses 4096 idle grain */
   for (f = 0; f < 60; f++)
      net_run_frame(&net, NULL, 0, NET_ORDER_LOWEST);
   check("Normal-8 keeps sync_grain == 32 after 1s idle (no idle grain)",
         net.cons[0].sio.sync_grain == 32ULL &&
         net.cons[1].sio.sync_grain == 32ULL);
   check("Normal-8 linked idle mirrors RCNT SC/SD/SI/SO and clears SIOCNT SI",
         (net_read_io(&net, 0, REG_SIOCNT) & 0x0004u) == 0u &&
         (net_read_io(&net, 0, REG_RCNT) & 0x000Fu) == 0x0003u);

   /* Now run transfer with 16-cycle simulated instruction overshoot */
   net.cons[0].overshoot_cycles = 16;
   net.cons[1].overshoot_cycles = 16;
   memset(ev, 0, sizeof(ev));
   {
      uint64_t base = 61ULL * LINK_GBA_FRAME_SPAN;
      ev[0].console = 0; ev[0].tick = base + 500ULL;
      ev[0].kind = 2; ev[0].reg_idx = REG_SIODATA8; ev[0].val = 0x005Au;
      ev[1].console = 1; ev[1].tick = base + 500ULL;
      ev[1].kind = 2; ev[1].reg_idx = REG_SIODATA8; ev[1].val = 0x00C3u;
      ev[2].console = 0; ev[2].tick = base + 1000ULL;
      ev[2].kind = 0; ev[2].val = 0x4083u;
      net_run_frame(&net, ev, 3, NET_ORDER_LOWEST);
   }
   net.cons[0].overshoot_cycles = 0;
   net.cons[1].overshoot_cycles = 0;

   check("Normal-8 2MHz both sides exchanged bytes with 16-cycle overshoot",
         (net_read_io(&net, 0, REG_SIODATA8) & 0xFFu) == 0xC3u &&
         (net_read_io(&net, 1, REG_SIODATA8) & 0xFFu) == 0x5Au);
   check("Normal-8 2MHz SIOCNT busy cleared & IRQ fired",
         (net_read_io(&net, 0, REG_SIOCNT) & 0x0080u) == 0 &&
         (net_read_io(&net, 1, REG_SIOCNT) & 0x0080u) == 0 &&
         net.cons[0].irq_count == 1 && net.cons[1].irq_count == 1);
   check("Normal-8 2MHz grant passed finish_tick",
         net.cons[0].sio.bus.grant > net.cons[0].sio.finish_tick &&
         net.cons[1].sio.bus.grant > net.cons[1].sio.finish_tick);
   check("Normal-8 2MHz zero breaches", net.breaches == 0);
   net_close_all(&net);

   /* Part B: 3P Normal 32-bit @ 2 MHz (256 cycles, sync_grain = 128) daisy-chain */
   net_reset_bus(&net, 3, true);
   net_open_all(&net);
   memset(ev, 0, sizeof(ev));
   ev[0].console = 0; ev[0].tick = 100; ev[0].kind = 1; ev[0].val = 0x0000u;
   ev[1].console = 0; ev[1].tick = 100; ev[1].kind = 0; ev[1].val = 0x5003u; /* Norm32 master 2MHz */
   ev[2].console = 1; ev[2].tick = 100; ev[2].kind = 1; ev[2].val = 0x0000u;
   ev[3].console = 1; ev[3].tick = 100; ev[3].kind = 0; ev[3].val = 0x5082u;
   ev[4].console = 2; ev[4].tick = 100; ev[4].kind = 1; ev[4].val = 0x0000u;
   ev[5].console = 2; ev[5].tick = 100; ev[5].kind = 0; ev[5].val = 0x5002u; /* slave NOT armed still latches */
   net_run_frame(&net, ev, 6, NET_ORDER_LOWEST);

   check("Normal-32 sync_grain == 128",
         net.cons[0].sio.sync_grain == 128ULL &&
         net.cons[1].sio.sync_grain == 128ULL);

   memset(ev, 0, sizeof(ev));
   {
      uint64_t base = LINK_GBA_FRAME_SPAN;
      ev[0].console = 0; ev[0].tick = base + 500ULL;
      ev[0].kind = 2; ev[0].reg_idx = REG_SIODATA32_L; ev[0].val = 0x3344u;
      ev[1].console = 0; ev[1].tick = base + 500ULL;
      ev[1].kind = 2; ev[1].reg_idx = REG_SIODATA32_H; ev[1].val = 0x1122u;
      ev[2].console = 1; ev[2].tick = base + 500ULL;
      ev[2].kind = 2; ev[2].reg_idx = REG_SIODATA32_L; ev[2].val = 0x7788u;
      ev[3].console = 1; ev[3].tick = base + 500ULL;
      ev[3].kind = 2; ev[3].reg_idx = REG_SIODATA32_H; ev[3].val = 0x5566u;
      ev[4].console = 2; ev[4].tick = base + 500ULL;
      ev[4].kind = 2; ev[4].reg_idx = REG_SIODATA32_L; ev[4].val = 0xBBCCu;
      ev[5].console = 2; ev[5].tick = base + 500ULL;
      ev[5].kind = 2; ev[5].reg_idx = REG_SIODATA32_H; ev[5].val = 0x99AAu;
      ev[6].console = 0; ev[6].tick = base + 1000ULL;
      ev[6].kind = 0; ev[6].val = 0x5083u;
      net_run_frame(&net, ev, 7, NET_ORDER_LOWEST);
   }
   check("Normal-32 3P daisy-chain routing",
         net_read_io32(&net, 0, REG_SIODATA32_L) == 0xFFFFFFFFu &&
         net_read_io32(&net, 1, REG_SIODATA32_L) == 0x11223344u &&
         net_read_io32(&net, 2, REG_SIODATA32_L) == 0x55667788u);
   check("Normal-32 3P zero breaches", net.breaches == 0);
   net_close_all(&net);

   /* Part C: Normal-8 @ 2 MHz XFER_START landing during <= 32-cycle advance
    * overshoot must latch XFER_DATA immediately without a dt == 0 retry */
   net_reset_bus(&net, 2, true);
   net_open_all(&net);
   memset(ev, 0, sizeof(ev));
   ev[0].console = 0; ev[0].tick = 100; ev[0].kind = 1; ev[0].val = 0x0000u;
   ev[1].console = 0; ev[1].tick = 100; ev[1].kind = 0; ev[1].val = 0x4003u;
   ev[2].console = 1; ev[2].tick = 100; ev[2].kind = 1; ev[2].val = 0x0000u;
   ev[3].console = 1; ev[3].tick = 100; ev[3].kind = 0; ev[3].val = 0x4082u;
   net_run_frame(&net, ev, 4, NET_ORDER_LOWEST);

   {
      uint64_t base = LINK_GBA_FRAME_SPAN;
      uint64_t targets[2];
      unsigned xfer_data_before;
      unsigned xfer_data_after;
      u32 slave_nev;

      net_begin_frame(&net, NET_ORDER_LOWEST);
      memset(ev, 0, sizeof(ev));
      ev[0].console = 0; ev[0].tick = base + 992ULL;
      ev[0].kind = 2; ev[0].reg_idx = REG_SIODATA8; ev[0].val = 0x005Au;
      ev[1].console = 1; ev[1].tick = base + 992ULL;
      ev[1].kind = 2; ev[1].reg_idx = REG_SIODATA8; ev[1].val = 0x00C3u;
      ev[2].console = 0; ev[2].tick = base + 992ULL;
      ev[2].kind = 0; ev[2].val = 0x4083u;
      targets[0] = base + 1000ULL;
      targets[1] = base + 1000ULL;
      net_run_slice(&net, targets, ev, 3, NET_ORDER_LOWEST);

      /* Advance Master to base + 1024 and publish safe = base + 1056 */
      targets[0] = base + 1024ULL;
      net_run_slice(&net, targets, NULL, 0, NET_ORDER_LOWEST);
      net_con_enter(&net, 0);
      link_sio_ctx_update(&net.cons[0].sio, 0);
      net_con_leave(&net, 0);

      /* Slave is at base + 1000 with grant = base + 1024; XFER_START at
       * base + 1024 is not yet receivable. Step Slave once by 40 cycles
       * (16-cycle overshoot past grant = 1024, <= 32) without any dt == 0 retry. */
      xfer_data_before = net_count_wire_kind(&net, 1, LINK_SIO_MSG_XFER_DATA);
      g_net = &net;
      net_con_enter(&net, 1);
      link_sio_ctx_update(&net.cons[1].sio, 40);
      slave_nev = link_sio_ctx_next_event(&net.cons[1].sio);
      net_con_leave(&net, 1);
      xfer_data_after = net_count_wire_kind(&net, 1, LINK_SIO_MSG_XFER_DATA);

      check("Normal-8 overshoot landing latches XFER_DATA immediately in single update",
            !net.cons[1].sio.pending_start &&
            xfer_data_after == xfer_data_before + 1u &&
            slave_nev > 0u);

      targets[0] = 2ULL * LINK_GBA_FRAME_SPAN;
      targets[1] = 2ULL * LINK_GBA_FRAME_SPAN;
      net_run_slice(&net, targets, NULL, 0, NET_ORDER_LOWEST);
      net_end_frame(&net, NET_ORDER_LOWEST);

      check("Normal-8 overshoot landing exchanges both bytes cleanly",
            (net_read_io(&net, 0, REG_SIODATA8) & 0xFFu) == 0xC3u &&
            (net_read_io(&net, 1, REG_SIODATA8) & 0xFFu) == 0x5Au);
      check("Normal-8 overshoot landing zero breaches", net.breaches == 0);
   }
   net_close_all(&net);
}

static void test_sio_gpio_lines(void)
{
   static struct net_bus net;
   struct net_event ev[6];
   unsigned lines_before;

   /* Part A: Unlinked RCNT reads back as written */
   net_reset_bus(&net, 1, false);
   net_open_all(&net);
   net_begin_frame(&net, NET_ORDER_LOWEST);
   net_con_enter(&net, 0);
   link_sio_ctx_write_rcnt(&net.cons[0].sio, 0x8035u);
   link_sio_ctx_update(&net.cons[0].sio, 0);
   net_con_leave(&net, 0);
   check("Unlinked GPIO RCNT reads back as written",
         net_read_io(&net, 0, REG_RCNT) == 0x8035u);
   net_end_frame(&net, NET_ORDER_LOWEST);
   net_close_all(&net);

   /* Part B: 2P GPIO LINES publish, wired-AND SC/SD, SO->SI, output readback */
   net_reset_bus(&net, 2, true);
   net_open_all(&net);

   net_run_frame(&net, NULL, 0, NET_ORDER_LOWEST);
   check("No LINES published before first RCNT write",
         net_count_wire_kind(&net, 0, LINK_SIO_MSG_LINES) == 0 &&
         net_count_wire_kind(&net, 1, LINK_SIO_MSG_LINES) == 0);

   /* First RCNT write on seat 0 (even with low byte 0x00) publishes LINES */
   memset(ev, 0, sizeof(ev));
   ev[0].console = 0; ev[0].tick = LINK_GBA_FRAME_SPAN + 500ULL;
   ev[0].kind = 1; ev[0].val = 0x8000u;
   /* Repeated write with same low byte 0x00 does not publish again */
   ev[1].console = 0; ev[1].tick = LINK_GBA_FRAME_SPAN + 20000ULL;
   ev[1].kind = 1; ev[1].val = 0x8000u;
   net_run_frame(&net, ev, 2, NET_ORDER_LOWEST);
   check("First RCNT write publishes LINES once; same low byte does not",
         net_count_wire_kind(&net, 0, LINK_SIO_MSG_LINES) == 1);

   lines_before = net_count_wire_kind(&net, 0, LINK_SIO_MSG_LINES);
   /* Seat 0: SC=out 0, SO=out 0, SD=in, SI=in (0x8090)
    * Seat 1: SD=out 1, SC=in, SI=in, SO=in, SI_IRQ=1 (0x8122) */
   memset(ev, 0, sizeof(ev));
   ev[0].console = 0; ev[0].tick = 2ULL * LINK_GBA_FRAME_SPAN + 100ULL;
   ev[0].kind = 1; ev[0].val = 0x8090u;
   ev[1].console = 1; ev[1].tick = 2ULL * LINK_GBA_FRAME_SPAN + 100ULL;
   ev[1].kind = 1; ev[1].val = 0x8122u;
   net_run_frame(&net, ev, 2, NET_ORDER_LOWEST);

   check("LINES sent again when low byte changes",
         net_count_wire_kind(&net, 0, LINK_SIO_MSG_LINES) == lines_before + 1);
   check("Seat 1 sees wired-AND SC=0, local out SD=1, peer SO->SI=0, float SO=1",
         net_read_io(&net, 1, REG_RCNT) == 0x812Au);
   check("Seat 0 keeps local outputs SC=0/SO=0 and sees wired SD=1/undriven SI=1",
         net_read_io(&net, 0, REG_RCNT) == 0x8096u);
   check("GPIO LINES does not fire RCNT bit 8 SI IRQ",
         net.cons[1].irq_count == 0);

   /* Seat 0 drives SC=1, SO=1 (0x8099); Seat 1 drives SD=0 (0x8120) */
   memset(ev, 0, sizeof(ev));
   ev[0].console = 0; ev[0].tick = 3ULL * LINK_GBA_FRAME_SPAN + 100ULL;
   ev[0].kind = 1; ev[0].val = 0x8099u;
   ev[1].console = 1; ev[1].tick = 3ULL * LINK_GBA_FRAME_SPAN + 100ULL;
   ev[1].kind = 1; ev[1].val = 0x8120u;
   net_run_frame(&net, ev, 2, NET_ORDER_LOWEST);

   check("Seat 0 sees SD=0 wired-AND, SI=1, local SC=1/SO=1",
         net_read_io(&net, 0, REG_RCNT) == 0x809Du);
   check("Seat 1 sees SC=1, SI=1 from peer SO=1, local SD=0, float SO=1",
         net_read_io(&net, 1, REG_RCNT) == 0x812Du);
   check("GPIO zero breaches", net.breaches == 0);
   net_close_all(&net);
}

static void test_sio_hotplug_renumber_and_release(void)
{
   static struct net_bus net;
   struct net_event ev[8];
   uint32_t gen_before;
   unsigned i;
   bool ack_mode_seen = false;
   bool ack_lines_seen = false;
   uint32_t expected_token;

   /* 1. Hot-plug without guest register write */
   net_reset_bus(&net, 2, false); /* Both start unlinked */
   net_open_all(&net);

   memset(ev, 0, sizeof(ev));
   ev[0].console = 0; ev[0].tick = 100; ev[0].kind = 1; ev[0].val = 0x0000u;
   ev[1].console = 0; ev[1].tick = 100; ev[1].kind = 0; ev[1].val = 0x2003u;
   net_run_frame(&net, ev, 2, NET_ORDER_LOWEST);

   check("Unlinked MULTI has Slave=1, SD=1, ID=0, RCNT=0x0F",
         (net_read_io(&net, 0, REG_SIOCNT) & 0x00FCu) == 0x000Cu &&
         (net_read_io(&net, 0, REG_RCNT) & 0x000Fu) == 0x000Fu);
   check("Unlinked frame makes only 2 advances (start+end)",
         net.slots[0].advance_count == 2);

   /* Hot-plug seat 0 & seat 1 via WAKE_TOPOLOGY (no write to SIOCNT on seat 0) */
   net.slots[0].cabled = true; net.slots[0].self_id = 0; net.slots[0].peers = 2;
   net.slots[0].pending_wake = RETRO_LINK_WAKE_TOPOLOGY;
   net.slots[1].cabled = true; net.slots[1].self_id = 1; net.slots[1].peers = 2;
   net.slots[1].pending_wake = RETRO_LINK_WAKE_TOPOLOGY;

   net_begin_frame(&net, NET_ORDER_LOWEST);
   check("Hot-plug immediately clears Slave (bit 2) and RCNT SI/SD on seat 0",
         (net_read_io(&net, 0, REG_SIOCNT) & 0x003Cu) == 0x0000u &&
         (net_read_io(&net, 0, REG_RCNT) & 0x000Fu) == 0x0009u);
   /* Finish Frame 2 while seat 1 enters MULTI */
   memset(ev, 0, sizeof(ev));
   ev[0].console = 1; ev[0].tick = LINK_GBA_FRAME_SPAN + 500ULL;
   ev[0].kind = 1; ev[0].val = 0x0000u;
   ev[1].console = 1; ev[1].tick = LINK_GBA_FRAME_SPAN + 500ULL;
   ev[1].kind = 0; ev[1].val = 0x2003u;
   {
      uint64_t targets[2];
      targets[0] = net.cons[0].sio.bus.frame_end;
      targets[1] = net.cons[1].sio.bus.frame_end;
      net_run_slice(&net, targets, ev, 2, NET_ORDER_LOWEST);
   }
   net_end_frame(&net, NET_ORDER_LOWEST);

   check("Hot-plug updates SD=1 on seat 0 once peer announces MULTI",
         (net_read_io(&net, 0, REG_SIOCNT) & 0x003Cu) == 0x0008u &&
         (net_read_io(&net, 0, REG_RCNT) & 0x0002u) == 0x0002u);

   /* 2. Seat renumbering: (self_id=0, peers=2) -> (self_id=2, peers=4) */
   gen_before = net.cons[0].sio.state_generation;

   /* Queue a stale unicast held message before renumber and verify it is discarded */
   {
      const uint8_t stale[12] = { 0xDEu, 0xADu, 0xBEu, 0xEFu, 0, 0, 0, 0, 0, 0, 0, 0 };
      link_bus_send(&net.cons[0].sio.bus, net.cons[0].sio.bus.now + 10ULL,
            1u, stale, sizeof(stale));
      check("Held message queued before renumber",
            net.cons[0].sio.bus.held_count == 1u);
   }

   /* Swap slot 0 to seat 2 (peers=4) and slot 1 to seat 3 (peers=4) so
    * seat 3 sends STATE_ACK to seat 2. */
   net.slots[0].self_id = 2; net.slots[0].peers = 4;
   net.slots[0].pending_wake = RETRO_LINK_WAKE_TOPOLOGY;
   net.slots[1].self_id = 3; net.slots[1].peers = 4;
   net.slots[1].pending_wake = RETRO_LINK_WAKE_TOPOLOGY;

   net_begin_frame(&net, NET_ORDER_LOWEST);
   check("Renumber discards stale held messages before flushing",
         net.cons[0].sio.bus.held_count == 0u &&
         net_count_wire_kind(&net, 2, 0xDEu) == 0u);
   {
      uint64_t targets[2];
      targets[0] = net.cons[0].sio.bus.frame_end;
      targets[1] = net.cons[1].sio.bus.frame_end;
      net_run_slice(&net, targets, NULL, 0, NET_ORDER_LOWEST);
   }
   net_end_frame(&net, NET_ORDER_LOWEST);

   check("Renumber increments state_generation",
         net.cons[0].sio.state_generation > gen_before);
   check("Renumber immediately updates SIOCNT ID=2 and Slave=1",
         (net_read_io(&net, 0, REG_SIOCNT) & 0x0034u) == 0x0024u);
   check("Renumber re-announces MODE and LINES",
         net_count_wire_kind(&net, 2, LINK_SIO_MSG_MODE) >= 1 &&
         net_count_wire_kind(&net, 2, LINK_SIO_MSG_LINES) >= 1);

   expected_token = (net.cons[0].sio.state_generation & 0x3FFFFFFFu) |
      LINK_SIO_TOKEN_CARTRIDGE;
   for (i = 0; i < net.wire_count; i++)
   {
      if (net.wire_log[i].from == 3 && net.wire_log[i].to == 2 &&
          net.wire_log[i].len == 12 &&
          net.wire_log[i].data[0] == LINK_SIO_MSG_STATE_ACK)
      {
         const uint8_t *rp = net.wire_log[i].data + 4;
         uint32_t mask = link_take32(&rp);
         uint32_t tok  = link_take32(&rp);
         if (tok == expected_token)
         {
            if (mask & 1u) ack_mode_seen = true;
            if (mask & 2u) ack_lines_seen = true;
         }
      }
   }
   check("Renumber receives unicast STATE_ACK echoing state_token for MODE & LINES",
         ack_mode_seen && ack_lines_seen &&
         (net.cons[0].sio.peer_mode_acks & (1u << 3)) != 0 &&
         (net.cons[0].sio.peer_line_acks & (1u << 3)) != 0);
   check("Hot-plug & renumber zero breaches", net.breaches == 0);
   net_close_all(&net);

   /* 3. Bus release (WAKE_DETACHED) mid-transfer */
   net_reset_bus(&net, 2, true);
   net_open_all(&net);
   memset(ev, 0, sizeof(ev));
   ev[0].console = 0; ev[0].tick = 100; ev[0].kind = 1; ev[0].val = 0x0000u;
   ev[1].console = 0; ev[1].tick = 100; ev[1].kind = 0; ev[1].val = 0x6003u;
   ev[2].console = 1; ev[2].tick = 100; ev[2].kind = 1; ev[2].val = 0x0000u;
   ev[3].console = 1; ev[3].tick = 100; ev[3].kind = 0; ev[3].val = 0x6003u;
   net_run_frame(&net, ev, 4, NET_ORDER_LOWEST);

   /* Start transfer in Frame 2, then trigger WAKE_DETACHED mid-transfer */
   {
      uint64_t f2_start = LINK_GBA_FRAME_SPAN;
      uint64_t targets[2];
      net_begin_frame(&net, NET_ORDER_LOWEST);
      memset(ev, 0, sizeof(ev));
      ev[0].console = 0; ev[0].tick = f2_start + 500ULL;
      ev[0].kind = 2; ev[0].reg_idx = REG_SIOMLT_SEND; ev[0].val = 0x1234u;
      ev[1].console = 0; ev[1].tick = f2_start + 500ULL;
      ev[1].kind = 0; ev[1].val = 0x6083u;
      targets[0] = f2_start + 2000ULL;
      targets[1] = f2_start + 2000ULL;
      net_run_slice(&net, targets, ev, 2, NET_ORDER_LOWEST);

      check("Transfer active before WAKE_DETACHED",
            net.cons[0].sio.transfer_active &&
            (net_read_io(&net, 0, REG_SIOCNT) & 0x0080u) != 0);

      /* Trigger release */
      net.slots[0].detached = true;
      net.slots[1].detached = true;
      targets[0] = 2ULL * LINK_GBA_FRAME_SPAN;
      targets[1] = 2ULL * LINK_GBA_FRAME_SPAN;
      net_run_slice(&net, targets, NULL, 0, NET_ORDER_LOWEST);
      net_end_frame(&net, NET_ORDER_LOWEST);
   }

   check("WAKE_DETACHED finishes transfer cleanly with 0xFFFF and clears busy",
         !net.cons[0].sio.transfer_active &&
         !net.cons[1].sio.transfer_active &&
         (net_read_io(&net, 0, REG_SIOCNT) & 0x0080u) == 0 &&
         (net_read_io(&net, 1, REG_SIOCNT) & 0x0080u) == 0 &&
         net_read_io(&net, 0, REG_SIOMULTI0) == 0xFFFFu &&
         net_read_io(&net, 0, REG_SIOMULTI1) == 0xFFFFu &&
         net_read_io(&net, 1, REG_SIOMULTI0) == 0xFFFFu &&
         net_read_io(&net, 1, REG_SIOMULTI1) == 0xFFFFu);
   check("WAKE_DETACHED zero breaches", net.breaches == 0);
   net_close_all(&net);

   /* 4. 30-cycle overshoot past frame_end during Multi start */
   net_reset_bus(&net, 2, true);
   net_open_all(&net);
   memset(ev, 0, sizeof(ev));
   ev[0].console = 0; ev[0].tick = 100; ev[0].kind = 1; ev[0].val = 0x0000u;
   ev[1].console = 0; ev[1].tick = 100; ev[1].kind = 0; ev[1].val = 0x6003u;
   ev[2].console = 1; ev[2].tick = 100; ev[2].kind = 1; ev[2].val = 0x0000u;
   ev[3].console = 1; ev[3].tick = 100; ev[3].kind = 0; ev[3].val = 0x6003u;
   net_run_frame(&net, ev, 4, NET_ORDER_LOWEST);

   {
      uint64_t f2_end = 2ULL * LINK_GBA_FRAME_SPAN;
      uint64_t targets[2];
      unsigned xfer_sent_before;
      unsigned xfer_sent_after_fstart;

      net_begin_frame(&net, NET_ORDER_LOWEST);
      targets[0] = f2_end - 10ULL;
      targets[1] = f2_end;
      net_run_slice(&net, targets, NULL, 0, NET_ORDER_LOWEST);

      /* Simulate 40-cycle instruction overshoot on seat 0 (30 cycles past frame_end)
       * writing SIOMLT_SEND and starting Multi transfer inside overshoot */
      net_con_enter(&net, 0);
      link_sio_ctx_update(&net.cons[0].sio, 40);
      write_ioreg(REG_SIOMLT_SEND, 0xCAFEu);
      link_sio_ctx_write_siocnt(&net.cons[0].sio, 0x6083u);
      link_sio_ctx_update(&net.cons[0].sio, 0);
      net_con_leave(&net, 0);

      net_con_enter(&net, 1);
      write_ioreg(REG_SIOMLT_SEND, 0xBABEu);
      net_con_leave(&net, 1);

      xfer_sent_before = net_count_wire_kind(&net, 0, LINK_SIO_MSG_XFER_START);
      check("Overshoot send held in bus.held[] before frame_end",
            xfer_sent_before == 0 && net.cons[0].sio.bus.held_count == 2);

      net_end_frame(&net, NET_ORDER_LOWEST);
      check("Overshoot send still held after frame_end",
            net.cons[0].sio.bus.held_count == 2);

      /* Frame 3 start flushes held sends and completes transfer cleanly */
      net_begin_frame(&net, NET_ORDER_LOWEST);
      xfer_sent_after_fstart =
         net_count_wire_kind(&net, 0, LINK_SIO_MSG_XFER_START);
      check("Held XFER_START flushed at next frame_start",
            xfer_sent_after_fstart == 1 &&
            net.cons[0].sio.bus.held_count == 0);
      targets[0] = 3ULL * LINK_GBA_FRAME_SPAN;
      targets[1] = 3ULL * LINK_GBA_FRAME_SPAN;
      net_run_slice(&net, targets, NULL, 0, NET_ORDER_LOWEST);
      net_end_frame(&net, NET_ORDER_LOWEST);

      check("Overshoot transfer completes cleanly on both seats",
            net_read_io(&net, 0, REG_SIOMULTI0) == 0xCAFEu &&
            net_read_io(&net, 0, REG_SIOMULTI1) == 0xBABEu &&
            net_read_io(&net, 1, REG_SIOMULTI0) == 0xCAFEu &&
            net_read_io(&net, 1, REG_SIOMULTI1) == 0xBABEu);
      check("Overshoot test zero breaches", net.breaches == 0);
   }
   net_close_all(&net);

   /* 5. Boundary test: finish_tick == frame_end defers completion to Frame 2 */
   net_reset_bus(&net, 2, true);
   net_open_all(&net);
   memset(ev, 0, sizeof(ev));
   ev[0].console = 0; ev[0].tick = 100; ev[0].kind = 1; ev[0].val = 0x0000u;
   ev[1].console = 0; ev[1].tick = 100; ev[1].kind = 0; ev[1].val = 0x4003u;
   ev[2].console = 1; ev[2].tick = 100; ev[2].kind = 1; ev[2].val = 0x0000u;
   ev[3].console = 1; ev[3].tick = 100; ev[3].kind = 0; ev[3].val = 0x4082u;
   net_run_frame(&net, ev, 4, NET_ORDER_LOWEST);

   {
      /* Start Normal-8 2 MHz (64 cyc, grain 32) at tick frame_end - 96 so
       * t_start = frame_end - 64 and finish_tick == frame_end */
      uint64_t f2_end = 2ULL * LINK_GBA_FRAME_SPAN;
      memset(ev, 0, sizeof(ev));
      ev[0].console = 0; ev[0].tick = f2_end - 96ULL;
      ev[0].kind = 2; ev[0].reg_idx = REG_SIODATA8; ev[0].val = 0x12u;
      ev[1].console = 1; ev[1].tick = f2_end - 96ULL;
      ev[1].kind = 2; ev[1].reg_idx = REG_SIODATA8; ev[1].val = 0x34u;
      ev[2].console = 0; ev[2].tick = f2_end - 96ULL;
      ev[2].kind = 0; ev[2].val = 0x4083u;
      net_run_frame(&net, ev, 3, NET_ORDER_LOWEST);

      check("finish_tick == frame_end defers completion across boundary",
            net.cons[0].sio.finish_tick == f2_end &&
            net.cons[0].sio.transfer_active &&
            (net_read_io(&net, 0, REG_SIOCNT) & 0x0080u) != 0);

      net_run_frame(&net, NULL, 0, NET_ORDER_LOWEST);
      check("Deferred transfer completes cleanly in next frame",
            !net.cons[0].sio.transfer_active &&
            !net.cons[1].sio.transfer_active &&
            (net_read_io(&net, 0, REG_SIODATA8) & 0xFFu) == 0x34u &&
            (net_read_io(&net, 1, REG_SIODATA8) & 0xFFu) == 0x12u);
      check("finish_tick == frame_end zero breaches", net.breaches == 0);
   }
   net_close_all(&net);

   /* 6. Boundary test: finish_tick < frame_end with overshoot past frame_end
    * completes on the same frame and raises IRQ_SERIAL. */
   net_reset_bus(&net, 2, true);
   net_open_all(&net);
   memset(ev, 0, sizeof(ev));
   ev[0].console = 0; ev[0].tick = 100; ev[0].kind = 1; ev[0].val = 0x0000u;
   ev[1].console = 0; ev[1].tick = 100; ev[1].kind = 0; ev[1].val = 0x4003u;
   ev[2].console = 1; ev[2].tick = 100; ev[2].kind = 1; ev[2].val = 0x0000u;
   ev[3].console = 1; ev[3].tick = 100; ev[3].kind = 0; ev[3].val = 0x4082u;
   net_run_frame(&net, ev, 4, NET_ORDER_LOWEST);

   {
      uint64_t f2_end = 2ULL * LINK_GBA_FRAME_SPAN;
      uint64_t targets[2];
      bool irq_on_overshoot;

      net_begin_frame(&net, NET_ORDER_LOWEST);
      memset(ev, 0, sizeof(ev));
      ev[0].console = 0; ev[0].tick = f2_end - 120ULL;
      ev[0].kind = 2; ev[0].reg_idx = REG_SIODATA8; ev[0].val = 0xABu;
      ev[1].console = 1; ev[1].tick = f2_end - 120ULL;
      ev[1].kind = 2; ev[1].reg_idx = REG_SIODATA8; ev[1].val = 0xCDu;
      ev[2].console = 0; ev[2].tick = f2_end - 120ULL;
      ev[2].kind = 0; ev[2].val = 0x4083u;
      targets[0] = f2_end - 32ULL;
      targets[1] = f2_end - 64ULL;
      net_run_slice(&net, targets, ev, 3, NET_ORDER_LOWEST);

      /* Advance peer to frame_end while seat 0 holds grant <= finish_tick */
      targets[0] = f2_end - 32ULL;
      targets[1] = f2_end;
      net_run_slice(&net, targets, NULL, 0, NET_ORDER_LOWEST);

      check("Pre-overshoot: finish_tick < frame_end and grant <= finish_tick",
            net.cons[0].sio.transfer_active &&
            net.cons[0].sio.finish_tick == f2_end - 24ULL &&
            net.cons[0].sio.bus.grant <= net.cons[0].sio.finish_tick);

      /* Seat 0 overshoots past frame_end in one instruction */
      net_con_enter(&net, 0);
      irq_on_overshoot = link_sio_ctx_update(&net.cons[0].sio, 40);
      net_con_leave(&net, 0);

      check("finish_tick < frame_end overshoot completes same frame with IRQ",
            irq_on_overshoot &&
            !net.cons[0].sio.transfer_active &&
            (net_read_io(&net, 0, REG_SIOCNT) & 0x0080u) == 0 &&
            (net_read_io(&net, 0, REG_SIODATA8) & 0xFFu) == 0xCDu);

      net_end_frame(&net, NET_ORDER_LOWEST);
      check("finish_tick < frame_end overshoot zero breaches",
            net.breaches == 0);
   }
   net_close_all(&net);

   /* 6b. Out-of-range frontend topology (self_id >= 4) normalized cleanly */
   net_reset_bus(&net, 2, true);
   net_open_all(&net);
   net.slots[0].self_id = 5;
   net.slots[0].peers = 6;
   net.slots[0].pending_wake = RETRO_LINK_WAKE_TOPOLOGY;
   net_begin_frame(&net, NET_ORDER_LOWEST);
   check("Out-of-range self_id=5, peers=6 normalized to unlinked",
         net.cons[0].sio.known_self_id == -1 &&
         net.cons[0].sio.known_peers == 0u &&
         net.cons[0].sio.bus.self_id == -1 &&
         net.cons[0].sio.bus.peers == 0u);
   net_con_enter(&net, 0);
   link_sio_ctx_write_rcnt(&net.cons[0].sio, 0x0000u);
   link_sio_ctx_write_siocnt(&net.cons[0].sio, 0x2083u);
   net_con_leave(&net, 0);
   net_end_frame(&net, NET_ORDER_LOWEST);
   check("Out-of-range topology local start does not breach or OOB",
         net.breaches == 0);
   net_close_all(&net);

   /* 7. Singleton wrapper & unlinked/UART/JOY local fallback checks */
   memset(io_registers, 0, sizeof(io_registers));
   write_ioreg(REG_RCNT, 0x8000u);
   link_sio_init();
   check("Singleton starts unattached", !link_sio_is_attached());
   check("Singleton next_event is ~0U when unattached/idle",
         link_sio_next_event() == ~0U);
   link_sio_write_rcnt(0x0000u);
   check("Unattached UART fallback completes with 0xFF and IRQ",
         link_sio_write_siocnt(0x7080u) == CPU_ALERT_HALT);
   link_sio_update(0);
   check("Unattached UART timer scheduled", link_sio_next_event() == 512u);
   check("Unattached UART fires IRQ at completion",
         link_sio_update(512) &&
         (read_ioreg(REG_SIOCNT) & 0x0080u) == 0 &&
         (read_ioreg(REG_SIODATA8) & 0xFFu) == 0xFFu);
   link_sio_reset();
   link_sio_forget();
   link_sio_close();
}

static void state_boot_rom(void)
{
   struct retro_game_info gi;
   write_test_arm_rom();
   memset(&gi, 0, sizeof(gi));
   gi.path = LINK_TEST_ROM_PATH;

   retro_set_environment(core_env_cb);
   retro_set_video_refresh(core_video_cb);
   retro_set_audio_sample(core_audio_cb);
   retro_set_audio_sample_batch(core_audio_batch_cb);
   retro_set_input_poll(core_poll_cb);
   retro_set_input_state(core_state_cb);
   retro_init();
   if (!retro_load_game(&gi))
   {
      printf("FAIL state_boot_rom retro_load_game\n");
      exit(2);
   }
}

static void state_shutdown_rom(void)
{
   retro_unload_game();
   retro_deinit();
   remove(LINK_TEST_ROM_PATH);
}

static void state_save_console(struct net_bus *net, unsigned idx, u8 *buf)
{
   g_net = net;
   net_con_enter(net, idx);
   link_sio_set_active_ctx(&net->cons[idx].sio);
   gba_save_state(buf);
   link_sio_set_active_ctx(NULL);
   net_con_leave(net, idx);
}

static bool state_load_console(struct net_bus *net, unsigned idx, const u8 *buf)
{
   bool ok;
   g_net = net;
   net_con_enter(net, idx);
   link_sio_set_active_ctx(&net->cons[idx].sio);
   ok = gba_load_state(buf);
   link_sio_set_active_ctx(NULL);
   net_con_leave(net, idx);
   return ok;
}

static void state_snapshot_slots(const struct net_bus *net,
      struct net_slot *saved_slots)
{
   memcpy(saved_slots, net->slots, sizeof(net->slots));
}

static void state_restore_slots(struct net_bus *net,
      const struct net_slot *saved_slots)
{
   unsigned i;
   for (i = 0; i < net->num_consoles; i++)
   {
      bool cur_attached = net->slots[i].attached;
      net->slots[i]          = saved_slots[i];
      net->slots[i].attached = cur_attached;
      net->slots[i].sent_count = 0;
   }
   net->wire_count = 0;
}

static void test_sio_state_mid_exchange_roundtrip(void)
{
   static struct net_bus net;
   static struct net_bus ref_trace;
   static struct net_slot saved_slots[NET_MAX_CONSOLES];
   static u8 st0[GBA_STATE_MEM_SIZE];
   static u8 st1[GBA_STATE_MEM_SIZE];
   static u8 st_mid[GBA_STATE_MEM_SIZE];
   struct net_event ev[8];
   u16 ref_multi[2][4];
   unsigned i;
   u32 docsize;
   const u8 *zpad;
   uint64_t f2_end = 2ULL * LINK_GBA_FRAME_SPAN;

   net_reset_bus(&net, 2, true);
   net_open_all(&net);

   /* Frame 1: enter 2P Multi 115200 bps */
   memset(ev, 0, sizeof(ev));
   ev[0].console = 0; ev[0].tick = 100; ev[0].kind = 1; ev[0].val = 0x0000u;
   ev[1].console = 0; ev[1].tick = 100; ev[1].kind = 0; ev[1].val = 0x6003u;
   ev[2].console = 1; ev[2].tick = 100; ev[2].kind = 1; ev[2].val = 0x0000u;
   ev[3].console = 1; ev[3].tick = 100; ev[3].kind = 0; ev[3].val = 0x6003u;
   net_run_frame(&net, ev, 4, NET_ORDER_LOWEST);

   /* Frame 2: start transfer near frame_end with a small overshoot so
    * transfer_active == true AND queued/held messages exist at frame edge. */
   net_begin_frame(&net, NET_ORDER_LOWEST);
   {
      uint64_t targets[2];
      targets[0] = f2_end - 200ULL;
      targets[1] = f2_end - 200ULL;
      net_run_slice(&net, targets, NULL, 0, NET_ORDER_LOWEST);

      /* Console 0 overshoots 220 cycles past frame_end (to f2_end + 20)
       * while writing SIOMLT_SEND and starting Multi transfer. */
      net_con_enter(&net, 0);
      link_sio_ctx_update(&net.cons[0].sio, 220);
      write_ioreg(REG_SIOMLT_SEND, 0xAAAAu);
      link_sio_ctx_write_siocnt(&net.cons[0].sio, 0x6083u);
      link_sio_ctx_update(&net.cons[0].sio, 0);
      net_con_leave(&net, 0);

      net_con_enter(&net, 1);
      write_ioreg(REG_SIOMLT_SEND, 0xBBBBu);
      net_con_leave(&net, 1);
   }
   net_end_frame(&net, NET_ORDER_LOWEST);

   check("Mid-exchange save edge: transfer_active, SC=0, and held messages exist",
         net.cons[0].sio.transfer_active &&
         (net_read_io(&net, 0, REG_RCNT) & 0x0001u) == 0u &&
         net.cons[0].sio.bus.held_count == 2u);

   /* Also verify bus.queue[] non-empty round-trip directly */
   {
      static struct link_sio_ctx backup;
      backup = net.cons[0].sio;
      net.cons[0].sio.bus.queue_count = 1u;
      net.cons[0].sio.bus.queue[0].tick = f2_end + 500ULL;
      net.cons[0].sio.bus.queue[0].from = 1u;
      net.cons[0].sio.bus.queue[0].len  = 12u;
      memset(net.cons[0].sio.bus.queue[0].msg, 0x5Au, 12u);
      state_save_console(&net, 0, st_mid);
      net.cons[0].sio.bus.queue_count = 0u;
      memset(net.cons[0].sio.bus.queue, 0, sizeof(net.cons[0].sio.bus.queue));
      check("Queue round-trip loads cleanly",
            state_load_console(&net, 0, st_mid) &&
            net.cons[0].sio.bus.queue_count == 1u &&
            net.cons[0].sio.bus.queue[0].tick == f2_end + 500ULL &&
            net.cons[0].sio.bus.queue[0].from == 1u &&
            net.cons[0].sio.bus.queue[0].len == 12u &&
            net.cons[0].sio.bus.queue[0].msg[0] == 0x5Au);
      net.cons[0].sio = backup;
   }

   /* Save both consoles' full 416 KiB savestate buffers */
   state_save_console(&net, 0, st0);
   state_save_console(&net, 1, st1);
   state_snapshot_slots(&net, saved_slots);

   docsize = bson_read_u32(st0);
   zpad    = bson_find_key(st0, "zpadding");
   check("Savestate docsize == GBA_STATE_MEM_SIZE",
         docsize == GBA_STATE_MEM_SIZE);
   check("Savestate zpadding > 0 and link-sio present",
         bson_contains_key(st0, "zpadding", BSON_TYPE_BIN) &&
         zpad != NULL && bson_read_u32(zpad) > 0 &&
         bson_contains_key(st0, "link-sio", BSON_TYPE_BIN));

   /* Advance 3 frames (starting a second transfer in Frame 4) */
   net.wire_count = 0;
   net.slots[0].sent_count = 0;
   net.slots[1].sent_count = 0;
   net_run_frame(&net, NULL, 0, NET_ORDER_LOWEST);
   memset(ev, 0, sizeof(ev));
   ev[0].console = 0; ev[0].tick = 3ULL * LINK_GBA_FRAME_SPAN + 1000ULL;
   ev[0].kind = 2; ev[0].reg_idx = REG_SIOMLT_SEND; ev[0].val = 0x1357u;
   ev[1].console = 1; ev[1].tick = 3ULL * LINK_GBA_FRAME_SPAN + 1000ULL;
   ev[1].kind = 2; ev[1].reg_idx = REG_SIOMLT_SEND; ev[1].val = 0x2468u;
   ev[2].console = 0; ev[2].tick = 3ULL * LINK_GBA_FRAME_SPAN + 1000ULL;
   ev[2].kind = 0; ev[2].val = 0x6083u;
   net_run_frame(&net, ev, 3, NET_ORDER_LOWEST);
   net_run_frame(&net, NULL, 0, NET_ORDER_LOWEST);

   for (i = 0; i < 4; i++)
   {
      ref_multi[0][i] = net_read_io(&net, 0, REG_SIOMULTI0 + i);
      ref_multi[1][i] = net_read_io(&net, 1, REG_SIOMULTI0 + i);
   }
   ref_trace = net;
   check("Original 3-frame run completed second transfer",
         ref_multi[0][0] == 0x1357u && ref_multi[0][1] == 0x2468u &&
         ref_multi[1][0] == 0x1357u && ref_multi[1][1] == 0x2468u &&
         net.breaches == 0);

   /* Restore both states via gba_load_state() and re-run 3 frames */
   state_restore_slots(&net, saved_slots);
   check("Load saved state console 0 and 1 succeeds",
         state_load_console(&net, 0, st0) &&
         state_load_console(&net, 1, st1));

   net_run_frame(&net, NULL, 0, NET_ORDER_LOWEST);
   memset(ev, 0, sizeof(ev));
   ev[0].console = 0; ev[0].tick = 3ULL * LINK_GBA_FRAME_SPAN + 1000ULL;
   ev[0].kind = 2; ev[0].reg_idx = REG_SIOMLT_SEND; ev[0].val = 0x1357u;
   ev[1].console = 1; ev[1].tick = 3ULL * LINK_GBA_FRAME_SPAN + 1000ULL;
   ev[1].kind = 2; ev[1].reg_idx = REG_SIOMLT_SEND; ev[1].val = 0x2468u;
   ev[2].console = 0; ev[2].tick = 3ULL * LINK_GBA_FRAME_SPAN + 1000ULL;
   ev[2].kind = 0; ev[2].val = 0x6083u;
   net_run_frame(&net, ev, 3, NET_ORDER_LOWEST);
   net_run_frame(&net, NULL, 0, NET_ORDER_LOWEST);

   {
      bool regs_match = true;
      for (i = 0; i < 4; i++)
      {
         if (net_read_io(&net, 0, REG_SIOMULTI0 + i) != ref_multi[0][i] ||
             net_read_io(&net, 1, REG_SIOMULTI0 + i) != ref_multi[1][i])
            regs_match = false;
      }
      check("Re-run 3 frames matches REG_SIOMULTI0..3 identically", regs_match);
      check("Re-run 3 frames matches wire trace identically",
            wire_logs_equal(&net, &ref_trace) != 0);
      check("Mid-exchange roundtrip zero breaches", net.breaches == 0);
   }

   net_close_all(&net);
}

static void test_sio_state_release_recovery(void)
{
   static struct net_bus net;
   static struct net_slot saved_slots[NET_MAX_CONSOLES];
   static u8 st0[GBA_STATE_MEM_SIZE];
   static u8 st1[GBA_STATE_MEM_SIZE];
   struct net_event ev[8];

   net_reset_bus(&net, 2, true);
   net_open_all(&net);

   /* Frame 1: link up in Multi mode */
   memset(ev, 0, sizeof(ev));
   ev[0].console = 0; ev[0].tick = 100; ev[0].kind = 1; ev[0].val = 0x0000u;
   ev[1].console = 0; ev[1].tick = 100; ev[1].kind = 0; ev[1].val = 0x6003u;
   ev[2].console = 1; ev[2].tick = 100; ev[2].kind = 1; ev[2].val = 0x0000u;
   ev[3].console = 1; ev[3].tick = 100; ev[3].kind = 0; ev[3].val = 0x6003u;
   net_run_frame(&net, ev, 4, NET_ORDER_LOWEST);

   state_save_console(&net, 0, st0);
   state_save_console(&net, 1, st1);
   state_snapshot_slots(&net, saved_slots);

   /* Trigger WAKE_DETACHED on Frame 2 */
   net.slots[0].detached = true;
   net.slots[1].detached = true;
   net_run_frame(&net, NULL, 0, NET_ORDER_LOWEST);
   check("Release clears link topology before state load",
         net.cons[0].sio.known_peers == 0 &&
         net.cons[0].sio.known_self_id == -1 &&
         (net_read_io(&net, 0, REG_SIOCNT) & 0x0004u) != 0);

   /* Restore saved linked state and verify linking resumes cleanly */
   state_restore_slots(&net, saved_slots);
   check("Load saved state after WAKE_DETACHED succeeds",
         state_load_console(&net, 0, st0) &&
         state_load_console(&net, 1, st1) &&
         net.cons[0].sio.known_peers == 2u &&
         net.cons[0].sio.known_self_id == 0);

   memset(ev, 0, sizeof(ev));
   ev[0].console = 0; ev[0].tick = LINK_GBA_FRAME_SPAN + 1000ULL;
   ev[0].kind = 2; ev[0].reg_idx = REG_SIOMLT_SEND; ev[0].val = 0x1234u;
   ev[1].console = 1; ev[1].tick = LINK_GBA_FRAME_SPAN + 1000ULL;
   ev[1].kind = 2; ev[1].reg_idx = REG_SIOMLT_SEND; ev[1].val = 0x5678u;
   ev[2].console = 0; ev[2].tick = LINK_GBA_FRAME_SPAN + 1000ULL;
   ev[2].kind = 0; ev[2].val = 0x6083u;
   net_run_frame(&net, ev, 3, NET_ORDER_LOWEST);

   check("Linking resumes cleanly after WAKE_DETACHED + load",
         net_read_io(&net, 0, REG_SIOMULTI0) == 0x1234u &&
         net_read_io(&net, 0, REG_SIOMULTI1) == 0x5678u &&
         net_read_io(&net, 1, REG_SIOMULTI0) == 0x1234u &&
         net_read_io(&net, 1, REG_SIOMULTI1) == 0x5678u);
   check("Release recovery zero breaches", net.breaches == 0);

   net_close_all(&net);
}

static void test_sio_state_legacy_no_link_key(void)
{
   static struct net_bus net;
   static u8 legacy_buf[GBA_STATE_MEM_SIZE];
   struct net_event ev[8];
   retro_link_port_t *saved_handle;
   uint64_t f2_start = LINK_GBA_FRAME_SPAN;
   uint64_t targets[2];
   bool loaded;
   bool attached_after;

   /* Save a legacy state with no "link-sio" key (link_sio unattached) */
   link_sio_init();
   gba_save_state(legacy_buf);
   check("Legacy state has no link-sio key",
         bson_find_key(legacy_buf, "link-sio") == NULL);

   /* Attach link_sio and advance into mid-transfer */
   net_reset_bus(&net, 2, true);
   net_open_all(&net);
   memset(ev, 0, sizeof(ev));
   ev[0].console = 0; ev[0].tick = 100; ev[0].kind = 1; ev[0].val = 0x0000u;
   ev[1].console = 0; ev[1].tick = 100; ev[1].kind = 0; ev[1].val = 0x6003u;
   ev[2].console = 1; ev[2].tick = 100; ev[2].kind = 1; ev[2].val = 0x0000u;
   ev[3].console = 1; ev[3].tick = 100; ev[3].kind = 0; ev[3].val = 0x6003u;
   net_run_frame(&net, ev, 4, NET_ORDER_LOWEST);

   net_begin_frame(&net, NET_ORDER_LOWEST);
   memset(ev, 0, sizeof(ev));
   ev[0].console = 0; ev[0].tick = f2_start + 500ULL;
   ev[0].kind = 2; ev[0].reg_idx = REG_SIOMLT_SEND; ev[0].val = 0x1111u;
   ev[1].console = 0; ev[1].tick = f2_start + 500ULL;
   ev[1].kind = 0; ev[1].val = 0x6083u;
   targets[0] = f2_start + 2000ULL;
   targets[1] = f2_start + 2000ULL;
   net_run_slice(&net, targets, ev, 2, NET_ORDER_LOWEST);

   /* Populate a queued message as well to confirm queue_count resets to 0 */
   net.cons[0].sio.bus.queue_count = 1u;
   net.cons[0].sio.bus.queue[0].tick = f2_start + 3000ULL;
   saved_handle = net.cons[0].sio.bus.handle;

   check("Console 0 mid-transfer before legacy load",
         net.cons[0].sio.transfer_active &&
         net.cons[0].sio.bus.queue_count == 1u &&
         net.cons[0].sio.bus.frame_edge_known);

   g_net = &net;
   net_con_enter(&net, 0);
   link_sio_set_active_ctx(&net.cons[0].sio);
   loaded = gba_load_state(legacy_buf);
   attached_after = link_sio_is_attached();
   link_sio_set_active_ctx(NULL);
   net_con_leave(&net, 0);

   check("Legacy state loads cleanly", loaded);
   check("Legacy load keeps link_sio_is_attached() true and handle intact",
         attached_after && net.slots[0].attached &&
         net.cons[0].sio.bus.handle == saved_handle);
   check("Legacy load resets transfer_active, queue_count, frame_edge_known",
         !net.cons[0].sio.transfer_active &&
         net.cons[0].sio.bus.queue_count == 0u &&
         !net.cons[0].sio.bus.frame_edge_known);
   check("Legacy load zero breaches", net.breaches == 0);

   net_close_all(&net);
}

static void test_sio_state_crafted_rejected(void)
{
   static struct net_bus net;
   static u8 base_buf[GBA_STATE_MEM_SIZE];
   static u8 bad_buf[GBA_STATE_MEM_SIZE];
   const u8 *bin_field;
   size_t off;
   uint64_t saved_now;
   uint16_t saved_multi0;
   bool saved_transfer;

   net_reset_bus(&net, 2, true);
   net_open_all(&net);

   net.cons[0].sio.bus.now            = 12345ULL;
   net.cons[0].sio.bus.queue_count    = 1u;
   net.cons[0].sio.bus.queue[0].tick  = 13000ULL;
   net.cons[0].sio.bus.queue[0].from  = 1u;
   net.cons[0].sio.bus.queue[0].len   = 12u;
   net.cons[0].sio.transfer_active    = true;
   net.cons[0].sio.multi_data[0]      = 0xCAFEu;
   state_save_console(&net, 0, base_buf);

   /* Mutate live state to a distinct sentinel so we verify no mutation occurs */
   net.cons[0].sio.bus.now         = 99999ULL;
   net.cons[0].sio.multi_data[0]   = 0xBEEFu;
   net.cons[0].sio.transfer_active = false;
   saved_now      = net.cons[0].sio.bus.now;
   saved_multi0   = net.cons[0].sio.multi_data[0];
   saved_transfer = net.cons[0].sio.transfer_active;

   bin_field = bson_find_key(base_buf, "link-sio");
   check("Base savestate contains link-sio", bin_field != NULL);
   if (!bin_field)
   {
      net_close_all(&net);
      return;
   }
   off = (size_t)(bin_field - base_buf);

   /* 1. Corrupt version byte (payload[0]) */
   memcpy(bad_buf, base_buf, sizeof(bad_buf));
   bad_buf[off + 5] = 99u;
   check("Crafted version=99 rejected without mutating live state",
         !state_load_console(&net, 0, bad_buf) &&
         net.cons[0].sio.bus.now == saved_now &&
         net.cons[0].sio.multi_data[0] == saved_multi0 &&
         net.cons[0].sio.transfer_active == saved_transfer);

   /* 2. queue_count = 999 (payload offset 42..43, LE u16) */
   memcpy(bad_buf, base_buf, sizeof(bad_buf));
   bad_buf[off + 5 + 42] = (u8)(999u & 0xFFu);
   bad_buf[off + 5 + 43] = (u8)((999u >> 8) & 0xFFu);
   check("Crafted queue_count=999 rejected without mutating live state",
         !state_load_console(&net, 0, bad_buf) &&
         net.cons[0].sio.bus.now == saved_now &&
         net.cons[0].sio.multi_data[0] == saved_multi0);

   /* 3. Truncate binary length */
   memcpy(bad_buf, base_buf, sizeof(bad_buf));
   {
      u32 orig_len = bson_read_u32(&bad_buf[off]);
      u8 *lp = &bad_buf[off];
      bson_write_u32(lp, orig_len - 4u);
   }
   check("Crafted truncated binary length rejected without mutating live state",
         !state_load_console(&net, 0, bad_buf) &&
         net.cons[0].sio.bus.now == saved_now &&
         net.cons[0].sio.multi_data[0] == saved_multi0);

   /* 4. Wrong BSON type (change 0x05 before "link-sio\0" to BSON_TYPE_INT32) */
   memcpy(bad_buf, base_buf, sizeof(bad_buf));
   bad_buf[off - 9 - 1] = BSON_TYPE_INT32;
   check("Crafted wrong BSON type rejected without mutating live state",
         !state_load_console(&net, 0, bad_buf) &&
         net.cons[0].sio.bus.now == saved_now);

   /* 5. held_count = 999 (payload offset 44..45, LE u16) */
   memcpy(bad_buf, base_buf, sizeof(bad_buf));
   bad_buf[off + 5 + 44] = (u8)(999u & 0xFFu);
   bad_buf[off + 5 + 45] = (u8)((999u >> 8) & 0xFFu);
   check("Crafted held_count=999 rejected without mutating live state",
         !state_load_console(&net, 0, bad_buf) &&
         net.cons[0].sio.bus.now == saved_now);

   /* 6. Queue entry len > LINK_BUS_MAX_MSG (header=172, entry offset 12..13) */
   memcpy(bad_buf, base_buf, sizeof(bad_buf));
   bad_buf[off + 5 + 172 + 12] = 99u;
   bad_buf[off + 5 + 172 + 13] = 0u;
   check("Crafted entry len > LINK_BUS_MAX_MSG rejected",
         !state_load_console(&net, 0, bad_buf) &&
         net.cons[0].sio.bus.now == saved_now);

   /* 7. Oversized BSON binary length past doclen */
   memcpy(bad_buf, base_buf, sizeof(bad_buf));
   {
      u8 *lp = &bad_buf[off];
      bson_write_u32(lp, 0x7FFFFFFFu);
   }
   check("Crafted oversized BSON binary length rejected",
         !state_load_console(&net, 0, bad_buf) &&
         net.cons[0].sio.bus.now == saved_now);

   /* 8. Crafted self_id >= peers rejected */
   memcpy(bad_buf, base_buf, sizeof(bad_buf));
   bad_buf[off + 5 + 33] = 2u; /* bus_self_id = 2 */
   bad_buf[off + 5 + 37] = 1u; /* bus_peers = 1 */
   check("Crafted bus_self_id >= bus_peers rejected",
         !state_load_console(&net, 0, bad_buf) &&
         net.cons[0].sio.bus.now == saved_now);

   memcpy(bad_buf, base_buf, sizeof(bad_buf));
   bad_buf[off + 5 + 130] = 2u; /* known_self_id = 2 */
   bad_buf[off + 5 + 134] = 1u; /* known_peers = 1 */
   check("Crafted known_self_id >= known_peers rejected",
         !state_load_console(&net, 0, bad_buf) &&
         net.cons[0].sio.bus.now == saved_now);

   /* 8b. Crafted sync_grain == 0 or > LINK_GBA_FRAME_SPAN rejected (offset 46..53) */
   memcpy(bad_buf, base_buf, sizeof(bad_buf));
   memset(&bad_buf[off + 5 + 46], 0, 8u);
   check("Crafted sync_grain=0 rejected",
         !state_load_console(&net, 0, bad_buf) &&
         net.cons[0].sio.bus.now == saved_now);

   memcpy(bad_buf, base_buf, sizeof(bad_buf));
   {
      uint8_t *wp = &bad_buf[off + 5 + 46];
      link_put64(&wp, LINK_GBA_FRAME_SPAN + 1ULL);
   }
   check("Crafted sync_grain > LINK_GBA_FRAME_SPAN rejected",
         !state_load_console(&net, 0, bad_buf) &&
         net.cons[0].sio.bus.now == saved_now);

   /* 8c. Truncated INT32 element at end of BSON doc rejected by bson_lookup_key */
   {
      u8 trunc_doc[11] = {
         11u, 0u, 0u, 0u,          /* doclen = 11 */
         BSON_TYPE_INT32,          /* type = INT32 */
         'x', 0u,            /* key = "x" (2 bytes) */
         0x11u, 0x22u, 0x33u,      /* only 3 bytes of value + NUL -> truncated */
         0u
      };
      u32 v = 0xDEADBEEFu;
      check("bson_contains_key rejects truncated matched INT32 element",
            !bson_contains_key(trunc_doc, "x", BSON_TYPE_INT32));
      check("bson_read_int32 rejects truncated matched INT32 element",
            !bson_read_int32(trunc_doc, "x", &v) && v == 0xDEADBEEFu);
   }

   /* 9. Crafted audio-acc (>= 1.0f) and ring-buf (non-multiple of 4) rejected */
   {
      const u8 *snd = bson_find_key(base_buf, "sound");
      const u8 *acc = snd ? bson_find_key(snd, "audio-acc") : NULL;
      if (acc)
      {
         size_t aoff = (size_t)(acc - base_buf);
         u8 *lp;
         memcpy(bad_buf, base_buf, sizeof(bad_buf));
         lp = &bad_buf[aoff];
         bson_write_u32(lp, 0x3FC00000u); /* 1.5f >= 1.0f */
         check("Crafted audio-acc >= 1.0 rejected",
               !state_load_console(&net, 0, bad_buf));
      }
      {
         const u8 *rb = snd ? bson_find_key(snd, "ring-buf") : NULL;
         if (rb)
         {
            size_t roff = (size_t)(rb - base_buf);
            u8 *lp;
            memcpy(bad_buf, base_buf, sizeof(bad_buf));
            lp = &bad_buf[roff];
            bson_write_u32(lp, 3u); /* not multiple of 4 */
            check("Crafted ring-buf misaligned length rejected",
                  !state_load_console(&net, 0, bad_buf));
         }
      }
   }

   net_close_all(&net);
}

static void test_sio_state_non_cable_preserves_ioregs(void)
{
   static u8 st_buf[GBA_STATE_MEM_SIZE];
   int prev_serial_mode = serial_mode;
   bool loaded;

   serial_mode = SERIAL_MODE_SERIAL_POKE;
   link_sio_init();
   write_ioreg(REG_RCNT, 0x0000u);
   write_ioreg(REG_SIOCNT, 0x5087u);
   gba_save_state(st_buf);
   check("Non-cable savestate omits link-sio key",
         bson_find_key(st_buf, "link-sio") == NULL);

   write_ioreg(REG_RCNT, 0x8000u);
   write_ioreg(REG_SIOCNT, 0x0000u);
   loaded = gba_load_state(st_buf);
   check("Non-cable savestate load preserves REG_RCNT and REG_SIOCNT",
         loaded &&
         read_ioreg(REG_RCNT) == 0x0000u &&
         read_ioreg(REG_SIOCNT) == 0x5087u);

   serial_mode = prev_serial_mode;
}

static void test_sio_state(void)
{
   state_boot_rom();
   test_sio_state_mid_exchange_roundtrip();
   test_sio_state_release_recovery();
   test_sio_state_legacy_no_link_key();
   test_sio_state_non_cable_preserves_ioregs();
   test_sio_state_crafted_rejected();
   state_shutdown_rom();
}

/* =========================================================================
 * Core lifecycle integration tests (gpsp_serial, env 109, retro_run/reset)
 * ========================================================================= */

struct lifecycle_env_state
{
   const char *serial_option;
   bool in_retro_init;
   bool saw_cable_option;
   bool saw_cable_desc;
   unsigned env109_calls;
   unsigned env109_calls_in_init;
   bool env109_port_list_valid;
   unsigned env109_port_num;
   char env109_protocol_id[32];
   uint64_t env109_clock_rate;
   unsigned env109_max_ports;
   unsigned env109_port_flags;
   unsigned env109_iface_flags;
   const struct retro_netpacket_callback *netpacket_cb;
};

static struct lifecycle_env_state g_lc;

static void lifecycle_reset_env(const char *serial_opt, bool allow_link)
{
   mock_reset(allow_link);
   memset(&g_lc, 0, sizeof(g_lc));
   g_lc.serial_option = serial_opt;
}

static bool RETRO_CALLCONV lifecycle_env_cb(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
         if (data)
            *(unsigned *)data = 1u;
         return true;
      case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL:
      {
         const struct retro_core_options_intl *intl =
            (const struct retro_core_options_intl *)data;
         const struct retro_core_option_definition *defs =
            intl ? intl->us : NULL;
         unsigned i;
         for (i = 0; defs && defs[i].key; i++)
         {
            if (!strcmp(defs[i].key, "gpsp_serial"))
            {
               unsigned j;
               for (j = 0; defs[i].values[j].value; j++)
               {
                  if (!strcmp(defs[i].values[j].value, "cable"))
                  {
                     g_lc.saw_cable_option = true;
                     if (defs[i].values[j].label &&
                         !strcmp(defs[i].values[j].label,
                               "Link Cable (Local / Link Bus)"))
                        g_lc.saw_cable_desc = true;
                  }
               }
            }
         }
         return true;
      }
      case RETRO_ENVIRONMENT_SET_NETPACKET_INTERFACE:
         g_lc.netpacket_cb = (const struct retro_netpacket_callback *)data;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *v = (struct retro_variable *)data;
         v->value = NULL;
         if (!strcmp(v->key, "gpsp_bios"))
            v->value = "builtin";
         else if (!strcmp(v->key, "gpsp_drc"))
            v->value = "disabled";
         else if (!strcmp(v->key, "gpsp_rtc"))
            v->value = "disabled";
         else if (!strcmp(v->key, "gpsp_serial"))
            v->value = g_lc.serial_option;
         return v->value != NULL;
      }
      case RETRO_ENVIRONMENT_GET_LINK_INTERFACE:
      {
         const struct retro_link_interface *iface =
            (const struct retro_link_interface *)data;
         g_lc.env109_calls++;
         if (g_lc.in_retro_init)
            g_lc.env109_calls_in_init++;
         if (iface)
         {
            g_lc.env109_iface_flags = iface->flags;
            if (iface->ports && iface->ports[0] && !iface->ports[1])
            {
               g_lc.env109_port_list_valid = true;
               g_lc.env109_port_num        = iface->ports[0]->port;
               snprintf(g_lc.env109_protocol_id,
                     sizeof(g_lc.env109_protocol_id), "%s",
                     iface->ports[0]->protocol_id ?
                     iface->ports[0]->protocol_id : "");
               g_lc.env109_clock_rate = iface->ports[0]->clock_rate;
               g_lc.env109_max_ports  = iface->ports[0]->max_ports;
               g_lc.env109_port_flags = iface->ports[0]->flags;
            }
         }
         return mock_env_cb(cmd, data);
      }
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback *)data)->log = core_log_cb;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = ".";
         return true;
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         return true;
      default:
         break;
   }
   return false;
}

static void lifecycle_write_rom(const char *title12, const char *code4,
      bool emit_sio_multi)
{
   static unsigned char rom[0x10000];
   unsigned i;
   unsigned char c = 0;
   FILE *f;

   memset(rom, 0, sizeof(rom));
   /* 0x08000000: b 0x080000E0 */
   put_le32(rom + 0x00, 0xEA000036u);
   memcpy(rom + 0xA0, title12, 12);
   memcpy(rom + 0xAC, code4, 4);
   rom[0xB2] = 0x96;
   for (i = 0xA0; i < 0xBD; i++)
      c -= rom[i];
   rom[0xBD] = (unsigned char)(c - 0x19);

   if (emit_sio_multi)
   {
      /* Set REG_RCNT = 0x0000, REG_SIOMLT_SEND = 0x1357, REG_SIOCNT = 0x6083 */
      put_le32(rom + 0xE0, 0xE3A00301u); /* mov r0, #0x04000000 */
      put_le32(rom + 0xE4, 0xE2800F4Au); /* add r0, r0, #0x128 */
      put_le32(rom + 0xE8, 0xE3A01000u); /* mov r1, #0 */
      put_le32(rom + 0xEC, 0xE1C010BCu); /* strh r1, [r0, #0x0C] */
      put_le32(rom + 0xF0, 0xE3A02C13u); /* mov r2, #0x1300 */
      put_le32(rom + 0xF4, 0xE3822057u); /* orr r2, r2, #0x57 */
      put_le32(rom + 0xF8, 0xE1C020B2u); /* strh r2, [r0, #2] */
      put_le32(rom + 0xFC, 0xE3A01C60u); /* mov r1, #0x6000 */
      put_le32(rom + 0x100, 0xE3811083u); /* orr r1, r1, #0x83 */
      put_le32(rom + 0x104, 0xE1C010B0u); /* strh r1, [r0] */
      put_le32(rom + 0x108, 0xEAFFFFFEu); /* b . */
   }
   else
   {
      put_le32(rom + 0xE0, 0xEAFFFFFEu); /* b . */
   }

   f = fopen(LINK_TEST_ROM_PATH, "wb");
   if (!f || fwrite(rom, 1, sizeof(rom), f) != sizeof(rom))
      exit(2);
   fclose(f);
}

static bool lifecycle_boot(const char *title12, const char *code4,
      bool emit_sio_multi)
{
   struct retro_game_info gi;
   bool ok;

   lifecycle_write_rom(title12, code4, emit_sio_multi);
   memset(&gi, 0, sizeof(gi));
   gi.path = LINK_TEST_ROM_PATH;

   retro_set_environment(lifecycle_env_cb);
   retro_set_video_refresh(core_video_cb);
   retro_set_audio_sample(core_audio_cb);
   retro_set_audio_sample_batch(core_audio_batch_cb);
   retro_set_input_poll(core_poll_cb);
   retro_set_input_state(core_state_cb);

   g_lc.in_retro_init = true;
   retro_init();
   g_lc.in_retro_init = false;

   ok = retro_load_game(&gi);
   return ok;
}

static void lifecycle_run_frames(int n)
{
   int i;
   for (i = 0; i < n; i++)
   {
      mock_begin_frame();
      retro_run();
      mock_end_frame();
   }
}

static void lifecycle_shutdown(void)
{
   retro_unload_game();
   retro_deinit();
   remove(LINK_TEST_ROM_PATH);
}

static unsigned mock_count_sent_kind(uint8_t kind)
{
   unsigned i;
   unsigned n = 0;
   for (i = 0; i < g_mock.sent_count; i++)
   {
      if (g_mock.sent[i].len == 12 && g_mock.sent[i].data[0] == kind)
         n++;
   }
   return n;
}

static void test_option_auto_rfu_uses_env109(void)
{
   unsigned f;
   bool spans_ok = true;
   unsigned f0_idx;
   unsigned f1_idx;

   lifecycle_reset_env("auto", true);
   g_mock.self_id      = 0;
   g_mock.peers        = 2;
   g_mock.pending_wake = RETRO_LINK_WAKE_TOPOLOGY;

   check("auto RFU (Emerald BPEE) boots cleanly",
         lifecycle_boot("POKEMON EMER", "BPEE", false));
   check("gpsp_serial core option includes cable / Link Cable (Local / Link Bus)",
         g_lc.saw_cable_option && g_lc.saw_cable_desc);
   check("env 109 never called during retro_init",
         g_lc.env109_calls_in_init == 0);
   check("auto RFU (Emerald BPEE) calls env 109 once in retro_load_game",
         g_lc.env109_calls == 1);
   check("auto RFU env 109 port list matches gba-rfu 16777216 Hz max_ports=32 SHARED_MEDIUM",
         g_lc.env109_port_list_valid &&
         g_lc.env109_port_num == 0u &&
         strcmp(g_lc.env109_protocol_id, "gba-rfu") == 0 &&
         g_lc.env109_clock_rate == 16777216ULL &&
         g_lc.env109_max_ports == 32u &&
         g_lc.env109_port_flags == RETRO_LINK_PORT_SHARED_MEDIUM &&
         g_lc.env109_iface_flags == 0u);
   check("auto RFU resolves SERIAL_MODE_RFU and attaches RFU link",
         serial_mode == SERIAL_MODE_RFU &&
         rfu_link_is_attached() &&
         !link_sio_is_attached() &&
         g_mock.attached);
   check("netpacket_connected rejects attached gba-rfu without underflow",
         g_lc.netpacket_cb && g_lc.netpacket_cb->connected &&
         !g_lc.netpacket_cb->connected(1u));

   lifecycle_run_frames(5);
   if (g_mock.frame_record_count != 5)
      spans_ok = false;
   for (f = 0; f < g_mock.frame_record_count; f++)
   {
      if (g_mock.frame_records[f].start_local != (uint64_t)f * LINK_GBA_FRAME_SPAN ||
          g_mock.frame_records[f].end_local != (uint64_t)(f + 1) * LINK_GBA_FRAME_SPAN ||
          g_mock.frame_records[f].end_request != (uint64_t)(f + 1) * LINK_GBA_FRAME_SPAN)
         spans_ok = false;
   }
   check("auto RFU 5 frames publish exact 280896-cycle frame-start/end",
         spans_ok);
   check("auto RFU 5 frames zero bus breaches", g_mock.breaches == 0);

   /* Verify serial_next_event() and write_siocnt() CPU_ALERT_HALT wiring */
   {
      uint8_t bcst[40];
      u32 nev_rfu;
      u32 nev_serial;
      cpu_alert_type alert;

      memset(bcst, 0, sizeof(bcst));
      bcst[0] = 0x52u; bcst[1] = 0x46u; bcst[2] = 0x55u; bcst[3] = 0x32u; /* RFU2 */
      /* ptype = 0 (NET_RFU_BROADCAST) at bytes 4..7 */
      bcst[8] = 0x42u; bcst[9] = 0x42u;   /* src_devid = 0x4242 */
      bcst[14] = 0x42u; bcst[15] = 0x42u; /* h = 0x4242 */

      /* Enqueue peer broadcast before frame_start so advance receives it */
      mock_enqueue_msg(5ULL * LINK_GBA_FRAME_SPAN + 100ULL, 1u,
            bcst, sizeof(bcst));
      mock_begin_frame();
      rfu_link_frame_start();
      nev_rfu = rfu_next_event();
      nev_serial = serial_next_event();
      check("serial_next_event() mirrors rfu_next_event() when RFU attached",
            nev_rfu != ~0U && nev_serial == nev_rfu);

      /* Advance past broadcast landing_tick so peer appears in rfu_peer_bcst */
      rfu_update(200u);

      /* netpacket_stop/disconnected while gba-rfu is attached must not clear RFU2 state */
      if (g_lc.netpacket_cb && g_lc.netpacket_cb->stop)
         g_lc.netpacket_cb->stop();
      if (g_lc.netpacket_cb && g_lc.netpacket_cb->disconnected)
         g_lc.netpacket_cb->disconnected(0u);

      /* Bring RFU out of reset and queue CONNECT (0x1F) via write_siocnt */
      write_ioreg(REG_RCNT, 0x0000u);
      write_ioreg(REG_SIOCNT, 0x5003u);
      rfu_transfer(0xB0BB494Eu);
      rfu_transfer(0xB0BB8001u);
      rfu_transfer(0x9966011Fu);
      write_ioreg(REG_SIODATA32_L, 0x4242u);
      write_ioreg(REG_SIODATA32_H, 0x0000u);
      alert = __real_write_siocnt(0x5083u);
      check("write_siocnt() returns CPU_ALERT_HALT when RFU queues RFU2 packet",
            alert == CPU_ALERT_HALT);
      check("serial_next_event() is 0 while RFU2 pending_tx waits to flush",
            serial_next_event() == 0u);
      rfu_update(0u);
      check("serial_next_event() stays bounded when both serial_irq and RFU event pending",
            serial_next_event() <= rfu_next_event() &&
            serial_next_event() > 0u);

      rfu_update((unsigned)(LINK_GBA_FRAME_SPAN - 200ULL));
      rfu_link_frame_end();
      mock_end_frame();
   }

   /* retro_reset keeps RFU port attached and re-joins cleanly on next retro_run */
   retro_reset();
   g_mock.has_prev_frame_end = false;
   check("retro_reset keeps RFU port attached without detach/re-attach",
         rfu_link_is_attached() && g_mock.attached &&
         g_mock.attach_calls == 1 && g_mock.detach_calls == 0);

   f0_idx = g_mock.frame_record_count;
   lifecycle_run_frames(2);
   f1_idx = f0_idx + 1;
   check("post-reset RFU frames run cleanly with 280896 spans and zero breaches",
         g_mock.frame_record_count == f0_idx + 2 &&
         g_mock.frame_records[f0_idx].end_local -
            g_mock.frame_records[f0_idx].start_local == LINK_GBA_FRAME_SPAN &&
         g_mock.frame_records[f1_idx].start_local ==
            g_mock.frame_records[f0_idx].end_local &&
         g_mock.frame_records[f1_idx].end_local -
            g_mock.frame_records[f1_idx].start_local == LINK_GBA_FRAME_SPAN &&
         g_mock.frame_records[f1_idx].end_request ==
            g_mock.frame_records[f1_idx].end_local &&
         g_mock.breaches == 0);

   /* retro_unload_game detaches RFU port; retro_deinit does not double-detach */
   retro_unload_game();
   check("retro_unload_game detaches RFU port cleanly",
         !rfu_link_is_attached() && !g_mock.attached &&
         g_mock.detach_calls == 1 && g_mock.breaches == 0);
   retro_deinit();
   check("retro_deinit after RFU unload causes no double-detach or breaches",
         g_mock.detach_calls == 1 && g_mock.breaches == 0);
   remove(LINK_TEST_ROM_PATH);
}

static void test_option_rfu_no_env109_netpacket_fallback(void)
{
   /* Part A: auto on Emerald with env 109 returning false -> RFU1 netpacket */
   lifecycle_reset_env("auto", false);
   check("auto RFU (Emerald) without env 109 boots cleanly",
         lifecycle_boot("POKEMON EMER", "BPEE", false));
   check("auto RFU asked env 109 once and got false",
         g_lc.env109_calls == 1 && !rfu_link_is_attached() &&
         !link_sio_is_attached());
   check("auto RFU without env 109 keeps SERIAL_MODE_RFU netpacket fallback",
         serial_mode == SERIAL_MODE_RFU);
   check("netpacket_connected accepts RFU1 fallback and disconnects cleanly",
         g_lc.netpacket_cb && g_lc.netpacket_cb->connected &&
         g_lc.netpacket_cb->disconnected &&
         g_lc.netpacket_cb->connected(1u));
   if (g_lc.netpacket_cb && g_lc.netpacket_cb->disconnected)
      g_lc.netpacket_cb->disconnected(1u);
   lifecycle_run_frames(2);
   check("auto RFU netpacket fallback zero breaches", g_mock.breaches == 0);
   lifecycle_shutdown();

   /* Part B: explicit rfu on Emerald with env 109 returning false -> RFU1 netpacket */
   lifecycle_reset_env("rfu", false);
   check("explicit rfu without env 109 boots cleanly",
         lifecycle_boot("POKEMON EMER", "BPEE", false));
   check("explicit rfu asked env 109 once and got false",
         g_lc.env109_calls == 1 && !rfu_link_is_attached() &&
         !link_sio_is_attached());
   check("explicit rfu without env 109 keeps SERIAL_MODE_RFU netpacket fallback",
         serial_mode == SERIAL_MODE_RFU);
   lifecycle_run_frames(2);
   check("explicit rfu netpacket fallback zero breaches", g_mock.breaches == 0);
   lifecycle_shutdown();
}

static void test_option_auto_cable_uses_env109(void)
{
   unsigned f;
   bool spans_ok = true;

   /* Part A: Pokemon Ruby (AXVE) with guest SIO Multi write + 5 frames */
   lifecycle_reset_env("auto", true);
   g_mock.self_id      = 0;
   g_mock.peers        = 2;
   g_mock.pending_wake = RETRO_LINK_WAKE_TOPOLOGY;

   check("auto Ruby (AXVE) boots cleanly",
         lifecycle_boot("POKEMON RUBY", "AXVE", true));
   check("auto Ruby never calls env 109 in retro_init",
         g_lc.env109_calls_in_init == 0);
   check("auto Ruby calls env 109 once in retro_load_game",
         g_lc.env109_calls == 1);
   check("auto Ruby env 109 port list matches gba-sio 16777216 Hz max_ports=4 flags=0",
         g_lc.env109_port_list_valid &&
         g_lc.env109_port_num == 0u &&
         strcmp(g_lc.env109_protocol_id, "gba-sio") == 0 &&
         g_lc.env109_clock_rate == 16777216ULL &&
         g_lc.env109_max_ports == 4u &&
         g_lc.env109_port_flags == 0u &&
         g_lc.env109_iface_flags == 0u);
   check("auto Ruby resolves SERIAL_MODE_LINK_CABLE and attaches",
         serial_mode == SERIAL_MODE_LINK_CABLE &&
         link_sio_is_attached() && g_mock.attached);

   lifecycle_run_frames(5);
   if (g_mock.frame_record_count != 5)
      spans_ok = false;
   for (f = 0; f < g_mock.frame_record_count; f++)
   {
      if (g_mock.frame_records[f].start_local != (uint64_t)f * LINK_GBA_FRAME_SPAN ||
          g_mock.frame_records[f].end_local != (uint64_t)(f + 1) * LINK_GBA_FRAME_SPAN ||
          g_mock.frame_records[f].end_request != (uint64_t)(f + 1) * LINK_GBA_FRAME_SPAN)
         spans_ok = false;
   }
   check("auto Ruby 5 frames publish exact 280896-cycle frame-start/end",
         spans_ok);
   check("auto Ruby dispatches guest SIO write via serial.c onto link bus",
         mock_count_sent_kind(LINK_SIO_MSG_XFER_START) >= 1 &&
         mock_count_sent_kind(LINK_SIO_MSG_XFER_DATA) >= 1 &&
         read_ioreg(REG_SIOMULTI0) == 0x1357u &&
         (read_ioreg(REG_SIOCNT) & 0x0080u) == 0);
   check("auto Ruby zero bus breaches", g_mock.breaches == 0);
   lifecycle_shutdown();

   /* Part B: Generic ROM with gpsp_serial = "auto" and env 109 enabled */
   lifecycle_reset_env("auto", true);
   g_mock.self_id      = 0;
   g_mock.peers        = 2;
   g_mock.pending_wake = RETRO_LINK_WAKE_TOPOLOGY;

   check("auto generic ROM boots cleanly",
         lifecycle_boot("LINKTEST    ", "ZZZZ", false));
   check("auto generic ROM calls env 109 with gba-sio and resolves LINK_CABLE",
         g_lc.env109_calls == 1 &&
         g_lc.env109_port_list_valid &&
         strcmp(g_lc.env109_protocol_id, "gba-sio") == 0 &&
         g_lc.env109_clock_rate == 16777216ULL &&
         g_lc.env109_max_ports == 4u &&
         g_lc.env109_port_flags == 0u &&
         g_lc.env109_iface_flags == 0u &&
         serial_mode == SERIAL_MODE_LINK_CABLE &&
         link_sio_is_attached());

   lifecycle_run_frames(5);
   spans_ok = (g_mock.frame_record_count == 5);
   for (f = 0; f < g_mock.frame_record_count; f++)
   {
      if (g_mock.frame_records[f].start_local != (uint64_t)f * LINK_GBA_FRAME_SPAN ||
          g_mock.frame_records[f].end_local != (uint64_t)(f + 1) * LINK_GBA_FRAME_SPAN ||
          g_mock.frame_records[f].end_request != (uint64_t)(f + 1) * LINK_GBA_FRAME_SPAN)
         spans_ok = false;
   }
   check("auto generic ROM 5 frames publish exact 280896-cycle frame-start/end",
         spans_ok);
   check("auto generic ROM zero bus breaches", g_mock.breaches == 0);
   lifecycle_shutdown();
}

static void test_option_auto_no_env109_fallback(void)
{
   lifecycle_reset_env("auto", false);
   check("auto Ruby without env 109 boots cleanly",
         lifecycle_boot("POKEMON RUBY", "AXVE", false));
   check("auto Ruby asked env 109 once and got false",
         g_lc.env109_calls == 1 && !link_sio_is_attached());
   check("auto Ruby without env 109 keeps SERIAL_MODE_SERIAL_POKE fallback",
         serial_mode == SERIAL_MODE_SERIAL_POKE);
   lifecycle_run_frames(2);
   lifecycle_shutdown();
}

static void test_option_explicit_cable_and_explicit_netpacket(void)
{
   /* 1. Explicit "cable" on Emerald (BPEE) with env 109 enabled */
   lifecycle_reset_env("cable", true);
   g_mock.self_id      = 0;
   g_mock.peers        = 2;
   g_mock.pending_wake = RETRO_LINK_WAKE_TOPOLOGY;
   check("explicit cable on Emerald boots cleanly",
         lifecycle_boot("POKEMON EMER", "BPEE", false));
   check("explicit cable on Emerald calls env 109 and enters LINK_CABLE",
         g_lc.env109_calls == 1 &&
         serial_mode == SERIAL_MODE_LINK_CABLE &&
         link_sio_is_attached());
   check("netpacket_connected rejects LINK_CABLE without underflow",
         g_lc.netpacket_cb && g_lc.netpacket_cb->connected &&
         !g_lc.netpacket_cb->connected(1u));
   lifecycle_run_frames(2);
   check("explicit cable on Emerald zero breaches", g_mock.breaches == 0);
   lifecycle_shutdown();

   /* 2. Explicit "cable" on Emerald (BPEE) with env 109 returning false */
   lifecycle_reset_env("cable", false);
   check("explicit cable without env 109 boots cleanly",
         lifecycle_boot("POKEMON EMER", "BPEE", true));
   check("explicit cable without env 109 keeps LINK_CABLE standalone",
         g_lc.env109_calls == 1 &&
         serial_mode == SERIAL_MODE_LINK_CABLE &&
         !link_sio_is_attached());
   lifecycle_run_frames(2);
   check("explicit cable standalone handles guest SIO writes without crashing",
         (read_ioreg(REG_SIOCNT) & 0x0080u) == 0 &&
         read_ioreg(REG_SIOMULTI0) == 0xFFFFu);
   lifecycle_shutdown();

   /* 2b. Missing gpsp_serial variable defaults to auto (Emerald uses gba-rfu) */
   lifecycle_reset_env(NULL, true);
   check("missing gpsp_serial on Emerald boots cleanly",
         lifecycle_boot("POKEMON EMER", "BPEE", false));
   check("missing gpsp_serial defaults to auto (Emerald attaches gba-rfu)",
         g_lc.env109_calls == 1 &&
         g_lc.env109_port_list_valid &&
         strcmp(g_lc.env109_protocol_id, "gba-rfu") == 0 &&
         serial_mode == SERIAL_MODE_RFU &&
         rfu_link_is_attached() &&
         !link_sio_is_attached());
   lifecycle_shutdown();

   /* 3. Explicit "mul_poke", "mul_aw1", "mul_aw2", "gbp" skip env 109 */
   lifecycle_reset_env("mul_poke", true);
   check("explicit mul_poke boots cleanly",
         lifecycle_boot("POKEMON RUBY", "AXVE", false));
   check("explicit mul_poke skips env 109",
         g_lc.env109_calls == 0 &&
         serial_mode == SERIAL_MODE_SERIAL_POKE &&
         !link_sio_is_attached() &&
         !rfu_link_is_attached());
   check("netpacket_connected accepts SERIAL_POKE client and disconnects cleanly",
         g_lc.netpacket_cb && g_lc.netpacket_cb->connected &&
         g_lc.netpacket_cb->disconnected &&
         g_lc.netpacket_cb->connected(1u));
   if (g_lc.netpacket_cb && g_lc.netpacket_cb->disconnected)
      g_lc.netpacket_cb->disconnected(1u);
   lifecycle_run_frames(1);
   lifecycle_shutdown();

   lifecycle_reset_env("mul_aw1", true);
   check("explicit mul_aw1 boots cleanly",
         lifecycle_boot("ADVANCEWARS ", "AWRE", false));
   check("explicit mul_aw1 skips env 109",
         g_lc.env109_calls == 0 &&
         serial_mode == SERIAL_MODE_SERIAL_AW1 &&
         !link_sio_is_attached() &&
         !rfu_link_is_attached());
   lifecycle_run_frames(1);
   lifecycle_shutdown();

   lifecycle_reset_env("mul_aw2", true);
   check("explicit mul_aw2 boots cleanly",
         lifecycle_boot("ADVANCEWARS2", "AW2E", false));
   check("explicit mul_aw2 skips env 109",
         g_lc.env109_calls == 0 &&
         serial_mode == SERIAL_MODE_SERIAL_AW2 &&
         !link_sio_is_attached() &&
         !rfu_link_is_attached());
   lifecycle_run_frames(1);
   lifecycle_shutdown();

   lifecycle_reset_env("gbp", true);
   check("explicit gbp boots cleanly",
         lifecycle_boot("LINKTEST    ", "ZZZZ", false));
   check("explicit gbp skips env 109",
         g_lc.env109_calls == 0 &&
         serial_mode == SERIAL_MODE_GBP &&
         !link_sio_is_attached() &&
         !rfu_link_is_attached());
   lifecycle_run_frames(1);
   lifecycle_shutdown();

   /* 4. Explicit "rfu" calls env 109 with gba-rfu */
   lifecycle_reset_env("rfu", true);
   g_mock.self_id      = 0;
   g_mock.peers        = 2;
   g_mock.pending_wake = RETRO_LINK_WAKE_TOPOLOGY;
   check("explicit rfu boots cleanly",
         lifecycle_boot("POKEMON EMER", "BPEE", false));
   check("explicit rfu calls env 109 with gba-rfu and attaches RFU link",
         g_lc.env109_calls == 1 &&
         g_lc.env109_port_list_valid &&
         strcmp(g_lc.env109_protocol_id, "gba-rfu") == 0 &&
         g_lc.env109_clock_rate == 16777216ULL &&
         g_lc.env109_max_ports == 32u &&
         g_lc.env109_port_flags == RETRO_LINK_PORT_SHARED_MEDIUM &&
         serial_mode == SERIAL_MODE_RFU &&
         rfu_link_is_attached() &&
         !link_sio_is_attached());
   lifecycle_run_frames(2);
   check("explicit rfu zero breaches", g_mock.breaches == 0);
   lifecycle_shutdown();

   /* 5. Explicit "disabled" skips env 109 */
   lifecycle_reset_env("disabled", true);
   check("explicit disabled boots cleanly",
         lifecycle_boot("LINKTEST    ", "ZZZZ", false));
   check("explicit disabled skips env 109",
         g_lc.env109_calls == 0 &&
         serial_mode == SERIAL_MODE_DISABLED &&
         !link_sio_is_attached() &&
         !rfu_link_is_attached());
   check("netpacket_connected rejects DISABLED without underflow",
         g_lc.netpacket_cb && g_lc.netpacket_cb->connected &&
         !g_lc.netpacket_cb->connected(1u));
   lifecycle_run_frames(1);
   lifecycle_shutdown();
}

static void test_core_reset_and_unload(void)
{
   static u8 st_buf[GBA_STATE_MEM_SIZE];
   static struct mock_link_env saved_mock;
   size_t sz;
   unsigned sent_before_reset;
   unsigned sent_after_reset;
   unsigned f0_idx;
   unsigned f1_idx;

   lifecycle_reset_env("auto", true);
   g_mock.self_id      = 0;
   g_mock.peers        = 2;
   g_mock.pending_wake = RETRO_LINK_WAKE_TOPOLOGY;

   check("reset/unload test boots Ruby cleanly",
         lifecycle_boot("POKEMON RUBY", "AXVE", false));
   lifecycle_run_frames(2);
   check("attached after 2 frames",
         link_sio_is_attached() && g_mock.attached &&
         g_mock.attach_calls == 1 && g_mock.detach_calls == 0);

   /* Serialize / unserialize round-trip via real retro_* entry points */
   write_memory16(0x04000204u, 0x4317u);
   sz = retro_serialize_size();
   {
      const u8 *snd = NULL;
      const u8 *rb = NULL;
      static u8 bad_snd[GBA_STATE_MEM_SIZE];
      check("retro_serialize succeeds with link-sio and sound ring-buf/audio-acc",
            sz == GBA_STATE_MEM_SIZE &&
            retro_serialize(st_buf, sz) &&
            bson_contains_key(st_buf, "link-sio", BSON_TYPE_BIN) &&
            (snd = bson_find_key(st_buf, "sound")) != NULL &&
            bson_find_key(snd, "ring-buf") != NULL &&
            bson_find_key(snd, "audio-acc") != NULL);
      if (snd && (rb = bson_find_key(snd, "ring-buf")) != NULL)
      {
         u8 *lp;
         u8 *sp;
         memcpy(bad_snd, st_buf, sz);
         lp = &bad_snd[(size_t)(rb - st_buf)];
         bson_write_u32(lp, 3u);
         check("Crafted ring-buf misaligned length rejected by retro_unserialize",
               !retro_unserialize(bad_snd, sz));

         memcpy(bad_snd, st_buf, sz);
         sp = &bad_snd[(size_t)(snd - st_buf)];
         lp = &bad_snd[(size_t)(rb - st_buf)];
         bson_write_u32(sp, 0x7FFFFFFFu);
         bson_write_u32(lp, (u32)(BUFFER_SIZE * 4u));
         check("Crafted sound doclen=0x7FFFFFFF with oversized ring-buf rejected",
               !retro_unserialize(bad_snd, sz));
      }
   }
   {
      static s16 audio_orig[8192];
      static s16 audio_reload[8192];
      size_t orig_len;
      size_t reload_len;
      saved_mock = g_mock;

      g_audio_cap_buf = audio_orig;
      g_audio_cap_max_samples = 8192u;
      g_audio_cap_samples = 0u;
      lifecycle_run_frames(3);
      orig_len = g_audio_cap_samples;

      {
         bool cur_att = g_mock.attached;
         const u8 *snd = bson_find_key(st_buf, "sound");
         const u8 *acc = snd ? bson_find_key(snd, "audio-acc") : NULL;
         if (acc)
         {
            static u8 legacy_snd[GBA_STATE_MEM_SIZE];
            memcpy(legacy_snd, st_buf, sz);
            legacy_snd[(size_t)(acc - st_buf) - 10u] = 'x';
            g_mock = saved_mock;
            g_mock.attached = cur_att;
            gpsp_audio_set_acc_bits(0x3F000000u);
            check("Legacy savestate missing audio-acc resets accumulator to 0",
                  retro_unserialize(legacy_snd, sz) &&
                  gpsp_audio_get_acc_bits() == 0u);
         }
         g_mock = saved_mock;
         g_mock.attached = cur_att;
      }
      gpsp_audio_set_acc_bits(0u); /* simulate fresh-process accumulator */
      write_memory16(0x04000204u, 0x0000u); /* simulate cold boot REG_WAITCNT=0 */
      check("retro_unserialize succeeds and keeps port attached",
            retro_unserialize(st_buf, sz) &&
            link_sio_is_attached() && g_mock.attached &&
            g_mock.attach_calls == 1 && g_mock.detach_calls == 0);
      check("retro_unserialize reloads REG_WAITCNT cycle timings",
            read_ioreg(REG_WAITCNT) == 0x4317u &&
            ws_cyc_seq[8][0] == 2 && ws_cyc_nseq[8][0] == 4);

      g_audio_cap_buf = audio_reload;
      g_audio_cap_max_samples = 8192u;
      g_audio_cap_samples = 0u;
      lifecycle_run_frames(3);
      reload_len = g_audio_cap_samples;
      g_audio_cap_buf = NULL;

      check("post-unserialize audio matches pre-load across fractional frames",
            orig_len > 0u && orig_len == reload_len &&
            memcmp(audio_orig, audio_reload, orig_len * sizeof(s16)) == 0);
   }
   check("post-unserialize frame publishes exact 280896 span with 0 breaches",
         g_mock.frame_record_count >= 5 &&
         g_mock.frame_records[4].start_local == 4ULL * LINK_GBA_FRAME_SPAN &&
         g_mock.frame_records[4].end_local == 5ULL * LINK_GBA_FRAME_SPAN &&
         g_mock.frame_records[4].end_request == 5ULL * LINK_GBA_FRAME_SPAN &&
         g_mock.breaches == 0);

   /* retro_reset keeps port attached and re-joins cleanly on next retro_run */
   sent_before_reset = g_mock.sent_count;
   retro_reset();
   g_mock.has_prev_frame_end = false; /* env 109 numbering change on reset */
   check("retro_reset keeps port attached without detach/re-attach",
         link_sio_is_attached() && g_mock.attached &&
         g_mock.attach_calls == 1 && g_mock.detach_calls == 0);

   f0_idx = g_mock.frame_record_count;
   lifecycle_run_frames(2);
   f1_idx = f0_idx + 1;
   sent_after_reset = g_mock.sent_count;
   check("post-reset frames run cleanly with 280896 spans and re-announced MODE",
         g_mock.frame_record_count == f0_idx + 2 &&
         g_mock.frame_records[f0_idx].end_local -
            g_mock.frame_records[f0_idx].start_local == LINK_GBA_FRAME_SPAN &&
         g_mock.frame_records[f1_idx].start_local ==
            g_mock.frame_records[f0_idx].end_local &&
         g_mock.frame_records[f1_idx].end_local -
            g_mock.frame_records[f1_idx].start_local == LINK_GBA_FRAME_SPAN &&
         g_mock.frame_records[f1_idx].end_request ==
            g_mock.frame_records[f1_idx].end_local &&
         sent_after_reset > sent_before_reset &&
         g_mock.breaches == 0);

   /* Regression: inactive DirectSound channels frozen at buffer_index=0
    * while GBC PSG runs past BUFFER_SIZE / 2 must not suppress or corrupt ring-buf. */
   {
      static s16 psg_orig[8192];
      static s16 psg_reload[8192];
      size_t psg_orig_len;
      size_t psg_reload_len;
      size_t k;
      int nonzero = 0;
      const u8 *wrap_snd = NULL;

      retro_reset();
      g_mock.has_prev_frame_end = false;
      /* Enable PSG Ch1 continuous square tone with DirectSound inactive. */
      write_memory16(0x04000084u, 0x0080u); /* REG_SOUNDCNT_X master enable */
      write_memory16(0x04000080u, 0xFF77u); /* REG_SOUNDCNT_L PSG L/R enable + max vol */
      write_memory16(0x04000082u, 0x0002u); /* REG_SOUNDCNT_H PSG 100%, DS off */
      write_memory16(0x04000060u, 0x0000u); /* REG_SOUND1CNT_L sweep off */
      write_memory16(0x04000062u, 0xF080u); /* REG_SOUND1CNT_H init vol 15, continuous */
      write_memory16(0x04000064u, 0x8700u); /* REG_SOUND1CNT_X trigger */

      /* 18 frames * ~2194 samples ~= 39,492 inside [32769 .. 60000]. */
      lifecycle_run_frames(18);
      check("idle DirectSound channels stayed frozen at buffer_index=0",
            direct_sound_channel[0].status == DIRECT_SOUND_INACTIVE &&
            direct_sound_channel[1].status == DIRECT_SOUND_INACTIVE &&
            direct_sound_channel[0].buffer_index == 0u &&
            direct_sound_channel[1].buffer_index == 0u);

      {
         u32 wrap_base = 0u;
         check("wrap-around retro_serialize keeps ring-buf",
               retro_serialize(st_buf, sz) &&
               (wrap_snd = bson_find_key(st_buf, "sound")) != NULL &&
               bson_read_int32(wrap_snd, "buf-base", &wrap_base) &&
               wrap_base > (BUFFER_SIZE / 2u) && wrap_base < 60000u &&
               bson_find_key(wrap_snd, "ring-buf") != NULL);
      }

      saved_mock = g_mock;
      g_audio_cap_buf = psg_orig;
      g_audio_cap_max_samples = 8192u;
      g_audio_cap_samples = 0u;
      lifecycle_run_frames(3);
      psg_orig_len = g_audio_cap_samples;

      for (k = 0; k < psg_orig_len; k++)
         if (psg_orig[k] != 0)
            nonzero = 1;
      check("PSG audio produces non-zero samples past wrap-around", nonzero);

      {
         bool cur_att = g_mock.attached;
         g_mock = saved_mock;
         g_mock.attached = cur_att;
      }
      check("wrap-around retro_unserialize succeeds",
            retro_unserialize(st_buf, sz));
      g_audio_cap_buf = psg_reload;
      g_audio_cap_max_samples = 8192u;
      g_audio_cap_samples = 0u;
      lifecycle_run_frames(3);
      psg_reload_len = g_audio_cap_samples;
      g_audio_cap_buf = NULL;

      check("wrap-around post-unserialize PSG audio matches identically",
            psg_orig_len > 0u && psg_orig_len == psg_reload_len &&
            memcmp(psg_orig, psg_reload, psg_orig_len * sizeof(s16)) == 0);
   }

   /* retro_unload_game detaches port cleanly; retro_deinit does not double-detach */
   retro_unload_game();
   check("retro_unload_game detaches port cleanly",
         !link_sio_is_attached() && !g_mock.attached &&
         g_mock.detach_calls == 1 && g_mock.breaches == 0);
   retro_deinit();
   check("retro_deinit after unload causes no double-detach or breaches",
         g_mock.detach_calls == 1 && g_mock.breaches == 0);
   remove(LINK_TEST_ROM_PATH);
}

static void test_core_lifecycle(void)
{
   test_option_auto_rfu_uses_env109();
   test_option_rfu_no_env109_netpacket_fallback();
   test_option_auto_cable_uses_env109();
   test_option_auto_no_env109_fallback();
   test_option_explicit_cable_and_explicit_netpacket();
   test_core_reset_and_unload();
}

static void rfu_test_run_all(void);
static void rfu_state_test_run_all(void);

int main(int argc, char **argv)
{
   const char *mode = argc > 1 ? argv[1] : "bus";

   if (!strcmp(mode, "bus"))
   {
      test_bus_frame_span_and_overshoot();
      test_bus_landing_order_and_strict_grant();
      test_bus_topology_and_detach();
   }
   else if (!strcmp(mode, "bus_shared"))
   {
      test_bus_shared_medium_108b_and_oversized();
      test_bus_compact_queue_roundtrip();
   }
   else if (!strcmp(mode, "serial_fix"))
   {
      test_write_rcnt_mode_args();
      test_interp_alert_halt_active_reschedules();
   }
   else if (!strcmp(mode, "sio_multi"))
      test_sio_multi_2p_and_4p();
   else if (!strcmp(mode, "sio_normal"))
      test_sio_normal8_2mhz_and_normal32_chain();
   else if (!strcmp(mode, "sio_gpio"))
      test_sio_gpio_lines();
   else if (!strcmp(mode, "sio_topo"))
      test_sio_hotplug_renumber_and_release();
   else if (!strcmp(mode, "sio_state"))
      test_sio_state();
   else if (!strcmp(mode, "core_lifecycle"))
      test_core_lifecycle();
   else if (!strcmp(mode, "rfu_bus"))
      rfu_test_run_all();
   else if (!strcmp(mode, "rfu_state"))
      rfu_state_test_run_all();
   else
      return 2;

   return fails != 0;
}

/* =========================================================================
 * RFU2 shared-medium env 109 link-bus tests (mode: rfu_bus)
 * ========================================================================= */

#define RFU_TEST_AIR_CYCLES  4096ULL
#define RFU_TEST_MAGIC_RFU1  0x52465531u
#define RFU_TEST_MAGIC_RFU2  0x52465532u

#define RFU_TCMD_BCST_DATA   0x16u
#define RFU_TCMD_HOST_START  0x19u
#define RFU_TCMD_BCRD_START  0x1Cu
#define RFU_TCMD_BCRD_FETCH  0x1Du
#define RFU_TCMD_CONNECT     0x1Fu
#define RFU_TCMD_ISCONNECTED 0x20u
#define RFU_TCMD_CONCOMPL    0x21u
#define RFU_TCMD_SEND_DATA   0x24u
#define RFU_TCMD_SEND_DATAW  0x25u
#define RFU_TCMD_RECV_DATA   0x26u
#define RFU_TCMD_DISCONNECT  0x30u

#define RFU_TSTATE_IDLE       0u
#define RFU_TSTATE_HOST       1u
#define RFU_TSTATE_CONNECTING 2u
#define RFU_TSTATE_CLIENT     3u

#define RFU_TCOM_RESET        0u
#define RFU_TCOM_WAITCMD      2u
#define RFU_TCOM_WAITEVENT    8u
#define RFU_TCOM_WAITRESP     9u

struct rfu_net_console
{
   struct rfu_ctx *rfu;
   u16 io[512];
   unsigned irq_count;
   uint64_t last_irq_tick;
};

struct rfu_net_event
{
   unsigned console;
   uint64_t tick;
   int kind; /* 0 = handshake, 1 = spi_cmd, 2 = arm_waitresp, 3 = frame_update */
   u8 cmd;
   u8 plen;
   u32 params[24];
   u32 resp[32];
   u32 resp_len;
   bool check_pending_send;
   bool got_pending_send;
   bool skip_consume_halt;
   bool fired;
};

struct rfu_net_bus
{
   unsigned num_consoles;
   unsigned breaches;
   const char *last_breach;
   unsigned open_idx;
   bool echo_to_sender;
   struct net_slot slots[NET_MAX_CONSOLES];
   struct rfu_net_console cons[NET_MAX_CONSOLES];
   struct net_sent_rec wire_log[NET_MAX_WIRE];
   unsigned wire_count;
};

static struct rfu_net_bus *g_rfu_net = NULL;

static void rfu_breach(const char *why)
{
   if (g_rfu_net)
   {
      g_rfu_net->breaches++;
      g_rfu_net->last_breach = why;
   }
}

static u32 rfu_test_be32(const uint8_t *p)
{
   return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3];
}

static u16 rfu_test_be16(const uint8_t *p)
{
   return (u16)(((u16)p[0] << 8) | p[1]);
}

static void rfu_con_enter(struct rfu_net_bus *net, unsigned idx)
{
   memcpy(io_registers, net->cons[idx].io, sizeof(io_registers));
   rfu_set_active_ctx(net->cons[idx].rfu);
}

static void rfu_con_leave(struct rfu_net_bus *net, unsigned idx)
{
   memcpy(net->cons[idx].io, io_registers, sizeof(io_registers));
   rfu_set_active_ctx(NULL);
}

static retro_link_port_t *RETRO_CALLCONV rfu_mock_attach(unsigned port,
      const char *protocol_id, uint64_t clock_rate)
{
   struct net_slot *slot;
   if (!g_rfu_net || g_rfu_net->open_idx >= g_rfu_net->num_consoles)
      return NULL;
   if (port != 0 || !protocol_id ||
       strcmp(protocol_id, "gba-rfu") != 0 ||
       clock_rate != LINK_GBA_CLOCK)
   {
      g_rfu_net->breaches++;
      return NULL;
   }
   slot = &g_rfu_net->slots[g_rfu_net->open_idx];
   slot->attached = true;
   return (retro_link_port_t *)slot;
}

static void RETRO_CALLCONV rfu_mock_detach(retro_link_port_t *handle)
{
   struct net_slot *slot = (struct net_slot *)handle;
   if (!g_rfu_net || !slot || !slot->attached)
   {
      if (g_rfu_net)
         g_rfu_net->breaches++;
      return;
   }
   slot->attached = false;
}

static int RETRO_CALLCONV rfu_mock_peers(retro_link_port_t *handle, unsigned *count)
{
   struct net_slot *slot = (struct net_slot *)handle;
   if (!slot || !slot->attached || slot->detached || !slot->cabled ||
       slot->self_id < 0)
   {
      if (count)
         *count = 0;
      return -1;
   }
   if (count)
      *count = slot->peers;
   return slot->self_id;
}

static bool RETRO_CALLCONV rfu_mock_send_msg(retro_link_port_t *handle,
      uint64_t tick, unsigned to, const void *buf, size_t len)
{
   struct net_slot *slot = (struct net_slot *)handle;
   unsigned i;

   if (!g_rfu_net || !slot || !slot->attached)
   {
      rfu_breach("send_msg not attached");
      return false;
   }
   if (!slot->in_frame)
      rfu_breach("send_msg outside frame");
   if (to != RETRO_LINK_BROADCAST)
      rfu_breach("send_msg not broadcast");
   if (len > RETRO_LINK_MAX_PAYLOAD || (!buf && len > 0))
   {
      rfu_breach("send_msg bad payload");
      return false;
   }
   if (slot->has_last_local && tick < slot->last_local)
      rfu_breach("send_msg tick < last_local");
   if (slot->has_last_safe && tick < slot->last_safe)
      rfu_breach("send_msg tick < last_safe");

   if (slot->sent_count < NET_MAX_SENT && len <= LINK_BUS_MAX_MSG)
   {
      struct net_sent_rec *sr = &slot->sent[slot->sent_count++];
      sr->stamp = tick;
      sr->from  = slot->self_id >= 0 ? (unsigned)slot->self_id : slot->index;
      sr->to    = to;
      sr->len   = len;
      if (len > 0)
         memcpy(sr->data, buf, len);
   }
   if (g_rfu_net->wire_count < NET_MAX_WIRE && len <= LINK_BUS_MAX_MSG)
   {
      struct net_sent_rec *wr = &g_rfu_net->wire_log[g_rfu_net->wire_count++];
      wr->stamp = tick;
      wr->from  = slot->self_id >= 0 ? (unsigned)slot->self_id : slot->index;
      wr->to    = to;
      wr->len   = len;
      if (len > 0)
         memcpy(wr->data, buf, len);
   }

   if (slot->detached || !slot->cabled || slot->self_id < 0 || slot->peers < 2)
      return true;

   for (i = 0; i < g_rfu_net->num_consoles; i++)
   {
      struct net_slot *dst = &g_rfu_net->slots[i];
      if (!g_rfu_net->echo_to_sender && dst == slot)
         continue;
      if (!dst->attached || dst->detached || !dst->cabled || dst->self_id < 0)
         continue;
      net_enqueue_inbox(dst, tick, (unsigned)slot->self_id, buf, len);
   }
   return true;
}

static bool RETRO_CALLCONV rfu_mock_recv_msg(retro_link_port_t *handle,
      uint64_t *tick, unsigned *from, void *buf, size_t *len)
{
   struct net_slot *slot = (struct net_slot *)handle;
   struct mock_inbox_rec *m;
   if (!g_rfu_net || !slot || !slot->attached)
   {
      if (g_rfu_net)
         g_rfu_net->breaches++;
      if (len)
         *len = 0;
      return false;
   }
   if (!slot->in_frame)
      g_rfu_net->breaches++;
   if (slot->inbox_count == 0 || !net_msg_receivable(slot, &slot->inbox[0]))
   {
      if (len)
         *len = 0;
      return false;
   }
   m = &slot->inbox[0];
   if (!buf)
   {
      if (tick) *tick = m->tick;
      if (from) *from = m->from;
      slot->inbox_count--;
      if (slot->inbox_count > 0)
         memmove(&slot->inbox[0], &slot->inbox[1],
               slot->inbox_count * sizeof(slot->inbox[0]));
      return true;
   }
   if (!len)
      return false;
   if (*len < m->len)
   {
      *len = m->len;
      return false;
   }
   if (m->len > 0)
      memcpy(buf, m->data, m->len);
   *len = m->len;
   if (tick) *tick = m->tick;
   if (from) *from = m->from;
   slot->inbox_count--;
   if (slot->inbox_count > 0)
      memmove(&slot->inbox[0], &slot->inbox[1],
            slot->inbox_count * sizeof(slot->inbox[0]));
   return true;
}

static uint64_t RETRO_CALLCONV rfu_mock_advance(retro_link_port_t *handle,
      uint64_t local_tick, uint64_t safe_tick, uint64_t request_tick,
      uint32_t *wake_flags)
{
   struct net_slot *slot = (struct net_slot *)handle;
   uint64_t grant;
   uint32_t out_wake = RETRO_LINK_WAKE_NONE;
   unsigned i;

   if (!g_rfu_net || !slot || !slot->attached)
   {
      rfu_breach("advance not attached");
      if (wake_flags)
         *wake_flags = RETRO_LINK_WAKE_DETACHED;
      return RETRO_LINK_UNBOUNDED;
   }
   if (!slot->in_frame)
      rfu_breach("advance outside frame");
   if (safe_tick < local_tick || request_tick < local_tick ||
       request_tick > safe_tick)
      rfu_breach("advance bad tick ordering");
   if (slot->has_last_local && local_tick < slot->last_local)
      rfu_breach("advance local_tick regressed");
   if (slot->has_last_safe && safe_tick < slot->last_safe)
      rfu_breach("advance safe_tick regressed");

   if (!slot->has_frame_start)
   {
      slot->has_frame_start = true;
      slot->frame_anchor    = local_tick;
      if (slot->has_prev_frame_end && local_tick != slot->prev_frame_end_local)
         rfu_breach("advance start != prev frame end");
   }
   if (slot->span_valid &&
       request_tick > slot->frame_anchor + slot->frame_span)
      rfu_breach("advance request past frame span");

   slot->last_local     = local_tick;
   slot->has_last_local = true;
   slot->last_safe      = safe_tick;
   slot->has_last_safe  = true;

   if (slot->detached)
   {
      grant = RETRO_LINK_UNBOUNDED;
      if (wake_flags)
         out_wake = RETRO_LINK_WAKE_DETACHED;
   }
   else if (!slot->cabled || slot->self_id < 0 || slot->peers < 2u)
   {
      grant = RETRO_LINK_UNBOUNDED;
      if (wake_flags)
      {
         out_wake           = slot->pending_wake;
         slot->pending_wake = RETRO_LINK_WAKE_NONE;
      }
   }
   else
   {
      grant = request_tick;
      for (i = 0; i < g_rfu_net->num_consoles; i++)
      {
         const struct net_slot *peer = &g_rfu_net->slots[i];
         if (peer == slot || !peer->attached || peer->detached ||
             !peer->cabled || peer->self_id < 0)
            continue;
         if (!peer->has_frame_start)
         {
            uint64_t edge = peer->has_prev_frame_end ?
               peer->prev_frame_end_local : 0;
            if (edge < grant)
               grant = edge;
         }
         else if (peer->has_last_safe && peer->last_safe < grant)
         {
            grant = peer->last_safe;
         }
      }
      if (grant < local_tick)
         grant = local_tick;
      if (slot->has_last_grant &&
          slot->last_grant != RETRO_LINK_UNBOUNDED &&
          grant < slot->last_grant)
         grant = slot->last_grant;

      if (slot->inbox_count > 0 && slot->inbox[0].tick < grant)
         slot->pending_wake |= RETRO_LINK_WAKE_MESSAGE;

      if (wake_flags)
      {
         out_wake           = slot->pending_wake;
         slot->pending_wake = RETRO_LINK_WAKE_NONE;
      }
   }

   if (wake_flags)
      *wake_flags = out_wake;

   slot->last_grant     = grant;
   slot->has_last_grant = true;
   slot->advance_count++;
   return grant;
}

static bool RETRO_CALLCONV rfu_mock_env_cb(unsigned cmd, void *data)
{
   if (cmd == RETRO_ENVIRONMENT_GET_LINK_INTERFACE)
   {
      struct retro_link_interface *iface = (struct retro_link_interface *)data;
      if (!g_rfu_net || !iface || iface->interface_version == 0)
         return false;
      if (!iface->ports || !iface->ports[0] || iface->ports[1] ||
          iface->ports[0]->port != 0 ||
          strcmp(iface->ports[0]->protocol_id, "gba-rfu") != 0 ||
          strcmp(iface->ports[0]->desc, "GBA Wireless Adapter") != 0 ||
          iface->ports[0]->clock_rate != LINK_GBA_CLOCK ||
          iface->ports[0]->max_ports != 32u ||
          iface->ports[0]->flags != RETRO_LINK_PORT_SHARED_MEDIUM ||
          iface->ports[0]->idle_ticks != 0u ||
          iface->flags != 0)
      {
         g_rfu_net->breaches++;
         return false;
      }
      iface->interface_version = RETRO_LINK_INTERFACE_VERSION;
      iface->attach            = rfu_mock_attach;
      iface->detach            = rfu_mock_detach;
      iface->peers             = rfu_mock_peers;
      iface->send_msg          = rfu_mock_send_msg;
      iface->recv_msg          = rfu_mock_recv_msg;
      iface->advance           = rfu_mock_advance;
      return true;
   }
   return false;
}

static void rfu_net_init_bus(struct rfu_net_bus *net, unsigned count,
      unsigned linked_count)
{
   unsigned i;
   memset(net, 0, sizeof(*net));
   net->num_consoles = count;
   for (i = 0; i < count; i++)
   {
      net->slots[i].index = i;
      if (i < linked_count && linked_count >= 2)
      {
         net->slots[i].cabled       = true;
         net->slots[i].self_id      = (int)i;
         net->slots[i].peers        = linked_count;
         net->slots[i].pending_wake = RETRO_LINK_WAKE_TOPOLOGY;
      }
      else
      {
         net->slots[i].cabled       = false;
         net->slots[i].self_id      = -1;
         net->slots[i].peers        = 0;
         net->slots[i].pending_wake = RETRO_LINK_WAKE_NONE;
      }
      memset(net->cons[i].io, 0, sizeof(net->cons[i].io));
      net->cons[i].io[REG_RCNT]   = eswap16(0x8000u);
      net->cons[i].io[REG_SIOCNT] = eswap16(0x0001u);
      net->cons[i].rfu            = (struct rfu_ctx *)calloc(1, rfu_ctx_size());
      rfu_ctx_init(net->cons[i].rfu);
   }
}

static void rfu_net_open_all(struct rfu_net_bus *net)
{
   unsigned i;
   g_rfu_net = net;
   for (i = 0; i < net->num_consoles; i++)
   {
      bool ok;
      net->open_idx = i;
      rfu_con_enter(net, i);
      ok = rfu_link_open(rfu_mock_env_cb);
      check("rfu_link_open succeeds", ok && rfu_link_is_attached());
      rfu_con_leave(net, i);
   }
}

static void rfu_net_close_all(struct rfu_net_bus *net)
{
   unsigned i;
   g_rfu_net = net;
   for (i = 0; i < net->num_consoles; i++)
   {
      rfu_con_enter(net, i);
      rfu_link_close();
      rfu_con_leave(net, i);
      free(net->cons[i].rfu);
      net->cons[i].rfu = NULL;
   }
   g_rfu_net = NULL;
}

static bool rfu_test_handshake(void)
{
   u32 r0 = rfu_transfer(0xB0BB494Eu);
   u32 r1 = rfu_transfer(0xB0BB8001u);
   return r0 == 0u && (r1 >> 16) == 0x8001u && rfu_get_comstate() == RFU_TCOM_WAITCMD;
}

static bool rfu_test_spi_cmd(struct rfu_net_event *ev)
{
   u32 i;
   u32 ack;
   u32 resp_len;
   u32 wire_before = g_rfu_net ? g_rfu_net->wire_count : 0u;

   write_ioreg(REG_SIOCNT, 0x0001u);
   rfu_transfer(0x99660000u | ((u32)ev->plen << 8) | ev->cmd);
   for (i = 0; i < ev->plen; i++)
      rfu_transfer(ev->params[i]);

   if (ev->check_pending_send && g_rfu_net)
   {
      if (g_rfu_net->wire_count != wire_before)
         rfu_breach("send_msg called inside rfu_transfer");
      if (ev->skip_consume_halt)
         ev->got_pending_send = (rfu_next_event() == 0u);
      else
         ev->got_pending_send = rfu_consume_pending_send();
   }

   ack = rfu_transfer(0x80000000u);
   if ((ack >> 16) != 0x9966u || (ack & 0xFFu) != (0x80u | ev->cmd))
      return false;

   resp_len = (ack >> 8) & 0xFFu;
   ev->resp_len = resp_len;
   if (ev->cmd == RFU_TCMD_SEND_DATAW)
   {
      write_ioreg(REG_SIOCNT, 0x4080u);
   }
   else
   {
      for (i = 0; i < resp_len; i++)
      {
         u32 w = rfu_transfer(0x80000000u);
         if (i < 32u)
            ev->resp[i] = w;
      }
   }
   return true;
}

static void rfu_net_fire_events_at_now(struct rfu_net_bus *net, unsigned idx,
      struct rfu_net_event *ev, unsigned ev_count)
{
   unsigned e;
   for (e = 0; e < ev_count; e++)
   {
      uint64_t now;
      rfu_con_enter(net, idx);
      now = rfu_get_link_bus()->now;
      if (!ev[e].fired && ev[e].console == idx && ev[e].tick <= now)
      {
         ev[e].fired = true;
         if (ev[e].kind == 0)
            rfu_test_handshake();
         else if (ev[e].kind == 1)
         {
            if (!rfu_test_spi_cmd(&ev[e]))
               rfu_breach("spi_cmd failed");
         }
         else if (ev[e].kind == 2)
         {
            write_ioreg(REG_SIOCNT, 0x4080u);
         }
         else if (ev[e].kind == 3)
         {
            rfu_frame_update();
         }
         if (!ev[e].skip_consume_halt)
            rfu_update(0);
      }
      rfu_con_leave(net, idx);
   }
}

static void rfu_net_begin_frame(struct rfu_net_bus *net, enum net_step_order order)
{
   unsigned k;
   g_rfu_net = net;
   for (k = 0; k < net->num_consoles; k++)
   {
      unsigned i = (order == NET_ORDER_REVERSED) ?
         (net->num_consoles - 1u - k) : k;
      if (!net->slots[i].attached)
         continue;
      net->slots[i].in_frame        = true;
      net->slots[i].has_frame_start = false;
      rfu_con_enter(net, i);
      rfu_link_frame_start();
      rfu_con_leave(net, i);
   }
}

static void rfu_net_end_frame(struct rfu_net_bus *net, enum net_step_order order,
      bool call_frame_update)
{
   unsigned k;
   g_rfu_net = net;
   for (k = 0; k < net->num_consoles; k++)
   {
      unsigned i = (order == NET_ORDER_REVERSED) ?
         (net->num_consoles - 1u - k) : k;
      if (!net->slots[i].attached)
         continue;
      rfu_con_enter(net, i);
      if (call_frame_update)
         rfu_frame_update();
      rfu_link_frame_end();
      rfu_con_leave(net, i);
      if (net->slots[i].has_last_local)
      {
         net->slots[i].has_prev_frame_end   = true;
         net->slots[i].prev_frame_end_local = net->slots[i].last_local;
         if (net->slots[i].has_frame_start &&
             net->slots[i].last_local > net->slots[i].frame_anchor)
         {
            net->slots[i].frame_span =
               net->slots[i].last_local - net->slots[i].frame_anchor;
            net->slots[i].span_valid = true;
         }
      }
      net->slots[i].in_frame        = false;
      net->slots[i].has_frame_start = false;
   }
}

static void rfu_net_run_frame(struct rfu_net_bus *net,
      struct rfu_net_event *ev, unsigned ev_count,
      enum net_step_order order, bool call_frame_update)
{
   uint64_t targets[NET_MAX_CONSOLES];
   unsigned iter = 0;
   unsigned i;

   rfu_net_begin_frame(net, order);
   for (i = 0; i < net->num_consoles; i++)
   {
      rfu_con_enter(net, i);
      targets[i] = rfu_get_link_bus()->frame_end;
      rfu_con_leave(net, i);
   }

   for (;;)
   {
      int chosen = -1;
      uint64_t chosen_dt = 0;
      bool any_remaining = false;
      unsigned k;

      for (k = 0; k < net->num_consoles; k++)
      {
         unsigned c = (order == NET_ORDER_REVERSED) ?
            (net->num_consoles - 1u - k) : k;
         uint64_t now;
         uint64_t grant;
         uint64_t next_t;
         u32 dt;
         unsigned e;

         if (!net->slots[c].attached)
            continue;

         rfu_net_fire_events_at_now(net, c, ev, ev_count);

         rfu_con_enter(net, c);
         now   = rfu_get_link_bus()->now;
         grant = rfu_get_link_bus()->grant;
         dt    = rfu_next_event();
         if (now >= targets[c])
         {
            rfu_con_leave(net, c);
            continue;
         }
         any_remaining = true;

         if (dt == 0u)
         {
            uint64_t prev_grant = grant;
            if (rfu_update(0))
            {
               net->cons[c].irq_count++;
               net->cons[c].last_irq_tick = rfu_get_link_bus()->now;
            }
            if (rfu_get_comstate() == RFU_TCOM_WAITRESP)
               write_ioreg(REG_SIOCNT, 0x4080u);
            rfu_con_leave(net, c);
            rfu_net_fire_events_at_now(net, c, ev, ev_count);
            rfu_con_enter(net, c);
            if (rfu_get_link_bus()->grant != prev_grant ||
                rfu_next_event() > 0u)
            {
               rfu_con_leave(net, c);
               chosen = (int)c;
               chosen_dt = 0;
               break;
            }
            rfu_con_leave(net, c);
            continue;
         }

         next_t = targets[c];
         if (dt != ~0U && now + (uint64_t)dt < next_t)
            next_t = now + (uint64_t)dt;
         for (e = 0; e < ev_count; e++)
         {
            if (!ev[e].fired && ev[e].console == c && ev[e].tick < next_t)
               next_t = ev[e].tick;
         }
         if (rfu_get_comstate() == RFU_TCOM_WAITRESP && now + 960ULL < next_t)
            next_t = now + 960ULL;

         if (next_t > now)
         {
            uint64_t step = next_t - now;
            if (grant != RETRO_LINK_UNBOUNDED && now + step > grant)
               step = (grant > now) ? (grant - now) : 0ULL;
            if (step > 0ULL)
            {
               if (order == NET_ORDER_LOWEST)
               {
                  if (chosen < 0)
                  {
                     chosen = (int)c;
                     chosen_dt = step;
                  }
                  else
                  {
                     uint64_t chosen_now;
                     rfu_con_leave(net, c);
                     rfu_con_enter(net, (unsigned)chosen);
                     chosen_now = rfu_get_link_bus()->now;
                     rfu_con_leave(net, (unsigned)chosen);
                     rfu_con_enter(net, c);
                     if (now < chosen_now)
                     {
                        chosen = (int)c;
                        chosen_dt = step;
                     }
                  }
               }
               else
               {
                  chosen = (int)c;
                  chosen_dt = step;
                  rfu_con_leave(net, c);
                  break;
               }
            }
         }
         rfu_con_leave(net, c);
      }

      if (!any_remaining)
         break;
      if (chosen < 0)
      {
         rfu_breach("bus stalled");
         break;
      }
      if (chosen_dt > 0)
      {
         unsigned c = (unsigned)chosen;
         rfu_con_enter(net, c);
         if (rfu_update((unsigned)chosen_dt))
         {
            net->cons[c].irq_count++;
            net->cons[c].last_irq_tick = rfu_get_link_bus()->now;
         }
         if (rfu_get_comstate() == RFU_TCOM_WAITRESP)
            write_ioreg(REG_SIOCNT, 0x4080u);
         rfu_con_leave(net, c);
         rfu_net_fire_events_at_now(net, c, ev, ev_count);
      }
      if (++iter > 200000u)
      {
         rfu_breach("bus iter limit");
         break;
      }
   }

   rfu_net_end_frame(net, order, call_frame_update);
}

static void test_rfu2_devid_uniqueness_lockstep(void)
{
   static struct rfu_net_bus net;
   static u8 init_buf[GBA_STATE_MEM_SIZE];
   u16 node0, node1;
   u16 host0, host1;
   struct rfu_net_event ev;

   state_boot_rom();
   gba_save_state(init_buf);
   state_shutdown_rom();

   /* Case A: topology known before rfu_reset() */
   rfu_net_init_bus(&net, 2, 2);
   rfu_net_open_all(&net);
   rfu_net_run_frame(&net, NULL, 0, NET_ORDER_LOWEST, false);

   main_read_savestate(init_buf);
   rfu_con_enter(&net, 0);
   rfu_reset();
   rfu_test_handshake();
   memset(&ev, 0, sizeof(ev));
   ev.cmd = RFU_TCMD_HOST_START;
   rfu_test_spi_cmd(&ev);
   node0 = rfu_get_node_id();
   host0 = rfu_get_host_devid();
   rfu_con_leave(&net, 0);

   main_read_savestate(init_buf);
   rfu_con_enter(&net, 1);
   rfu_reset();
   rfu_test_handshake();
   memset(&ev, 0, sizeof(ev));
   ev.cmd = RFU_TCMD_HOST_START;
   rfu_test_spi_cmd(&ev);
   node1 = rfu_get_node_id();
   host1 = rfu_get_host_devid();
   rfu_con_leave(&net, 1);

   check("Lockstep RFU consoles produce non-zero distinct rfu_node_id",
         node0 != 0 && node1 != 0 && node0 != node1);
   check("Lockstep RFU consoles produce non-zero distinct host devid",
         host0 != 0 && host1 != 0 && host0 != host1);
   check("Lockstep devid test zero breaches", net.breaches == 0);
   rfu_net_close_all(&net);

   /* Case B: rfu_reset() called before WAKE_TOPOLOGY, then topology delivered */
   rfu_net_init_bus(&net, 2, 2);
   rfu_net_open_all(&net);

   main_read_savestate(init_buf);
   rfu_con_enter(&net, 0);
   rfu_reset();
   rfu_con_leave(&net, 0);

   main_read_savestate(init_buf);
   rfu_con_enter(&net, 1);
   rfu_reset();
   rfu_con_leave(&net, 1);

   rfu_net_run_frame(&net, NULL, 0, NET_ORDER_LOWEST, false);
   rfu_con_enter(&net, 0);
   rfu_test_handshake();
   memset(&ev, 0, sizeof(ev));
   ev.cmd = RFU_TCMD_HOST_START;
   rfu_test_spi_cmd(&ev);
   node0 = rfu_get_node_id();
   host0 = rfu_get_host_devid();
   rfu_con_leave(&net, 0);

   rfu_con_enter(&net, 1);
   rfu_test_handshake();
   memset(&ev, 0, sizeof(ev));
   ev.cmd = RFU_TCMD_HOST_START;
   rfu_test_spi_cmd(&ev);
   node1 = rfu_get_node_id();
   host1 = rfu_get_host_devid();
   rfu_con_leave(&net, 1);

   check("Pre-topology lockstep reset yields distinct rfu_node_id and host devid",
         node0 != 0 && node1 != 0 && node0 != node1 &&
         host0 != 0 && host1 != 0 && host0 != host1);
   rfu_net_close_all(&net);

   /* Case C: new_devid() avoids colliding with active peer_bcst host devid */
   rfu_net_init_bus(&net, 2, 2);
   rfu_net_open_all(&net);
   rfu_net_run_frame(&net, NULL, 0, NET_ORDER_LOWEST, false);
   main_read_savestate(init_buf);
   rfu_con_enter(&net, 0);
   rfu_reset();
   rfu_test_handshake();
   memset(&ev, 0, sizeof(ev));
   ev.cmd = RFU_TCMD_HOST_START;
   rfu_test_spi_cmd(&ev);
   host0 = rfu_get_host_devid();
   rfu_con_leave(&net, 0);
   rfu_net_close_all(&net);

   rfu_net_init_bus(&net, 2, 2);
   rfu_net_open_all(&net);
   rfu_net_run_frame(&net, NULL, 0, NET_ORDER_LOWEST, false);
   main_read_savestate(init_buf);
   rfu_con_enter(&net, 0);
   rfu_reset();
   rfu_test_handshake();
   rfu_con_leave(&net, 0);
   {
      uint8_t bcst[40];
      memset(bcst, 0, sizeof(bcst));
      bcst[0] = 0x52u; bcst[1] = 0x46u; bcst[2] = 0x55u; bcst[3] = 0x32u;
      bcst[8] = (uint8_t)(host0 >> 8);
      bcst[9] = (uint8_t)(host0 & 0xFFu);
      bcst[12] = 0u; bcst[13] = 0u;
      bcst[14] = (uint8_t)(host0 >> 8);
      bcst[15] = (uint8_t)(host0 & 0xFFu);
      net_enqueue_inbox(&net.slots[0], LINK_GBA_FRAME_SPAN + 500ULL, 1u,
            bcst, sizeof(bcst));
   }
   rfu_net_run_frame(&net, NULL, 0, NET_ORDER_LOWEST, false);
   main_read_savestate(init_buf);
   rfu_con_enter(&net, 0);
   memset(&ev, 0, sizeof(ev));
   ev.cmd = RFU_TCMD_HOST_START;
   rfu_test_spi_cmd(&ev);
   host1 = rfu_get_host_devid();
   rfu_con_leave(&net, 0);
   check("HOST_START avoids colliding with discovered peer_bcst host devid",
         host0 != 0 && host1 != 0 && host1 != host0);
   rfu_net_close_all(&net);
}

static void test_rfu2_full_session_exchange(void)
{
   static struct rfu_net_bus bus_low;
   static struct rfu_net_bus bus_rev;
   static u8 init_buf[GBA_STATE_MEM_SIZE];
   u16 host_devid_pass[2] = {0, 0};
   u16 cli_devid_pass[2] = {0, 0};
   u32 host_rx_pass[2][4];
   u32 cli_rx_pass[2][5];
   int pass;

   state_boot_rom();
   gba_save_state(init_buf);
   state_shutdown_rom();

   for (pass = 0; pass < 2; pass++)
   {
      struct rfu_net_bus *net = (pass == 0) ? &bus_low : &bus_rev;
      enum net_step_order ord = (pass == 0) ?
         NET_ORDER_LOWEST : NET_ORDER_REVERSED;
      struct rfu_net_event ev[8];
      unsigned i;
      u16 hdev;
      u16 cdev;
      bool saw_bcast = false, saw_creq = false, saw_cack = false;
      bool saw_hsend = false, saw_csend = false, saw_cack_pkt = false, saw_disc = false;
      uint64_t bcast_stamp = 0, bcast_land = 0;

      memset(host_rx_pass[pass], 0, sizeof(host_rx_pass[pass]));
      memset(cli_rx_pass[pass], 0, sizeof(cli_rx_pass[pass]));

      rfu_net_init_bus(net, 2, 2);
      net->echo_to_sender = true;
      rfu_net_open_all(net);

      /* Frame 0: identical seed -> rfu_reset + handshake (while in RESET,
       * Frame 0 publishes LINK_GBA_FRAME_SPAN safe horizon). */
      main_read_savestate(init_buf);
      rfu_con_enter(net, 0);
      rfu_reset();
      rfu_con_leave(net, 0);
      main_read_savestate(init_buf);
      rfu_con_enter(net, 1);
      rfu_reset();
      rfu_con_leave(net, 1);

      memset(ev, 0, sizeof(ev));
      ev[0].console = 0; ev[0].tick = 100ULL; ev[0].kind = 0;
      ev[1].console = 1; ev[1].tick = 100ULL; ev[1].kind = 0;
      rfu_net_run_frame(net, ev, 2, ord, false);

      /* Frame 1: Host BCST_DATA + HOST_START; frame_update emits BROADCAST */
      memset(ev, 0, sizeof(ev));
      ev[0].console = 0; ev[0].tick = LINK_GBA_FRAME_SPAN + 1000ULL;
      ev[0].kind = 1; ev[0].cmd = RFU_TCMD_BCST_DATA; ev[0].plen = 6;
      ev[0].params[0] = 0x11223344u;
      ev[0].params[1] = 0x55667788u;
      ev[0].params[2] = 0x99AABBCCu;
      ev[0].params[3] = 0xDDEEFF00u;
      ev[0].params[4] = 0x12345678u;
      ev[0].params[5] = 0x9ABCDEF0u;

      ev[1].console = 0; ev[1].tick = LINK_GBA_FRAME_SPAN + 2000ULL;
      ev[1].kind = 1; ev[1].cmd = RFU_TCMD_HOST_START; ev[1].plen = 0;
      rfu_net_run_frame(net, ev, 2, ord, true);

      rfu_con_enter(net, 0);
      hdev = rfu_get_host_devid();
      rfu_con_leave(net, 0);
      host_devid_pass[pass] = hdev;

      /* Frame 2: Client BCRD_START -> BCRD_FETCH -> CONNECT (defer send!) -> ISCONNECTED -> CONCOMPL */
      memset(ev, 0, sizeof(ev));
      ev[0].console = 1; ev[0].tick = 2ULL * LINK_GBA_FRAME_SPAN + 10000ULL;
      ev[0].kind = 1; ev[0].cmd = RFU_TCMD_BCRD_START;
      ev[1].console = 1; ev[1].tick = 2ULL * LINK_GBA_FRAME_SPAN + 11000ULL;
      ev[1].kind = 1; ev[1].cmd = RFU_TCMD_BCRD_FETCH;
      ev[2].console = 1; ev[2].tick = 2ULL * LINK_GBA_FRAME_SPAN + 12000ULL;
      ev[2].kind = 1; ev[2].cmd = RFU_TCMD_CONNECT; ev[2].plen = 1;
      ev[2].params[0] = hdev;
      ev[2].check_pending_send = true;
      ev[3].console = 1; ev[3].tick = 2ULL * LINK_GBA_FRAME_SPAN + 30000ULL;
      ev[3].kind = 1; ev[3].cmd = RFU_TCMD_ISCONNECTED;
      ev[4].console = 1; ev[4].tick = 2ULL * LINK_GBA_FRAME_SPAN + 31000ULL;
      ev[4].kind = 1; ev[4].cmd = RFU_TCMD_CONCOMPL;
      rfu_net_run_frame(net, ev, 5, ord, false);

      check("CONNECT queued pending send instead of calling send_msg in rfu_transfer",
            ev[2].got_pending_send);
      check("BCRD_FETCH returned host_devid + 6 broadcast words",
            ev[1].resp_len == 7 &&
            ev[1].resp[0] == hdev &&
            ev[1].resp[1] == 0x11223344u &&
            ev[1].resp[6] == 0x9ABCDEF0u);

      rfu_con_enter(net, 1);
      cdev = rfu_get_client_devid();
      check("Client connected with matching host_devid and valid ISCONNECTED/CONCOMPL",
            rfu_get_state() == RFU_TSTATE_CLIENT &&
            cdev != 0 &&
            rfu_get_client_host_devid() == hdev &&
            ev[3].resp_len == 1 && ev[3].resp[0] == cdev &&
            ev[4].resp_len == 1 && ev[4].resp[0] == cdev);
      rfu_con_leave(net, 1);
      cli_devid_pass[pass] = cdev;

      /* Frame 3: HOST_SEND (SEND_DATAW) -> client RECV_DATA -> CLIENT_SEND (SEND_DATA without halt!) -> host RECV_DATA */
      memset(ev, 0, sizeof(ev));
      ev[0].console = 0; ev[0].tick = 3ULL * LINK_GBA_FRAME_SPAN + 5000ULL;
      ev[0].kind = 1; ev[0].cmd = RFU_TCMD_SEND_DATAW; ev[0].plen = 4;
      ev[0].params[0] = 12u;
      ev[0].params[1] = 0xDEADBEEFu;
      ev[0].params[2] = 0xCAFEBABEu;
      ev[0].params[3] = 0x12345678u;
      ev[0].check_pending_send = true;
      ev[1].console = 1; ev[1].tick = 3ULL * LINK_GBA_FRAME_SPAN + 30000ULL;
      ev[1].kind = 1; ev[1].cmd = RFU_TCMD_RECV_DATA;
      ev[2].console = 1; ev[2].tick = 3ULL * LINK_GBA_FRAME_SPAN + 40000ULL;
      ev[2].kind = 1; ev[2].cmd = RFU_TCMD_SEND_DATA; ev[2].plen = 3;
      ev[2].params[0] = (8u << 8);
      ev[2].params[1] = 0xAABBCCDDu;
      ev[2].params[2] = 0x55667788u;
      ev[2].check_pending_send = true;
      ev[2].skip_consume_halt = true; /* Verify rfu_update flushes even without halt */
      ev[3].console = 0; ev[3].tick = 3ULL * LINK_GBA_FRAME_SPAN + 80000ULL;
      ev[3].kind = 1; ev[3].cmd = RFU_TCMD_RECV_DATA;
      rfu_net_run_frame(net, ev, 4, ord, false);

      check("SEND_DATA without halt keeps rfu_next_event()==0 until rfu_update flushes",
            ev[2].got_pending_send);
      check("Client RECV_DATA received exact 12-byte host payload",
            ev[1].resp_len == 4 &&
            ev[1].resp[0] == 12u &&
            ev[1].resp[1] == 0xDEADBEEFu &&
            ev[1].resp[2] == 0xCAFEBABEu &&
            ev[1].resp[3] == 0x12345678u);
      check("Host RECV_DATA received exact 8-byte client payload",
            ev[3].resp_len == 3 &&
            ev[3].resp[0] == (8u << 8) &&
            ev[3].resp[1] == 0xAABBCCDDu &&
            ev[3].resp[2] == 0x55667788u);

      for (i = 0; i < 4; i++)
         cli_rx_pass[pass][i] = ev[1].resp[i];
      for (i = 0; i < 3; i++)
         host_rx_pass[pass][i] = ev[3].resp[i];

      /* Frame 4: Client DISCONNECT */
      memset(ev, 0, sizeof(ev));
      ev[0].console = 1; ev[0].tick = 4ULL * LINK_GBA_FRAME_SPAN + 5000ULL;
      ev[0].kind = 1; ev[0].cmd = RFU_TCMD_DISCONNECT;
      rfu_net_run_frame(net, ev, 1, ord, false);

      rfu_con_enter(net, 1);
      check("Client returned to IDLE after DISCONNECT",
            rfu_get_state() == RFU_TSTATE_IDLE);
      rfu_con_leave(net, 1);

      /* Inspect RFU2 wire headers and air-cycle delivery */
      for (i = 0; i < net->wire_count; i++)
      {
         const struct net_sent_rec *w = &net->wire_log[i];
         u32 magic, ptype, hword;
         u16 src_d, dst_d;
         if (w->len < 16u)
            continue;
         magic = rfu_test_be32(w->data + 0);
         ptype = rfu_test_be32(w->data + 4);
         src_d = rfu_test_be16(w->data + 8);
         dst_d = rfu_test_be16(w->data + 10);
         hword = rfu_test_be32(w->data + 12);
         if (magic != RFU_TEST_MAGIC_RFU2)
            net->breaches++;
         if (w->to != RETRO_LINK_BROADCAST)
            net->breaches++;
         if (ptype == 0u && w->len == 40u && src_d == hdev && dst_d == 0u && hword == hdev)
         {
            saw_bcast = true;
            bcast_stamp = w->stamp;
            bcast_land = 2ULL * LINK_GBA_FRAME_SPAN + RFU_TEST_AIR_CYCLES;
         }
         else if (ptype == 1u && w->len == 16u && dst_d == hdev && hword == hdev)
            saw_creq = true;
         else if (ptype == 2u && w->len == 16u && src_d == hdev && (hword & 0xFFFFu) == cdev)
            saw_cack = true;
         else if (ptype == 5u && w->len == 108u && src_d == hdev && dst_d == 0u && hword == 12u)
            saw_hsend = true;
         else if (ptype == 6u && w->len == 108u && src_d == cdev && dst_d == hdev)
            saw_csend = true;
         else if (ptype == 7u && w->len == 16u && src_d == cdev && dst_d == hdev)
            saw_cack_pkt = true;
         else if (ptype == 4u && w->len == 16u && src_d == cdev && dst_d == hdev)
            saw_disc = true;
      }

      check("RFU2 wire emitted all 16B/40B/108B headers cleanly",
            saw_bcast && saw_creq && saw_cack && saw_hsend && saw_csend &&
            saw_cack_pkt && saw_disc);
      check("RFU2 broadcast stamped with RFU_AIR_CYCLES=4096 at frame 2 start",
            bcast_stamp == bcast_land);
      if (net->breaches)
         printf("  [full_session] last_breach=%s (breaches=%u)\n",
                net->last_breach ? net->last_breach : "none", net->breaches);
      check("RFU2 full session zero breaches", net->breaches == 0);
      rfu_net_close_all(net);
   }

   check("RFU2 lowest vs reversed step order matches devids & payloads",
         host_devid_pass[0] == host_devid_pass[1] &&
         cli_devid_pass[0] == cli_devid_pass[1] &&
         memcmp(cli_rx_pass[0], cli_rx_pass[1], sizeof(cli_rx_pass[0])) == 0 &&
         memcmp(host_rx_pass[0], host_rx_pass[1], sizeof(host_rx_pass[0])) == 0);
   check("RFU2 lowest vs reversed step order produces identical wire logs",
         bus_low.wire_count == bus_rev.wire_count);
   {
      unsigned i, j;
      static struct net_sent_rec sa[NET_MAX_WIRE];
      static struct net_sent_rec sb[NET_MAX_WIRE];
      bool match = (bus_low.wire_count == bus_rev.wire_count);
      if (match)
      {
         memcpy(sa, bus_low.wire_log, bus_low.wire_count * sizeof(sa[0]));
         memcpy(sb, bus_rev.wire_log, bus_rev.wire_count * sizeof(sb[0]));
         for (i = 0; i < bus_low.wire_count; i++)
            for (j = i + 1; j < bus_low.wire_count; j++)
            {
               if (cmp_wire_rec(&sa[j], &sa[i]) < 0)
               {
                  struct net_sent_rec t = sa[i]; sa[i] = sa[j]; sa[j] = t;
               }
               if (cmp_wire_rec(&sb[j], &sb[i]) < 0)
               {
                  struct net_sent_rec t = sb[i]; sb[i] = sb[j]; sb[j] = t;
               }
            }
         for (i = 0; i < bus_low.wire_count; i++)
            if (cmp_wire_rec(&sa[i], &sb[i]) != 0)
               match = false;
      }
      check("RFU2 canonical sorted wire logs match identically", match);
   }
}

static void test_rfu2_survives_third_console_renumber(void)
{
   static struct rfu_net_bus net;
   struct rfu_net_event ev[8];
   u16 hdev;

   /* 3 slots initialized; console 2 starts uncabled (2P active: seats 0, 1) */
   rfu_net_init_bus(&net, 3, 2);
   rfu_net_open_all(&net);

   /* Frame 0: handshake on consoles 0 & 1 */
   memset(ev, 0, sizeof(ev));
   ev[0].console = 0; ev[0].tick = 100ULL; ev[0].kind = 0;
   ev[1].console = 1; ev[1].tick = 100ULL; ev[1].kind = 0;
   rfu_net_run_frame(&net, ev, 2, NET_ORDER_LOWEST, false);

   /* Frame 1: Host BCST_DATA + HOST_START */
   memset(ev, 0, sizeof(ev));
   ev[0].console = 0; ev[0].tick = LINK_GBA_FRAME_SPAN + 1000ULL;
   ev[0].kind = 1; ev[0].cmd = RFU_TCMD_BCST_DATA; ev[0].plen = 6;
   ev[0].params[0] = 0xCAFE0001u;
   ev[1].console = 0; ev[1].tick = LINK_GBA_FRAME_SPAN + 2000ULL;
   ev[1].kind = 1; ev[1].cmd = RFU_TCMD_HOST_START;
   rfu_net_run_frame(&net, ev, 2, NET_ORDER_LOWEST, true);

   rfu_con_enter(&net, 0);
   hdev = rfu_get_host_devid();
   rfu_con_leave(&net, 0);

   /* Frame 2: Client connects */
   memset(ev, 0, sizeof(ev));
   ev[0].console = 1; ev[0].tick = 2ULL * LINK_GBA_FRAME_SPAN + 10000ULL;
   ev[0].kind = 1; ev[0].cmd = RFU_TCMD_BCRD_START;
   ev[1].console = 1; ev[1].tick = 2ULL * LINK_GBA_FRAME_SPAN + 11000ULL;
   ev[1].kind = 1; ev[1].cmd = RFU_TCMD_BCRD_FETCH;
   ev[2].console = 1; ev[2].tick = 2ULL * LINK_GBA_FRAME_SPAN + 12000ULL;
   ev[2].kind = 1; ev[2].cmd = RFU_TCMD_CONNECT; ev[2].plen = 1;
   ev[2].params[0] = hdev;
   rfu_net_run_frame(&net, ev, 3, NET_ORDER_LOWEST, false);

   /* Frame 3: Join 3rd console shifting seats (0, 1) -> (1, 2) with peers = 3 */
   net.slots[0].self_id = 1; net.slots[0].peers = 3;
   net.slots[0].pending_wake = RETRO_LINK_WAKE_TOPOLOGY;
   net.slots[1].self_id = 2; net.slots[1].peers = 3;
   net.slots[1].pending_wake = RETRO_LINK_WAKE_TOPOLOGY;
   net.slots[2].cabled = true; net.slots[2].self_id = 0; net.slots[2].peers = 3;
   net.slots[2].pending_wake = RETRO_LINK_WAKE_TOPOLOGY;

   /* Console 2 does handshake, while Host (con 0 -> seat 1) & Client (con 1 -> seat 2) exchange data */
   memset(ev, 0, sizeof(ev));
   ev[0].console = 2; ev[0].tick = 3ULL * LINK_GBA_FRAME_SPAN + 100ULL;
   ev[0].kind = 0;
   ev[1].console = 0; ev[1].tick = 3ULL * LINK_GBA_FRAME_SPAN + 5000ULL;
   ev[1].kind = 1; ev[1].cmd = RFU_TCMD_SEND_DATA; ev[1].plen = 2;
   ev[1].params[0] = 4u;
   ev[1].params[1] = 0xABCD1234u;
   ev[2].console = 1; ev[2].tick = 3ULL * LINK_GBA_FRAME_SPAN + 20000ULL;
   ev[2].kind = 1; ev[2].cmd = RFU_TCMD_RECV_DATA;
   ev[3].console = 1; ev[3].tick = 3ULL * LINK_GBA_FRAME_SPAN + 25000ULL;
   ev[3].kind = 1; ev[3].cmd = RFU_TCMD_SEND_DATA; ev[3].plen = 2;
   ev[3].params[0] = (4u << 8);
   ev[3].params[1] = 0x5678EF01u;
   ev[4].console = 0; ev[4].tick = 3ULL * LINK_GBA_FRAME_SPAN + 45000ULL;
   ev[4].kind = 1; ev[4].cmd = RFU_TCMD_RECV_DATA;
   rfu_net_run_frame(&net, ev, 5, NET_ORDER_LOWEST, false);

   rfu_con_enter(&net, 0);
   check("3rd-console renumber preserves host state & updates seat=1, peers=3",
         rfu_get_state() == RFU_TSTATE_HOST &&
         rfu_get_link_bus()->self_id == 1 &&
         rfu_get_link_bus()->peers == 3u);
   rfu_con_leave(&net, 0);

   rfu_con_enter(&net, 1);
   check("3rd-console renumber preserves client state & updates seat=2, peers=3",
         rfu_get_state() == RFU_TSTATE_CLIENT &&
         rfu_get_link_bus()->self_id == 2 &&
         rfu_get_link_bus()->peers == 3u);
   rfu_con_leave(&net, 1);

   rfu_con_enter(&net, 2);
   check("3rd bystander console stays IDLE without disrupting session",
         rfu_get_state() == RFU_TSTATE_IDLE);
   rfu_con_leave(&net, 2);

   check("Host & client exchanged packets cleanly after (0,1)->(1,2) renumber",
         ev[2].resp_len == 2 && ev[2].resp[0] == 4u && ev[2].resp[1] == 0xABCD1234u &&
         ev[4].resp_len == 2 && ev[4].resp[0] == (4u << 8) && ev[4].resp[1] == 0x5678EF01u);

   /* Also verify 3rd console leaving (peers=2) preserves session, and peers<2 disconnects */
   net.slots[2].cabled = false; net.slots[2].self_id = -1; net.slots[2].peers = 0;
   net.slots[0].self_id = 0; net.slots[0].peers = 2;
   net.slots[0].pending_wake = RETRO_LINK_WAKE_TOPOLOGY;
   net.slots[1].self_id = 1; net.slots[1].peers = 2;
   net.slots[1].pending_wake = RETRO_LINK_WAKE_TOPOLOGY;
   rfu_net_run_frame(&net, NULL, 0, NET_ORDER_LOWEST, false);

   rfu_con_enter(&net, 1);
   check("3rd-console leave (peers=2) still preserves active wireless session",
         rfu_get_state() == RFU_TSTATE_CLIENT);
   rfu_con_leave(&net, 1);

   /* Drop to peers=1 -> must disconnect via rfu_net_disconnect(-1) */
   net.slots[0].peers = 1; net.slots[0].pending_wake = RETRO_LINK_WAKE_TOPOLOGY;
   net.slots[1].peers = 1; net.slots[1].pending_wake = RETRO_LINK_WAKE_TOPOLOGY;
   rfu_net_run_frame(&net, NULL, 0, NET_ORDER_LOWEST, false);

   rfu_con_enter(&net, 1);
   check("peers < 2 disconnects client to RFU_STATE_IDLE",
         rfu_get_state() == RFU_TSTATE_IDLE);
   rfu_con_leave(&net, 1);
   rfu_con_enter(&net, 0);
   {
      struct rfu_net_event acc;
      memset(&acc, 0, sizeof(acc));
      acc.cmd = 0x1Au; /* RFU_CMD_HOST_ACCEPT */
      rfu_test_spi_cmd(&acc);
      check("peers < 2 clears host connected client slots",
            acc.resp_len == 0);
   }
   rfu_con_leave(&net, 0);
   if (net.breaches)
      printf("  [renumber] last_breach=%s (breaches=%u)\n",
             net.last_breach ? net.last_breach : "none", net.breaches);
   check("3rd-console renumber test zero breaches", net.breaches == 0);
   rfu_net_close_all(&net);
}

static void test_rfu2_release_disconnects(void)
{
   static struct rfu_net_bus net;
   struct rfu_net_event ev[4];
   u16 hdev;

   rfu_net_init_bus(&net, 2, 2);
   rfu_net_open_all(&net);

   memset(ev, 0, sizeof(ev));
   ev[0].console = 0; ev[0].tick = 100ULL; ev[0].kind = 0;
   ev[1].console = 1; ev[1].tick = 100ULL; ev[1].kind = 0;
   rfu_net_run_frame(&net, ev, 2, NET_ORDER_LOWEST, false);

   memset(ev, 0, sizeof(ev));
   ev[0].console = 0; ev[0].tick = LINK_GBA_FRAME_SPAN + 1000ULL;
   ev[0].kind = 1; ev[0].cmd = RFU_TCMD_HOST_START;
   rfu_net_run_frame(&net, ev, 1, NET_ORDER_LOWEST, true);

   rfu_con_enter(&net, 0);
   hdev = rfu_get_host_devid();
   rfu_con_leave(&net, 0);

   memset(ev, 0, sizeof(ev));
   ev[0].console = 1; ev[0].tick = 2ULL * LINK_GBA_FRAME_SPAN + 10000ULL;
   ev[0].kind = 1; ev[0].cmd = RFU_TCMD_CONNECT; ev[0].plen = 1;
   ev[0].params[0] = hdev;
   rfu_net_run_frame(&net, ev, 1, NET_ORDER_LOWEST, false);

   rfu_con_enter(&net, 1);
   check("Connected before WAKE_DETACHED", rfu_get_state() == RFU_TSTATE_CLIENT);
   rfu_con_leave(&net, 1);

   net.slots[0].detached = true;
   net.slots[1].detached = true;
   rfu_net_begin_frame(&net, NET_ORDER_LOWEST);
   rfu_net_end_frame(&net, NET_ORDER_LOWEST, false);

   rfu_con_enter(&net, 1);
   check("WAKE_DETACHED runs rfu_net_disconnect(-1) -> RFU_STATE_IDLE",
         rfu_get_state() == RFU_TSTATE_IDLE);
   rfu_con_leave(&net, 1);
   check("WAKE_DETACHED zero breaches", net.breaches == 0);
   rfu_net_close_all(&net);
}

static struct {
   unsigned count;
   u16 to[16];
   size_t len[16];
   u8 data[16][128];
} g_rfu1_cap;

static void rfu1_mock_send(int flags, const void *buf, size_t len, uint16_t client_id)
{
   (void)flags;
   if (g_rfu1_cap.count < 16u && len <= 128u)
   {
      unsigned idx = g_rfu1_cap.count++;
      g_rfu1_cap.to[idx] = client_id;
      g_rfu1_cap.len[idx] = len;
      if (len > 0 && buf)
         memcpy(g_rfu1_cap.data[idx], buf, len);
   }
}

static void rfu1_mock_poll(void) { }

static void test_rfu1_netpacket_unchanged(void)
{
   struct rfu_net_event ev;
   u16 hdev;
   u8 creq[16];
   unsigned i;
   bool saw_bcast = false, saw_cack = false, saw_hsend = false, saw_disc = false;

   memset(&g_rfu1_cap, 0, sizeof(g_rfu1_cap));
   lifecycle_reset_env("rfu", false);
   check("Boot Emerald for RFU1 netpacket test",
         lifecycle_boot("POKEMON EMER", "BPEE", false));
   check("rfu_link_is_attached() == false for RFU1", !rfu_link_is_attached());

   if (g_lc.netpacket_cb && g_lc.netpacket_cb->start)
   {
      g_lc.netpacket_cb->start(0, rfu1_mock_send, rfu1_mock_poll);
      if (g_lc.netpacket_cb->connected)
         g_lc.netpacket_cb->connected(1);
   }

   rfu_reset();
   rfu_test_handshake();

   memset(&ev, 0, sizeof(ev));
   ev.cmd = RFU_TCMD_BCST_DATA;
   ev.plen = 6;
   ev.params[0] = 0x11223344u;
   rfu_test_spi_cmd(&ev);

   memset(&ev, 0, sizeof(ev));
   ev.cmd = RFU_TCMD_HOST_START;
   rfu_test_spi_cmd(&ev);
   hdev = rfu_get_host_devid();
   rfu_frame_update(); /* emits RFU1 BROADCAST (36 bytes) */

   /* Inject RFU1 CONNECT_REQ from client_id=1 -> emits RFU1 CONNECT_ACK (16 bytes) */
   memset(creq, 0, sizeof(creq));
   creq[0] = 0x52u; creq[1] = 0x46u; creq[2] = 0x55u; creq[3] = 0x31u;
   creq[7] = 0x01u; /* NET_RFU_CONNECT_REQ */
   creq[10] = (u8)(hdev >> 8);
   creq[11] = (u8)(hdev & 0xFFu);
   if (g_lc.netpacket_cb && g_lc.netpacket_cb->receive)
      g_lc.netpacket_cb->receive(creq, sizeof(creq), 1);

   memset(&ev, 0, sizeof(ev));
   ev.cmd = RFU_TCMD_SEND_DATA;
   ev.plen = 2;
   ev.params[0] = 4u;
   ev.params[1] = 0x55667788u;
   rfu_test_spi_cmd(&ev);
   check("RFU1 does not arm rfu_consume_pending_send()",
         !rfu_consume_pending_send());

   memset(&ev, 0, sizeof(ev));
   ev.cmd = RFU_TCMD_DISCONNECT;
   ev.plen = 1;
   ev.params[0] = 1u;
   rfu_test_spi_cmd(&ev);

   for (i = 0; i < g_rfu1_cap.count; i++)
   {
      u32 magic = g_rfu1_cap.len[i] >= 12u ? rfu_test_be32(g_rfu1_cap.data[i]) : 0u;
      u32 ptype = g_rfu1_cap.len[i] >= 12u ? rfu_test_be32(g_rfu1_cap.data[i] + 4) : 0xFFu;
      if (magic == RFU_TEST_MAGIC_RFU1)
      {
         if (ptype == 0u && g_rfu1_cap.len[i] == 36u && g_rfu1_cap.to[i] == 0xFFFFu)
            saw_bcast = true;
         else if (ptype == 2u && g_rfu1_cap.len[i] == 16u && g_rfu1_cap.to[i] == 1u)
            saw_cack = true;
         else if (ptype == 5u && g_rfu1_cap.len[i] == 104u && g_rfu1_cap.to[i] == 1u)
            saw_hsend = true;
         else if (ptype == 4u && g_rfu1_cap.len[i] == 16u && g_rfu1_cap.to[i] == 1u)
            saw_disc = true;
      }
   }
   check("RFU1 netpacket_send still emits RFU1 (0x52465531) bcast/ack/data/disc",
         saw_bcast && saw_cack && saw_hsend && saw_disc);

   if (g_lc.netpacket_cb && g_lc.netpacket_cb->stop)
      g_lc.netpacket_cb->stop();
   lifecycle_shutdown();
}

static void rfu_test_run_all(void)
{
   test_rfu2_devid_uniqueness_lockstep();
   test_rfu2_full_session_exchange();
   test_rfu2_survives_third_console_renumber();
   test_rfu2_release_disconnects();
   test_rfu1_netpacket_unchanged();
}

/* =========================================================================
 * RFU compact BSON savestate tests (mode: rfu_state)
 * ========================================================================= */

static void rfu_state_save_console(struct rfu_net_bus *net, unsigned idx, u8 *buf)
{
   g_rfu_net = net;
   rfu_con_enter(net, idx);
   gba_save_state(buf);
   rfu_con_leave(net, idx);
}

static bool rfu_state_load_console(struct rfu_net_bus *net, unsigned idx, const u8 *buf)
{
   bool ok;
   g_rfu_net = net;
   rfu_con_enter(net, idx);
   ok = gba_load_state(buf);
   rfu_con_leave(net, idx);
   return ok;
}

static void rfu_state_snapshot_slots(const struct rfu_net_bus *net,
      struct net_slot *saved_slots)
{
   memcpy(saved_slots, net->slots, sizeof(net->slots));
}

static void rfu_state_restore_slots(struct rfu_net_bus *net,
      const struct net_slot *saved_slots)
{
   unsigned i;
   for (i = 0; i < net->num_consoles; i++)
   {
      bool cur_attached = net->slots[i].attached;
      net->slots[i]            = saved_slots[i];
      net->slots[i].attached   = cur_attached;
      net->slots[i].sent_count = 0;
   }
   net->wire_count = 0;
}

static bool rfu_wire_logs_equal(const struct rfu_net_bus *a,
      const struct rfu_net_bus *b)
{
   unsigned i;
   if (a->wire_count != b->wire_count)
      return false;
   for (i = 0; i < a->wire_count; i++)
   {
      if (a->wire_log[i].stamp != b->wire_log[i].stamp ||
          a->wire_log[i].from != b->wire_log[i].from ||
          a->wire_log[i].to != b->wire_log[i].to ||
          a->wire_log[i].len != b->wire_log[i].len ||
          memcmp(a->wire_log[i].data, b->wire_log[i].data, a->wire_log[i].len) != 0)
         return false;
   }
   return true;
}

static void rfu_test_pack_be16(u8 *p, u16 v)
{
   p[0] = (u8)(v >> 8);
   p[1] = (u8)(v & 0xFFu);
}

static void rfu_test_pack_be32(u8 *p, u32 v)
{
   p[0] = (u8)(v >> 24);
   p[1] = (u8)((v >> 16) & 0xFFu);
   p[2] = (u8)((v >> 8) & 0xFFu);
   p[3] = (u8)(v & 0xFFu);
}

static void test_rfu_state_run_3_frames(struct rfu_net_bus *net,
      uint64_t f_base, struct rfu_net_event out_ev[6])
{
   struct rfu_net_event ev[4];

   /* Frame +0: drain existing queued host & client packets, host broadcasts */
   memset(ev, 0, sizeof(ev));
   ev[0].console = 0; ev[0].tick = f_base + 5000ULL;
   ev[0].kind = 1; ev[0].cmd = RFU_TCMD_RECV_DATA;
   ev[1].console = 1; ev[1].tick = f_base + 5000ULL;
   ev[1].kind = 1; ev[1].cmd = RFU_TCMD_RECV_DATA;
   rfu_net_run_frame(net, ev, 2, NET_ORDER_LOWEST, true);
   out_ev[0] = ev[0];
   out_ev[1] = ev[1];

   /* Frame +1: Host SEND_DATAW -> Client RECV_DATA -> Client SEND_DATA -> Host RECV_DATA */
   memset(ev, 0, sizeof(ev));
   ev[0].console = 0; ev[0].tick = f_base + LINK_GBA_FRAME_SPAN + 4000ULL;
   ev[0].kind = 1; ev[0].cmd = RFU_TCMD_SEND_DATAW; ev[0].plen = 3;
   ev[0].params[0] = 8u;
   ev[0].params[1] = 0x11223344u;
   ev[0].params[2] = 0x55667788u;
   ev[1].console = 1; ev[1].tick = f_base + LINK_GBA_FRAME_SPAN + 20000ULL;
   ev[1].kind = 1; ev[1].cmd = RFU_TCMD_RECV_DATA;
   ev[2].console = 1; ev[2].tick = f_base + LINK_GBA_FRAME_SPAN + 25000ULL;
   ev[2].kind = 1; ev[2].cmd = RFU_TCMD_SEND_DATA; ev[2].plen = 3;
   ev[2].params[0] = (8u << 8);
   ev[2].params[1] = 0x99AABBCCu;
   ev[2].params[2] = 0xDDEEFF00u;
   ev[3].console = 0; ev[3].tick = f_base + LINK_GBA_FRAME_SPAN + 50000ULL;
   ev[3].kind = 1; ev[3].cmd = RFU_TCMD_RECV_DATA;
   rfu_net_run_frame(net, ev, 4, NET_ORDER_LOWEST, true);
   out_ev[2] = ev[1];
   out_ev[3] = ev[3];

   /* Frame +2: Client fetches broadcasts, second host->client packet */
   memset(ev, 0, sizeof(ev));
   ev[0].console = 1; ev[0].tick = f_base + 2ULL * LINK_GBA_FRAME_SPAN + 2000ULL;
   ev[0].kind = 1; ev[0].cmd = RFU_TCMD_BCRD_FETCH;
   ev[1].console = 0; ev[1].tick = f_base + 2ULL * LINK_GBA_FRAME_SPAN + 6000ULL;
   ev[1].kind = 1; ev[1].cmd = RFU_TCMD_SEND_DATA; ev[1].plen = 2;
   ev[1].params[0] = 4u;
   ev[1].params[1] = 0xCAFEBABEu;
   ev[2].console = 1; ev[2].tick = f_base + 2ULL * LINK_GBA_FRAME_SPAN + 25000ULL;
   ev[2].kind = 1; ev[2].cmd = RFU_TCMD_RECV_DATA;
   rfu_net_run_frame(net, ev, 3, NET_ORDER_LOWEST, true);
   out_ev[4] = ev[0];
   out_ev[5] = ev[2];
}

static void test_rfu_state_mid_exchange_roundtrip(void)
{
   static struct rfu_net_bus net;
   static struct rfu_net_bus ref_trace;
   static struct net_slot saved_slots[NET_MAX_CONSOLES];
   static u8 init_buf[GBA_STATE_MEM_SIZE];
   static u8 st0[GBA_STATE_MEM_SIZE];
   static u8 st1[GBA_STATE_MEM_SIZE];
   static u8 st_mid[GBA_STATE_MEM_SIZE];
   struct rfu_net_event ev[8];
   struct rfu_net_event orig_ev[6];
   struct rfu_net_event reload_ev[6];
   u16 hdev;
   u16 orig_hdev[2], orig_cdev[2], orig_node[2];
   u32 orig_state[2], orig_comstate[2];
   u32 docsize;
   const u8 *zpad;
   unsigned i;
   bool match;

   state_boot_rom();
   gba_save_state(init_buf);

   rfu_net_init_bus(&net, 2, 2);
   net.echo_to_sender = true;
   rfu_net_open_all(&net);

   /* Frame 0: identical seed -> rfu_reset + handshake */
   main_read_savestate(init_buf);
   rfu_con_enter(&net, 0);
   rfu_reset();
   rfu_con_leave(&net, 0);
   main_read_savestate(init_buf);
   rfu_con_enter(&net, 1);
   rfu_reset();
   rfu_con_leave(&net, 1);

   memset(ev, 0, sizeof(ev));
   ev[0].console = 0; ev[0].tick = 100ULL; ev[0].kind = 0;
   ev[1].console = 1; ev[1].tick = 100ULL; ev[1].kind = 0;
   rfu_net_run_frame(&net, ev, 2, NET_ORDER_LOWEST, false);

   /* Frame 1: Host BCST_DATA + HOST_START; frame_update emits BROADCAST */
   memset(ev, 0, sizeof(ev));
   ev[0].console = 0; ev[0].tick = LINK_GBA_FRAME_SPAN + 1000ULL;
   ev[0].kind = 1; ev[0].cmd = RFU_TCMD_BCST_DATA; ev[0].plen = 6;
   ev[0].params[0] = 0x10203040u;
   ev[0].params[1] = 0x50607080u;
   ev[0].params[2] = 0x90A0B0C0u;
   ev[0].params[3] = 0xD0E0F001u;
   ev[0].params[4] = 0x13579BDFu;
   ev[0].params[5] = 0x2468ACE0u;
   ev[1].console = 0; ev[1].tick = LINK_GBA_FRAME_SPAN + 2000ULL;
   ev[1].kind = 1; ev[1].cmd = RFU_TCMD_HOST_START;
   rfu_net_run_frame(&net, ev, 2, NET_ORDER_LOWEST, true);

   rfu_con_enter(&net, 0);
   hdev = rfu_get_host_devid();
   rfu_con_leave(&net, 0);

   /* Frame 2: Client connects */
   memset(ev, 0, sizeof(ev));
   ev[0].console = 1; ev[0].tick = 2ULL * LINK_GBA_FRAME_SPAN + 10000ULL;
   ev[0].kind = 1; ev[0].cmd = RFU_TCMD_BCRD_START;
   ev[1].console = 1; ev[1].tick = 2ULL * LINK_GBA_FRAME_SPAN + 11000ULL;
   ev[1].kind = 1; ev[1].cmd = RFU_TCMD_BCRD_FETCH;
   ev[2].console = 1; ev[2].tick = 2ULL * LINK_GBA_FRAME_SPAN + 12000ULL;
   ev[2].kind = 1; ev[2].cmd = RFU_TCMD_CONNECT; ev[2].plen = 1;
   ev[2].params[0] = hdev;
   rfu_net_run_frame(&net, ev, 3, NET_ORDER_LOWEST, false);

   /* Frame 3: Queue unread host->client & client->host packets, plus late in-flight messages */
   memset(ev, 0, sizeof(ev));
   ev[0].console = 0; ev[0].tick = 3ULL * LINK_GBA_FRAME_SPAN + 5000ULL;
   ev[0].kind = 1; ev[0].cmd = RFU_TCMD_SEND_DATA; ev[0].plen = 3;
   ev[0].params[0] = 8u;
   ev[0].params[1] = 0xABCD0001u;
   ev[0].params[2] = 0xABCD0002u;
   ev[1].console = 1; ev[1].tick = 3ULL * LINK_GBA_FRAME_SPAN + 6000ULL;
   ev[1].kind = 1; ev[1].cmd = RFU_TCMD_SEND_DATA; ev[1].plen = 2;
   ev[1].params[0] = (4u << 8);
   ev[1].params[1] = 0xDCBA9876u;
   /* Late sends at frame_end - 2000 land inside Frame 4 (4096 air cycles) */
   ev[2].console = 0; ev[2].tick = 4ULL * LINK_GBA_FRAME_SPAN - 2000ULL;
   ev[2].kind = 1; ev[2].cmd = RFU_TCMD_SEND_DATA; ev[2].plen = 2;
   ev[2].params[0] = 4u;
   ev[2].params[1] = 0x0F0E0D0Cu;
   ev[3].console = 1; ev[3].tick = 4ULL * LINK_GBA_FRAME_SPAN - 1500ULL;
   ev[3].kind = 1; ev[3].cmd = RFU_TCMD_SEND_DATA; ev[3].plen = 2;
   ev[3].params[0] = (4u << 8);
   ev[3].params[1] = 0x1A2B3C4Du;
   rfu_net_run_frame(&net, ev, 4, NET_ORDER_LOWEST, false);

   /* Also emit an overshoot held send at Frame 3 edge so bus.held[] is active at save */
   rfu_net_begin_frame(&net, NET_ORDER_LOWEST);
   rfu_con_enter(&net, 0);
   rfu_update((unsigned)(LINK_GBA_FRAME_SPAN + 20ULL));
   {
      struct rfu_net_event ov;
      memset(&ov, 0, sizeof(ov));
      ov.cmd = RFU_TCMD_SEND_DATA;
      ov.plen = 2;
      ov.params[0] = 4u;
      ov.params[1] = 0x77778888u;
      rfu_test_spi_cmd(&ov);
      rfu_update(0);
   }
   rfu_con_leave(&net, 0);
   rfu_con_enter(&net, 1);
   rfu_update((unsigned)LINK_GBA_FRAME_SPAN);
   rfu_con_leave(&net, 1);
   rfu_net_end_frame(&net, NET_ORDER_LOWEST, true);

   rfu_con_enter(&net, 0);
   check("Host has held send at frame edge before save",
         rfu_get_link_bus()->held_count >= 1u);
   rfu_con_leave(&net, 0);

   /* Direct headroom check, mid-command WAITDAT, bus.queue[], & pending_tx roundtrip */
   {
      struct rfu_net_event cmd_ev;
      static struct rfu_net_bus qnet;
      u8 ack_pkt[16];
      u32 ack_word;

      rfu_con_enter(&net, 0);
      check("rfu_write_savestate returns 0 when max_bytes too small",
            rfu_write_savestate(st_mid, 8u) == 0u);
      rfu_con_leave(&net, 0);

      /* Test mid-command WAITDAT (3 of 6 BCST_DATA words sent) + pending_tx + bus.queue[] */
      rfu_net_init_bus(&qnet, 2, 2);
      rfu_net_open_all(&qnet);
      rfu_con_enter(&qnet, 0);
      rfu_reset();
      rfu_test_handshake();
      memset(&cmd_ev, 0, sizeof(cmd_ev));
      cmd_ev.cmd = RFU_TCMD_HOST_START;
      rfu_test_spi_cmd(&cmd_ev);
      rfu_con_leave(&qnet, 0);

      /* Queue a bus.queue[] entry via frame start advance */
      rfu_test_pack_be32(ack_pkt + 0, RFU_TEST_MAGIC_RFU2);
      rfu_test_pack_be32(ack_pkt + 4, 7u);
      rfu_test_pack_be16(ack_pkt + 8, 0x3333u);
      rfu_test_pack_be16(ack_pkt + 10, 0x1111u);
      rfu_test_pack_be32(ack_pkt + 12, 0u);
      net_enqueue_inbox(&qnet.slots[0], 2000ULL, 1u, ack_pkt, sizeof(ack_pkt));

      rfu_net_begin_frame(&qnet, NET_ORDER_LOWEST);
      rfu_con_enter(&qnet, 1);
      rfu_update(100u);
      rfu_con_leave(&qnet, 1);
      rfu_con_enter(&qnet, 0);
      rfu_update(100u);

      /* Send first 3 words of BCST_DATA (plen=6) to park in WAITDAT */
      rfu_transfer(0x99660616u);
      rfu_transfer(0x01020304u);
      rfu_transfer(0x05060708u);
      rfu_transfer(0x090A0B0Cu);
      check("Mid-frame parked in WAITDAT with queued bus msg",
            rfu_get_comstate() == 3u /* RFU_COMSTATE_WAITDAT */ &&
            rfu_get_link_bus()->queue_count == 1u);
      rfu_con_leave(&qnet, 0);

      rfu_state_save_console(&qnet, 0, st_mid);
      rfu_con_enter(&qnet, 0);
      rfu_update((unsigned)(LINK_GBA_FRAME_SPAN - 100u));
      rfu_con_leave(&qnet, 0);
      rfu_con_enter(&qnet, 1);
      rfu_update((unsigned)(LINK_GBA_FRAME_SPAN - 100u));
      rfu_con_leave(&qnet, 1);
      rfu_net_end_frame(&qnet, NET_ORDER_LOWEST, false);

      rfu_con_enter(&qnet, 0);
      rfu_reset();
      rfu_con_leave(&qnet, 0);

      check("Mid-WAITDAT & bus.queue[] state loads cleanly",
            rfu_state_load_console(&qnet, 0, st_mid));
      rfu_con_enter(&qnet, 0);
      check("Mid-WAITDAT & bus.queue[] restored exact comstate and queue_count",
            rfu_get_comstate() == 3u &&
            rfu_get_link_bus()->queue_count == 1u);
      rfu_transfer(0x0D0E0F10u);
      rfu_transfer(0x11121314u);
      rfu_transfer(0x15161718u);
      ack_word = rfu_transfer(0x80000000u);
      check("Resumed WAITDAT completed BCST_DATA cleanly",
            ack_word == 0x99660096u);
      rfu_con_leave(&qnet, 0);
      rfu_net_close_all(&qnet);
   }

   /* Save both consoles' 416 KiB savestates */
   rfu_state_save_console(&net, 0, st0);
   rfu_state_save_console(&net, 1, st1);
   rfu_state_snapshot_slots(&net, saved_slots);

   docsize = bson_read_u32(st0);
   zpad = bson_find_key(st0, "zpadding");
   check("RFU savestate docsize == GBA_STATE_MEM_SIZE",
         docsize == GBA_STATE_MEM_SIZE);
   check("RFU savestate zpadding > 0, rfu-state present, link-sio absent",
         bson_contains_key(st0, "zpadding", BSON_TYPE_BIN) &&
         zpad != NULL && bson_read_u32(zpad) > 0 &&
         bson_contains_key(st0, "rfu-state", BSON_TYPE_BIN) &&
         bson_find_key(st0, "link-sio") == NULL);

   /* Run 3 frames forward */
   net.wire_count = 0;
   net.slots[0].sent_count = 0;
   net.slots[1].sent_count = 0;
   test_rfu_state_run_3_frames(&net, 5ULL * LINK_GBA_FRAME_SPAN, orig_ev);
   ref_trace = net;

   for (i = 0; i < 2; i++)
   {
      rfu_con_enter(&net, i);
      orig_state[i] = rfu_get_state();
      orig_comstate[i] = rfu_get_comstate();
      orig_node[i] = rfu_get_node_id();
      orig_hdev[i] = rfu_get_host_devid();
      orig_cdev[i] = rfu_get_client_devid();
      rfu_con_leave(&net, i);
   }

   check("Original 3-frame RFU run delivered queued & held packets with 0 breaches",
         orig_ev[0].resp_len == 2u && orig_ev[1].resp_len == 3u &&
         orig_ev[2].resp_len == 2u && orig_ev[3].resp_len == 2u &&
         orig_ev[4].resp_len == 7u && orig_ev[5].resp_len == 2u &&
         net.breaches == 0);

   /* Load both saved states and re-run the exact 3 frames */
   rfu_state_restore_slots(&net, saved_slots);
   check("Load saved RFU state console 0 and 1 succeeds",
         rfu_state_load_console(&net, 0, st0) &&
         rfu_state_load_console(&net, 1, st1));

   test_rfu_state_run_3_frames(&net, 5ULL * LINK_GBA_FRAME_SPAN, reload_ev);

   match = true;
   for (i = 0; i < 6; i++)
   {
      if (orig_ev[i].resp_len != reload_ev[i].resp_len ||
          memcmp(orig_ev[i].resp, reload_ev[i].resp, sizeof(orig_ev[i].resp)) != 0)
         match = false;
   }
   for (i = 0; i < 2; i++)
   {
      rfu_con_enter(&net, i);
      if (rfu_get_state() != orig_state[i] ||
          rfu_get_comstate() != orig_comstate[i] ||
          rfu_get_node_id() != orig_node[i] ||
          rfu_get_host_devid() != orig_hdev[i] ||
          rfu_get_client_devid() != orig_cdev[i])
         match = false;
      rfu_con_leave(&net, i);
   }

   check("RFU post-load 3-frame run matches packet delivery & rfu_state identically",
         match);
   check("RFU post-load 3-frame run matches wire logs identically",
         rfu_wire_logs_equal(&net, &ref_trace));
   check("RFU mid-exchange roundtrip zero breaches", net.breaches == 0);

   rfu_net_close_all(&net);
   state_shutdown_rom();
}

static void rfu_push_bus_bcast(struct net_slot *slot, uint64_t tick,
      unsigned from, u16 devid, u32 seed)
{
   u8 pkt[40];
   u32 i;
   rfu_test_pack_be32(pkt + 0, RFU_TEST_MAGIC_RFU2);
   rfu_test_pack_be32(pkt + 4, 0u); /* NET_RFU_BROADCAST */
   rfu_test_pack_be16(pkt + 8, devid);
   rfu_test_pack_be16(pkt + 10, 0u);
   rfu_test_pack_be32(pkt + 12, devid);
   for (i = 0; i < 6u; i++)
      rfu_test_pack_be32(pkt + 16 + i * 4, seed + i * 0x01010101u);
   net_enqueue_inbox(slot, tick, from, pkt, sizeof(pkt));
}

static void rfu_push_bus_client_pkt(struct net_slot *slot, uint64_t tick,
      unsigned from, u16 cdev, u16 hdev, u32 clnum, const u8 *payload, u8 plen)
{
   u8 pkt[108];
   memset(pkt, 0, sizeof(pkt));
   rfu_test_pack_be32(pkt + 0, RFU_TEST_MAGIC_RFU2);
   rfu_test_pack_be32(pkt + 4, 6u); /* NET_RFU_CLIENT_SEND */
   rfu_test_pack_be16(pkt + 8, cdev);
   rfu_test_pack_be16(pkt + 10, hdev);
   rfu_test_pack_be32(pkt + 12, ((u32)plen << 24) | (clnum << 16) | cdev);
   memcpy(pkt + 16, payload, plen);
   net_enqueue_inbox(slot, tick, from, pkt, sizeof(pkt));
}

static void rfu_push_bus_host_pkt(struct net_slot *slot, uint64_t tick,
      unsigned from, u16 hdev, const u8 *payload, u8 plen)
{
   u8 pkt[108];
   memset(pkt, 0, sizeof(pkt));
   rfu_test_pack_be32(pkt + 0, RFU_TEST_MAGIC_RFU2);
   rfu_test_pack_be32(pkt + 4, 5u); /* NET_RFU_HOST_SEND */
   rfu_test_pack_be16(pkt + 8, hdev);
   rfu_test_pack_be16(pkt + 10, 0u);
   rfu_test_pack_be32(pkt + 12, (u32)plen);
   memcpy(pkt + 16, payload, plen);
   net_enqueue_inbox(slot, tick, from, pkt, sizeof(pkt));
}

static void test_rfu_state_worst_case_fits_budget(void)
{
   static struct rfu_net_bus net;
   static u8 host_buf[GBA_STATE_MEM_SIZE];
   static u8 cli_buf[GBA_STATE_MEM_SIZE];
   struct rfu_net_event ev;
   u16 hdev;
   u16 cdev[4];
   u32 slot_idx;
   u32 pkt_idx;
   u32 b;
   u8 pat[92];
   const u8 *zpad;
   const u8 *rfu_bin;
   bool host_ok, cli_ok;

   state_boot_rom();

   /* 1. Host worst-case: 4 host client queues (32 x 16 B) + 32 peer_bcst + 32 queued 108B msgs */
   rfu_net_init_bus(&net, 2, 2);
   rfu_net_open_all(&net);

   rfu_con_enter(&net, 0);
   rfu_reset();
   rfu_test_handshake();
   memset(&ev, 0, sizeof(ev));
   ev.cmd = RFU_TCMD_HOST_START;
   rfu_test_spi_cmd(&ev);
   hdev = rfu_get_host_devid();
   rfu_con_leave(&net, 0);

   /* Connect 4 clients via RFU2 CONNECT_REQ */
   for (slot_idx = 0; slot_idx < 4u; slot_idx++)
   {
      u8 req[16];
      rfu_test_pack_be32(req + 0, RFU_TEST_MAGIC_RFU2);
      rfu_test_pack_be32(req + 4, 1u); /* CONNECT_REQ */
      rfu_test_pack_be16(req + 8, (u16)(0x1001u + slot_idx));
      rfu_test_pack_be16(req + 10, hdev);
      rfu_test_pack_be32(req + 12, hdev);
      net_enqueue_inbox(&net.slots[0], 1000ULL + slot_idx * 10ULL, 1u, req, sizeof(req));
   }
   rfu_net_run_frame(&net, NULL, 0, NET_ORDER_LOWEST, false);

   for (slot_idx = 0; slot_idx < 4u; slot_idx++)
   {
      cdev[slot_idx] = 0;
      for (b = 0; b < net.wire_count; b++)
      {
         const struct net_sent_rec *w = &net.wire_log[b];
         if (w->len == 16u && rfu_test_be32(w->data + 4) == 2u &&
             rfu_test_be16(w->data + 10) == (u16)(0x1001u + slot_idx))
         {
            cdev[slot_idx] = (u16)(rfu_test_be32(w->data + 12) & 0xFFFFu);
            break;
         }
      }
   }
   check("Worst-case host connected all 4 client slots",
         cdev[0] && cdev[1] && cdev[2] && cdev[3]);

   /* Fill all 32 peer_bcst entries + all 4 x 32 x 16B host client queues across 3 frames */
   {
      uint64_t f_t = LINK_GBA_FRAME_SPAN;
      for (b = 0; b < 32u; b++)
         rfu_push_bus_bcast(&net.slots[0], f_t + 100ULL + b, 1u,
               (u16)(0x3000u + b), 0xA0000000u + (b << 16));
      for (slot_idx = 0; slot_idx < 4u; slot_idx++)
      {
         for (pkt_idx = 0; pkt_idx < 16u; pkt_idx++)
         {
            for (b = 0; b < 16u; b++)
               pat[b] = (u8)((slot_idx * 37u + pkt_idx * 13u + b) & 0xFFu);
            if (pkt_idx == 0 && pat[2] == 0 && pat[3] == 0)
               pat[2] = 0xAAu;
            rfu_push_bus_client_pkt(&net.slots[0], f_t + 5000ULL + pkt_idx * 16u + slot_idx,
                  1u, cdev[slot_idx], hdev, slot_idx, pat, 16u);
         }
      }
      rfu_net_run_frame(&net, NULL, 0, NET_ORDER_LOWEST, false);

      f_t = 2ULL * LINK_GBA_FRAME_SPAN;
      for (slot_idx = 0; slot_idx < 4u; slot_idx++)
      {
         for (pkt_idx = 16u; pkt_idx < 32u; pkt_idx++)
         {
            for (b = 0; b < 16u; b++)
               pat[b] = (u8)((slot_idx * 37u + pkt_idx * 13u + b) & 0xFFu);
            if (pat[2] == 0)
               pat[2] = 0x55u;
            rfu_push_bus_client_pkt(&net.slots[0], f_t + 5000ULL + pkt_idx * 16u + slot_idx,
                  1u, cdev[slot_idx], hdev, slot_idx, pat, 16u);
         }
      }
      rfu_net_run_frame(&net, NULL, 0, NET_ORDER_LOWEST, false);
   }

   /* Frame 3 mid-frame: drain 32 queued 108-byte link messages into bus.queue[] before save */
   rfu_net_begin_frame(&net, NET_ORDER_LOWEST);
   {
      uint64_t f3 = 3ULL * LINK_GBA_FRAME_SPAN;
      for (b = 0; b < 32u; b++)
      {
         memset(pat, (int)(0x80u + b), 16u);
         rfu_push_bus_client_pkt(&net.slots[0], f3 + 2000ULL + b,
               1u, cdev[0], hdev, 0u, pat, 16u);
      }
      /* Advance console 1 ahead by 4096 so console 0 gets grant=f3+4096 at rfu_update(10) */
      rfu_con_enter(&net, 1);
      rfu_update(8192u);
      rfu_con_leave(&net, 1);
      rfu_con_enter(&net, 0);
      rfu_update(100u);
      check("Host worst-case has 32 queued 108B msgs before save",
            rfu_get_link_bus()->queue_count == 32u);
      rfu_con_leave(&net, 0);
   }

   rfu_state_save_console(&net, 0, host_buf);
   zpad = bson_find_key(host_buf, "zpadding");
   rfu_bin = bson_find_key(host_buf, "rfu-state");
   check("Host worst-case savestate fits GBA_STATE_MEM_SIZE with zpadding > 0",
         bson_read_u32(host_buf) == GBA_STATE_MEM_SIZE &&
         zpad != NULL && bson_read_u32(zpad) > 0 &&
         rfu_bin != NULL);

   /* Finish frame cleanly then verify lossless restore & full drain of all 4 x 32 x 16B packets */
   rfu_con_enter(&net, 0);
   rfu_update((unsigned)(LINK_GBA_FRAME_SPAN - 100u));
   rfu_con_leave(&net, 0);
   rfu_con_enter(&net, 1);
   rfu_update((unsigned)(LINK_GBA_FRAME_SPAN - 8192u));
   rfu_con_leave(&net, 1);
   rfu_net_end_frame(&net, NET_ORDER_LOWEST, false);

   rfu_con_enter(&net, 0);
   rfu_reset();
   rfu_con_leave(&net, 0);

   host_ok = rfu_state_load_console(&net, 0, host_buf);
   rfu_con_enter(&net, 0);
   check("Host worst-case load restores 32 queued 108B msgs & 4 clients",
         host_ok && rfu_get_link_bus()->queue_count == 32u &&
         rfu_get_host_devid() == hdev);
   {
      bool pkts_ok = true;
      for (pkt_idx = 0; pkt_idx < 32u; pkt_idx++)
      {
         struct rfu_net_event rev;
         memset(&rev, 0, sizeof(rev));
         rev.cmd = RFU_TCMD_RECV_DATA;
         if (!rfu_test_spi_cmd(&rev) || rev.resp_len != 17u)
         {
            pkts_ok = false;
            break;
         }
         for (slot_idx = 0; slot_idx < 4u; slot_idx++)
         {
            if (((rev.resp[0] >> (8 + slot_idx * 5)) & 0x1Fu) != 16u)
               pkts_ok = false;
            for (b = 0; b < 16u; b++)
            {
               u8 got = (u8)(rev.resp[1 + slot_idx * 4 + (b / 4u)] >> (8u * (b & 3u)));
               u8 exp = (u8)((slot_idx * 37u + pkt_idx * 13u + b) & 0xFFu);
               if (pkt_idx == 0 && b == 2u && ((slot_idx * 37u + 2u) & 0xFFu) == 0 &&
                   ((slot_idx * 37u + 3u) & 0xFFu) == 0)
                  exp = 0xAAu;
               if (pkt_idx >= 16u && b == 2u &&
                   ((slot_idx * 37u + pkt_idx * 13u + 2u) & 0xFFu) == 0)
                  exp = 0x55u;
               if (got != exp)
                  pkts_ok = false;
            }
         }
      }
      check("Host worst-case round-trips all 4 x 32 x 16B client packets losslessly",
            pkts_ok);
   }
   rfu_con_leave(&net, 0);
   rfu_net_close_all(&net);

   /* 2. Client worst-case: 32 x 92 B client packets + 32 peer_bcst + 32 queued 108B msgs */
   rfu_net_init_bus(&net, 2, 2);
   rfu_net_open_all(&net);

   rfu_con_enter(&net, 0);
   rfu_reset();
   rfu_test_handshake();
   memset(&ev, 0, sizeof(ev));
   ev.cmd = RFU_TCMD_HOST_START;
   rfu_test_spi_cmd(&ev);
   hdev = rfu_get_host_devid();
   rfu_con_leave(&net, 0);

   rfu_con_enter(&net, 1);
   rfu_reset();
   rfu_test_handshake();
   rfu_con_leave(&net, 1);

   rfu_push_bus_bcast(&net.slots[1], 1000ULL, 0u, hdev, 0x11112222u);
   rfu_net_run_frame(&net, NULL, 0, NET_ORDER_LOWEST, false);

   memset(&ev, 0, sizeof(ev));
   ev.console = 1; ev.tick = LINK_GBA_FRAME_SPAN + 5000ULL;
   ev.kind = 1; ev.cmd = RFU_TCMD_CONNECT; ev.plen = 1; ev.params[0] = hdev;
   rfu_net_run_frame(&net, &ev, 1, NET_ORDER_LOWEST, false);

   {
      uint64_t f2 = 2ULL * LINK_GBA_FRAME_SPAN;
      for (b = 0; b < 32u; b++)
         rfu_push_bus_bcast(&net.slots[1], f2 + 100ULL + b, 0u,
               (u16)(0x4000u + b), 0xB0000000u + b);
      for (pkt_idx = 0; pkt_idx < 32u; pkt_idx++)
      {
         for (b = 0; b < 92u; b++)
            pat[b] = (u8)((pkt_idx * 29u + b * 7u + 1u) & 0xFFu);
         rfu_push_bus_host_pkt(&net.slots[1], f2 + 5000ULL + pkt_idx * 16u,
               0u, hdev, pat, 92u);
      }
      rfu_net_run_frame(&net, NULL, 0, NET_ORDER_LOWEST, false);
   }

   {
      uint64_t f3 = 3ULL * LINK_GBA_FRAME_SPAN;
      for (b = 0; b < 32u; b++)
      {
         memset(pat, (int)(0x40u + b), 92u);
         rfu_push_bus_host_pkt(&net.slots[1], f3 + 2000ULL + b,
               0u, hdev, pat, 92u);
      }
      rfu_net_begin_frame(&net, NET_ORDER_LOWEST);
      rfu_con_enter(&net, 0);
      rfu_update(100u);
      rfu_con_leave(&net, 0);
      rfu_con_enter(&net, 1);
      rfu_update(100u);
      check("Client worst-case has 32 queued 108B msgs before save",
            rfu_get_link_bus()->queue_count == 32u);
      rfu_con_leave(&net, 1);
   }

   rfu_state_save_console(&net, 1, cli_buf);
   zpad = bson_find_key(cli_buf, "zpadding");
   rfu_bin = bson_find_key(cli_buf, "rfu-state");
   check("Client worst-case savestate fits GBA_STATE_MEM_SIZE with zpadding > 0",
         bson_read_u32(cli_buf) == GBA_STATE_MEM_SIZE &&
         zpad != NULL && bson_read_u32(zpad) > 0 &&
         rfu_bin != NULL);

   rfu_con_enter(&net, 1);
   rfu_update((unsigned)(LINK_GBA_FRAME_SPAN - 100u));
   rfu_con_leave(&net, 1);
   rfu_con_enter(&net, 0);
   rfu_update((unsigned)(LINK_GBA_FRAME_SPAN - 100u));
   rfu_con_leave(&net, 0);
   rfu_net_end_frame(&net, NET_ORDER_LOWEST, false);

   rfu_con_enter(&net, 1);
   rfu_reset();
   rfu_con_leave(&net, 1);

   cli_ok = rfu_state_load_console(&net, 1, cli_buf);
   rfu_con_enter(&net, 1);
   check("Client worst-case load restores 32 queued 108B msgs & host_devid",
         cli_ok && rfu_get_link_bus()->queue_count == 32u &&
         rfu_get_client_host_devid() == hdev);
   {
      bool pkts_ok = true;
      for (pkt_idx = 0; pkt_idx < 32u; pkt_idx++)
      {
         struct rfu_net_event rev;
         memset(&rev, 0, sizeof(rev));
         rev.cmd = RFU_TCMD_RECV_DATA;
         if (!rfu_test_spi_cmd(&rev) || rev.resp_len != 24u || rev.resp[0] != 92u)
         {
            pkts_ok = false;
            break;
         }
         for (b = 0; b < 92u; b++)
         {
            u8 got = (u8)(rev.resp[1 + (b / 4u)] >> (8u * (b & 3u)));
            u8 exp = (u8)((pkt_idx * 29u + b * 7u + 1u) & 0xFFu);
            if (got != exp)
               pkts_ok = false;
         }
      }
      check("Client worst-case round-trips all 32 x 92B host packets losslessly",
            pkts_ok);
   }
   rfu_con_leave(&net, 1);
   rfu_net_close_all(&net);

   /* 3. Combined worst-case: verify both 4x32x16B host + 32x92B client + 32 bcst + 32x108B queue fit together */
   {
      static u8 comb_in[GBA_STATE_MEM_SIZE];
      static u8 comb_out[GBA_STATE_MEM_SIZE];
      const u8 *h_bin = bson_find_key(host_buf, "rfu-state");
      const u8 *c_bin = bson_find_key(cli_buf, "rfu-state");
      if (h_bin && c_bin)
      {
         /* Locate host_queues end, client_pkt_count, and tail in host_buf & cli_buf */
         u32 h_sz = bson_read_u32(h_bin);
         u32 c_sz = bson_read_u32(c_bin);
         const u8 *hp = h_bin + 5;
         const u8 *cp = c_bin + 5;
         u16 h_act = (u16)(hp[70] | ((u16)hp[71] << 8));
         u16 c_act = (u16)(cp[70] | ((u16)cp[71] << 8));
         unsigned h_txw = ((unsigned)hp[93] + 3u) >> 2;
         unsigned c_txw = ((unsigned)cp[93] + 3u) >> 2;
         unsigned h_pos;
         unsigned c_pos;
         unsigned c_cnt_off, c_end_off, h_cnt_off;
         unsigned new_sz;
         unsigned delta;
         u32 c_pkt_bytes;

         if (h_txw > 23u) h_txw = 23u;
         if (c_txw > 23u) c_txw = 23u;
         h_pos = 130u + ((unsigned)h_act + h_txw) * 4u;
         c_pos = 130u + ((unsigned)c_act + c_txw) * 4u;

         for (slot_idx = 0; slot_idx < 4u && h_pos + 15u <= h_sz; slot_idx++)
         {
            u8 pc = hp[h_pos + 14u];
            h_pos += 15u;
            for (pkt_idx = 0; pkt_idx < pc && h_pos < h_sz; pkt_idx++)
               h_pos += 1u + hp[h_pos];
         }
         h_cnt_off = h_pos;

         for (slot_idx = 0; slot_idx < 4u && c_pos + 15u <= c_sz; slot_idx++)
         {
            u8 pc = cp[c_pos + 14u];
            c_pos += 15u;
            for (pkt_idx = 0; pkt_idx < pc && c_pos < c_sz; pkt_idx++)
               c_pos += 1u + cp[c_pos];
         }
         c_cnt_off = c_pos;
         if (c_cnt_off < c_sz)
         {
            u8 cpc = cp[c_pos++];
            for (pkt_idx = 0; pkt_idx < cpc && c_pos + 2u <= c_sz; pkt_idx++)
            {
               u16 hl = (u16)(cp[c_pos] | ((u16)cp[c_pos + 1u] << 8));
               c_pos += 2u + hl;
            }
         }
         c_end_off = c_pos;
         c_pkt_bytes = c_end_off - c_cnt_off;

         if (h_cnt_off < h_sz && hp[h_cnt_off] == 0u && c_pkt_bytes > 1u)
         {
            const u8 *hz = bson_find_key(host_buf, "zpadding");
            u32 hz_sz = hz ? bson_read_u32(hz) : 0u;
            delta = c_pkt_bytes - 1u;
            new_sz = h_sz + delta;
            if (hz && hz_sz > delta)
            {
               size_t h_bin_off = (size_t)(h_bin - host_buf);
               size_t split_off = h_bin_off + 5u + h_cnt_off;
               size_t hz_off = (size_t)(hz - host_buf);
               size_t after_h_cnt = split_off + 1u;
               u8 *wp = comb_in;

               memcpy(wp, host_buf, split_off);
               wp += split_off;
               memcpy(wp, cp + c_cnt_off, c_pkt_bytes);
               wp += c_pkt_bytes;
               memcpy(wp, host_buf + after_h_cnt, hz_off + 5u - after_h_cnt);
               wp += (hz_off + 5u - after_h_cnt);
               /* Update rfu-state binary length and zpadding length */
               {
                  u8 *lp = &comb_in[h_bin_off];
                  u8 *zp = &comb_in[(size_t)(hz - host_buf) + delta];
                  u8 *dp = comb_in;
                  u32 new_z = hz_sz - delta;
                  memset(wp, 0, new_z);
                  wp += new_z;
                  *wp++ = 0u;
                  bson_write_u32(lp, new_sz);
                  bson_write_u32(zp, new_z);
                  bson_write_u32(dp, GBA_STATE_MEM_SIZE);
               }

               rfu_net_init_bus(&net, 1, 0);
               rfu_net_open_all(&net);
               check("Combined worst-case state loads cleanly",
                     rfu_state_load_console(&net, 0, comb_in));
               /* Enable continuous PSG audio and advance past wrap threshold to stress
                * sound ring-buf alongside worst-case rfu-state budget coordination. */
               write_memory16(0x04000084u, 0x0080u);
               write_memory16(0x04000080u, 0xFF77u);
               write_memory16(0x04000082u, 0x0002u);
               write_memory16(0x04000060u, 0x0000u);
               write_memory16(0x04000062u, 0xF080u);
               write_memory16(0x04000064u, 0x8700u);
               {
                  unsigned f;
                  for (f = 0; f < 4u; f++)
                  {
                     cpu_ticks += (u32)LINK_GBA_FRAME_SPAN;
                     render_gbc_sound();
                  }
               }
               rfu_state_save_console(&net, 0, comb_out);
               {
                  const u8 *cz = bson_find_key(comb_out, "zpadding");
                  const u8 *cr = bson_find_key(comb_out, "rfu-state");
                  u32 cr_sz = cr ? bson_read_u32(cr) : 0u;
                  check("Combined worst-case gba_save_state fits GBA_STATE_MEM_SIZE with zpadding > 0",
                        bson_read_u32(comb_out) == GBA_STATE_MEM_SIZE &&
                        cz != NULL && bson_read_u32(cz) > 0 &&
                        cr != NULL && cr_sz == new_sz &&
                        cr_sz < 16384u);
                  {
                     bool reloaded = rfu_state_load_console(&net, 0, comb_out);
                     unsigned qc = 0u;
                     rfu_con_enter(&net, 0);
                     qc = (unsigned)rfu_get_link_bus()->queue_count;
                     rfu_con_leave(&net, 0);
                     check("Combined worst-case re-loads losslessly",
                           reloaded && qc == 32u);
                  }
               }
               rfu_net_close_all(&net);
            }
         }
      }
   }

   state_shutdown_rom();
}

static void test_rfu_state_legacy_and_crafted(void)
{
   static struct rfu_net_bus net;
   static u8 legacy_buf[GBA_STATE_MEM_SIZE];
   static u8 base_buf[GBA_STATE_MEM_SIZE];
   static u8 bad_buf[GBA_STATE_MEM_SIZE];
   struct rfu_net_event ev;
   const retro_link_port_t *saved_handle;
   const u8 *bin_field;
   size_t off;
   u32 orig_len;
   u32 saved_state, saved_comstate;
   u16 saved_node_id, saved_hdev;
   uint64_t saved_now;
   u8 pat[16];

   state_boot_rom();

   /* 1. Save a legacy state with no "rfu-state" key */
   gba_save_state(legacy_buf);
   check("Legacy state has no rfu-state key",
         bson_find_key(legacy_buf, "rfu-state") == NULL);

   /* Attach RFU bus and build rich active state */
   rfu_net_init_bus(&net, 2, 2);
   rfu_net_open_all(&net);

   rfu_con_enter(&net, 0);
   rfu_reset();
   rfu_test_handshake();
   memset(&ev, 0, sizeof(ev));
   ev.cmd = RFU_TCMD_BCST_DATA; ev.plen = 6; ev.params[0] = 0x12345678u;
   rfu_test_spi_cmd(&ev);
   memset(&ev, 0, sizeof(ev));
   ev.cmd = RFU_TCMD_HOST_START;
   rfu_test_spi_cmd(&ev);
   rfu_con_leave(&net, 0);

   rfu_push_bus_bcast(&net.slots[0], 1000ULL, 1u, 0x2222u, 0x55667788u);
   rfu_net_run_frame(&net, NULL, 0, NET_ORDER_LOWEST, true);

   /* Also populate a queued link message on slot 0 and save base_buf for crafted tests */
   rfu_net_begin_frame(&net, NET_ORDER_LOWEST);
   memset(pat, 0xA5, sizeof(pat));
   rfu_push_bus_host_pkt(&net.slots[0], LINK_GBA_FRAME_SPAN + 2000ULL,
         1u, 0x2222u, pat, 16u);
   rfu_con_enter(&net, 1);
   rfu_update(8192u);
   rfu_con_leave(&net, 1);
   rfu_con_enter(&net, 0);
   rfu_update(100u);
   saved_handle = rfu_get_link_bus()->handle;
   check("Active RFU console before legacy load",
         rfu_link_is_attached() &&
         rfu_get_state() == RFU_TSTATE_HOST &&
         rfu_get_comstate() == RFU_TCOM_WAITCMD &&
         rfu_get_link_bus()->queue_count == 1u &&
         rfu_get_link_bus()->frame_edge_known);
   rfu_con_leave(&net, 0);

   rfu_state_save_console(&net, 0, base_buf);

   /* Finish frame so net slot state stays clean */
   rfu_con_enter(&net, 0);
   rfu_update((unsigned)(LINK_GBA_FRAME_SPAN - 100u));
   rfu_con_leave(&net, 0);
   rfu_con_enter(&net, 1);
   rfu_update((unsigned)(LINK_GBA_FRAME_SPAN - 8192u));
   rfu_con_leave(&net, 1);
   rfu_net_end_frame(&net, NET_ORDER_LOWEST, false);

   /* Load legacy state while attached */
   check("Legacy state without rfu-state loads cleanly",
         rfu_state_load_console(&net, 0, legacy_buf));

   rfu_con_enter(&net, 0);
   check("Legacy load preserves rfu_link_is_attached() and handle",
         rfu_link_is_attached() && rfu_get_link_bus()->handle == saved_handle);
   check("Legacy load resets RFU queues, edge, state, and broadcasts",
         rfu_get_state() == RFU_TSTATE_IDLE &&
         rfu_get_comstate() == RFU_TCOM_RESET &&
         rfu_get_link_bus()->now == 0ULL &&
         !rfu_get_link_bus()->frame_edge_known &&
         rfu_get_link_bus()->queue_count == 0u &&
         rfu_get_link_bus()->held_count == 0u);
   {
      struct rfu_net_event bfetch;
      rfu_test_handshake();
      memset(&bfetch, 0, sizeof(bfetch));
      bfetch.cmd = RFU_TCMD_BCRD_FETCH;
      check("Legacy load cleared peer broadcasts",
            rfu_test_spi_cmd(&bfetch) && bfetch.resp_len == 0u);
   }
   rfu_con_leave(&net, 0);

   /* 2. Restore base_buf as live sentinel, then test crafted blobs */
   check("Base state restores for crafted tests",
         rfu_state_load_console(&net, 0, base_buf));
   rfu_con_enter(&net, 0);
   saved_state = rfu_get_state();
   saved_comstate = rfu_get_comstate();
   saved_node_id = rfu_get_node_id();
   saved_hdev = rfu_get_host_devid();
   saved_now = rfu_get_link_bus()->now;
   rfu_con_leave(&net, 0);

   bin_field = bson_find_key(base_buf, "rfu-state");
   check("Base savestate contains rfu-state", bin_field != NULL);
   if (bin_field)
   {
      off = (size_t)(bin_field - base_buf);
      orig_len = bson_read_u32(bin_field);

      /* Check direct API NULL / absent / corrupt handling */
      check("rfu_check_savestate(NULL) returns false", !rfu_check_savestate(NULL));
      check("rfu_read_savestate(NULL) returns false", !rfu_read_savestate(NULL));
      check("rfu_check_savestate(legacy) returns true", rfu_check_savestate(legacy_buf));

      /* a) Version mismatch */
      memcpy(bad_buf, base_buf, sizeof(bad_buf));
      bad_buf[off + 5] = 99u;
      check("Crafted RFU version=99 rejected without mutating live state",
            !rfu_state_load_console(&net, 0, bad_buf) &&
            net.cons[0].rfu != NULL);
      rfu_con_enter(&net, 0);
      check("Crafted version=99 kept state/comstate/node/now identical",
            rfu_get_state() == saved_state &&
            rfu_get_comstate() == saved_comstate &&
            rfu_get_node_id() == saved_node_id &&
            rfu_get_host_devid() == saved_hdev &&
            rfu_get_link_bus()->now == saved_now);
      rfu_con_leave(&net, 0);

      /* b) Wrong BSON type */
      memcpy(bad_buf, base_buf, sizeof(bad_buf));
      bad_buf[off - 10u - 1u] = BSON_TYPE_INT32;
      check("Crafted wrong BSON type rejected",
            !rfu_state_load_console(&net, 0, bad_buf));

      /* c) Oversized BSON binary length past doclen */
      memcpy(bad_buf, base_buf, sizeof(bad_buf));
      {
         u8 *lp = &bad_buf[off];
         bson_write_u32(lp, 0x7FFFFFFFu);
      }
      check("Crafted oversized BSON binary length rejected",
            !rfu_state_load_console(&net, 0, bad_buf));

      /* d) Truncated binary length */
      memcpy(bad_buf, base_buf, sizeof(bad_buf));
      {
         u8 *lp = &bad_buf[off];
         bson_write_u32(lp, orig_len - 4u);
      }
      check("Crafted truncated binary length rejected",
            !rfu_state_load_console(&net, 0, bad_buf));

      /* e) Trailing garbage byte in binary payload */
      memcpy(bad_buf, base_buf, sizeof(bad_buf));
      {
         const u8 *zb = bson_find_key(bad_buf, "zpadding");
         u32 zlen = zb ? bson_read_u32(zb) : 0u;
         if (zb && zlen > 2u)
         {
            u8 *lp = &bad_buf[off];
            u8 *zp = &bad_buf[(size_t)(zb - bad_buf) + 1u];
            memmove(bad_buf + off + 5u + orig_len + 1u,
                    bad_buf + off + 5u + orig_len,
                    (size_t)(zb - bad_buf) + 5u - (off + 5u + orig_len));
            bad_buf[off + 5u + orig_len] = 0xEEu;
            bson_write_u32(lp, orig_len + 1u);
            bson_write_u32(zp, zlen - 1u);
            check("Crafted trailing byte in rfu-state rejected",
                  !rfu_state_load_console(&net, 0, bad_buf));
         }
      }

      /* f) Invalid comstate (offset 56..59) */
      memcpy(bad_buf, base_buf, sizeof(bad_buf));
      bad_buf[off + 5u + 56u] = 99u;
      check("Crafted invalid comstate=99 rejected",
            !rfu_state_load_console(&net, 0, bad_buf));

      /* g) Invalid state (offset 64..67) */
      memcpy(bad_buf, base_buf, sizeof(bad_buf));
      bad_buf[off + 5u + 64u] = 99u;
      check("Crafted invalid rfu_state=99 rejected",
            !rfu_state_load_console(&net, 0, bad_buf));

      /* h) Invalid bus.self_id (offset 33..36) and bus.peers (37..40) */
      memcpy(bad_buf, base_buf, sizeof(bad_buf));
      bad_buf[off + 5u + 33u] = 99u;
      check("Crafted bus.self_id=99 rejected",
            !rfu_state_load_console(&net, 0, bad_buf));
      memcpy(bad_buf, base_buf, sizeof(bad_buf));
      bad_buf[off + 5u + 37u] = 99u;
      check("Crafted bus.peers=99 rejected",
            !rfu_state_load_console(&net, 0, bad_buf));
      memcpy(bad_buf, base_buf, sizeof(bad_buf));
      bad_buf[off + 5u + 33u] = 2u;
      bad_buf[off + 5u + 37u] = 1u;
      check("Crafted bus.self_id >= bus.peers rejected",
            !rfu_state_load_console(&net, 0, bad_buf));

      /* i) Invalid active_len > 255 (offset 70..71) */
      memcpy(bad_buf, base_buf, sizeof(bad_buf));
      bad_buf[off + 5u + 70u] = 0u;
      bad_buf[off + 5u + 71u] = 1u; /* 256 */
      check("Crafted active_len=256 rejected",
            !rfu_state_load_console(&net, 0, bad_buf));

      /* j) Invalid tx_blen > 127 (offset 93) */
      memcpy(bad_buf, base_buf, sizeof(bad_buf));
      bad_buf[off + 5u + 93u] = 200u;
      check("Crafted tx_blen=200 rejected",
            !rfu_state_load_console(&net, 0, bad_buf));

      /* k) Invalid client.clnum >= 4 (offset 123..124) */
      memcpy(bad_buf, base_buf, sizeof(bad_buf));
      bad_buf[off + 5u + 123u] = 5u;
      check("Crafted client.clnum=5 rejected",
            !rfu_state_load_console(&net, 0, bad_buf));

      /* l) Invalid host client pkt_count > 32 (first client header at 130, pkt_count at +14) */
      memcpy(bad_buf, base_buf, sizeof(bad_buf));
      bad_buf[off + 5u + 130u + 14u] = 33u;
      check("Crafted host client pkt_count=33 rejected",
            !rfu_state_load_console(&net, 0, bad_buf));

      /* l2) Invalid client_pkt_count > 32 (after 4 empty 15-byte client headers = 130 + 60) */
      memcpy(bad_buf, base_buf, sizeof(bad_buf));
      bad_buf[off + 5u + 130u + 60u] = 33u;
      check("Crafted client_pkt_count=33 rejected",
            !rfu_state_load_console(&net, 0, bad_buf));

      /* l3) Invalid bcst_count > 32 and invalid bcst slot >= 32 (130 + 60 + 1) */
      memcpy(bad_buf, base_buf, sizeof(bad_buf));
      bad_buf[off + 5u + 130u + 60u + 1u] = 33u;
      check("Crafted bcst_count=33 rejected",
            !rfu_state_load_console(&net, 0, bad_buf));
      memcpy(bad_buf, base_buf, sizeof(bad_buf));
      bad_buf[off + 5u + 130u + 60u + 2u] = 32u;
      check("Crafted bcst slot=32 rejected",
            !rfu_state_load_console(&net, 0, bad_buf));

      /* l4) Invalid ptx_count > 16 (after 1 bcst entry = 130 + 60 + 1 + 1 + 28) */
      memcpy(bad_buf, base_buf, sizeof(bad_buf));
      bad_buf[off + 5u + 130u + 60u + 1u + 1u + 28u] = 17u;
      check("Crafted ptx_count=17 rejected",
            !rfu_state_load_console(&net, 0, bad_buf));

      /* m) Invalid link_bus queue_count inside rfu-state (queue header at orig_len - (4 + 14 + 108)) */
      if (orig_len >= 4u + 14u + 108u)
      {
         memcpy(bad_buf, base_buf, sizeof(bad_buf));
         /* queue_count is right before the single 108-byte + 14-byte queued msg */
         bad_buf[off + 5u + orig_len - (4u + 14u + 108u)] = 99u;
         check("Crafted rfu_bus queue_count=99 rejected",
               !rfu_state_load_console(&net, 0, bad_buf));
      }

      /* n) Mutually exclusive link-sio + rfu-state both present rejected */
      memcpy(bad_buf, base_buf, sizeof(bad_buf));
      {
         const u8 *zb = bson_find_key(bad_buf, "zpadding");
         u32 zlen = zb ? bson_read_u32(zb) : 0u;
         if (zb && zlen > 20u)
         {
            size_t zhdr = (size_t)(zb - bad_buf) - 10u; /* start of 0x05 "zpadding\0" */
            u8 *wp = bad_buf + zhdr;
            *wp++ = BSON_TYPE_INT32;
            memcpy(wp, "link-sio", 9u);
            wp += 9u;
            bson_write_u32(wp, 0u);
            *wp++ = BSON_TYPE_BIN;
            memcpy(wp, "zpadding", 9u);
            wp += 9u;
            {
               u32 nz = zlen - 14u;
               bson_write_u32(wp, nz);
               *wp++ = 0u;
               memset(wp, 0, nz);
               wp += nz;
               *wp++ = 0u;
            }
            check("Crafted state with both link-sio and rfu-state rejected",
                  !rfu_state_load_console(&net, 0, bad_buf));
         }
      }

      rfu_con_enter(&net, 0);
      check("All crafted rejections left live RFU state untouched",
            rfu_get_state() == saved_state &&
            rfu_get_comstate() == saved_comstate &&
            rfu_get_node_id() == saved_node_id &&
            rfu_get_host_devid() == saved_hdev &&
            rfu_get_link_bus()->now == saved_now);
      rfu_con_leave(&net, 0);
   }

   rfu_net_close_all(&net);
   state_shutdown_rom();
}

static void test_rfu_state_load_preserves_ioregs_and_resave(void)
{
   static struct rfu_net_bus net;
   static u8 orig_buf[GBA_STATE_MEM_SIZE];
   static u8 resaved_buf[GBA_STATE_MEM_SIZE];
   int prev_serial_mode = serial_mode;
   u16 rcnt_after;
   u16 siocnt_after;
   bool loaded;

   state_boot_rom();
   serial_mode = SERIAL_MODE_RFU;

   rfu_net_init_bus(&net, 2, 2);
   rfu_net_open_all(&net);

   rfu_con_enter(&net, 0);
   rfu_reset();
   rfu_test_handshake();
   write_ioreg(REG_RCNT, 0x0000u);
   write_ioreg(REG_SIOCNT, 0x5007u);
   rfu_con_leave(&net, 0);

   rfu_state_save_console(&net, 0, orig_buf);
   check("RFU state for resave test has rfu-state and no link-sio",
         bson_contains_key(orig_buf, "rfu-state", BSON_TYPE_BIN) &&
         bson_find_key(orig_buf, "link-sio") == NULL);

   rfu_con_enter(&net, 0);
   write_ioreg(REG_RCNT, 0x8000u);
   write_ioreg(REG_SIOCNT, 0x0000u);
   rfu_con_leave(&net, 0);

   loaded = rfu_state_load_console(&net, 0, orig_buf);
   rfu_con_enter(&net, 0);
   rcnt_after = read_ioreg(REG_RCNT);
   siocnt_after = read_ioreg(REG_SIOCNT);
   rfu_con_leave(&net, 0);
   check("Loading RFU state preserves REG_RCNT and REG_SIOCNT",
         loaded && rcnt_after == 0x0000u && siocnt_after == 0x5007u);

   rfu_state_save_console(&net, 0, resaved_buf);
   check("Immediate resave after loading RFU state is byte-identical",
         memcmp(orig_buf, resaved_buf, GBA_STATE_MEM_SIZE) == 0);

   rfu_net_close_all(&net);
   serial_mode = prev_serial_mode;
   state_shutdown_rom();
}

static void test_rfu_state_wrapped_ring_roundtrip(void)
{
   static struct rfu_net_bus net;
   static u8 st_buf[GBA_STATE_MEM_SIZE];
   struct rfu_net_event ev;
   u16 hdev;
   u16 cdev = 0;
   u8 req[16];
   u8 pat[16];
   unsigned i;
   bool order_ok = true;

   state_boot_rom();
   rfu_net_init_bus(&net, 2, 2);
   rfu_net_open_all(&net);

   rfu_con_enter(&net, 0);
   rfu_reset();
   rfu_test_handshake();
   memset(&ev, 0, sizeof(ev));
   ev.cmd = RFU_TCMD_HOST_START;
   rfu_test_spi_cmd(&ev);
   hdev = rfu_get_host_devid();
   rfu_con_leave(&net, 0);

   rfu_test_pack_be32(req + 0, RFU_TEST_MAGIC_RFU2);
   rfu_test_pack_be32(req + 4, 1u); /* CONNECT_REQ */
   rfu_test_pack_be16(req + 8, 0x1001u);
   rfu_test_pack_be16(req + 10, hdev);
   rfu_test_pack_be32(req + 12, hdev);
   net_enqueue_inbox(&net.slots[0], 1000ULL, 1u, req, sizeof(req));
   rfu_net_run_frame(&net, NULL, 0, NET_ORDER_LOWEST, false);

   for (i = 0; i < net.wire_count; i++)
   {
      const struct net_sent_rec *w = &net.wire_log[i];
      if (w->len == 16u && rfu_test_be32(w->data + 4) == 2u &&
          rfu_test_be16(w->data + 10) == 0x1001u)
      {
         cdev = (u16)(rfu_test_be32(w->data + 12) & 0xFFFFu);
         break;
      }
   }
   check("Wrapped ring test connected client slot 0", cdev != 0);

   /* Push 20 packets to host slot 0, read 18 (advancing qhead=18), then push 20 more
    * so the ring wraps across slot 31 -> slot 0 with 22 live packets. */
   for (i = 0; i < 20u; i++)
   {
      memset(pat, (int)(0x10u + i), 8u);
      rfu_push_bus_client_pkt(&net.slots[0], LINK_GBA_FRAME_SPAN + 1000ULL + i * 16u,
            1u, cdev, hdev, 0u, pat, 8u);
   }
   rfu_net_run_frame(&net, NULL, 0, NET_ORDER_LOWEST, false);

   rfu_con_enter(&net, 0);
   for (i = 0; i < 18u; i++)
   {
      memset(&ev, 0, sizeof(ev));
      ev.cmd = RFU_TCMD_RECV_DATA;
      rfu_test_spi_cmd(&ev);
   }
   rfu_con_leave(&net, 0);

   for (i = 20u; i < 40u; i++)
   {
      memset(pat, (int)(0x10u + i), 8u);
      rfu_push_bus_client_pkt(&net.slots[0], 2ULL * LINK_GBA_FRAME_SPAN + 1000ULL + i * 16u,
            1u, cdev, hdev, 0u, pat, 8u);
   }
   rfu_net_run_frame(&net, NULL, 0, NET_ORDER_LOWEST, false);

   rfu_state_save_console(&net, 0, st_buf);
   check("Wrapped ring savestate loads cleanly",
         rfu_state_load_console(&net, 0, st_buf));

   rfu_con_enter(&net, 0);
   for (i = 18u; i < 40u; i++)
   {
      u8 exp = (u8)(0x10u + i);
      memset(&ev, 0, sizeof(ev));
      ev.cmd = RFU_TCMD_RECV_DATA;
      if (!rfu_test_spi_cmd(&ev) || ev.resp_len != 3u ||
          ((ev.resp[0] >> 8) & 0x1Fu) != 8u ||
          (ev.resp[1] & 0xFFu) != exp ||
          ((ev.resp[2] >> 24) & 0xFFu) != exp)
         order_ok = false;
   }
   memset(&ev, 0, sizeof(ev));
   ev.cmd = RFU_TCMD_RECV_DATA;
   if (!rfu_test_spi_cmd(&ev) || ev.resp_len != 1u || ev.resp[0] != 0u)
      order_ok = false;
   rfu_con_leave(&net, 0);
   check("Wrapped ring savestate restores exact 22 live packets in FIFO order",
         order_ok);

   rfu_net_close_all(&net);
   state_shutdown_rom();
}

static void rfu_state_test_run_all(void)
{
   test_rfu_state_mid_exchange_roundtrip();
   test_rfu_state_worst_case_fits_budget();
   test_rfu_state_legacy_and_crafted();
   test_rfu_state_load_preserves_ioregs_and_resave();
   test_rfu_state_wrapped_ring_roundtrip();
}
