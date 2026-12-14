/* Link bus & GBA serial regression harness.
 * Usage: link_test <bus|bus_shared|serial_fix> */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libretro.h"
#include "link_bus.h"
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
static void core_audio_cb(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t core_audio_batch_cb(const int16_t *d, size_t f) { (void)d; return f; }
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
   else
      return 2;

   return fails != 0;
}
