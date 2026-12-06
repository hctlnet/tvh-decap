/*
 *  tvh-decap - stages that unpack one kind of stream into another
 *
 *  Copyright (C) 2026 L-S-D
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/*
 * udp-ts: the transport stream in the UDP datagrams of one IPv4 multicast
 * group and port - its packets straight in the datagram, after an RTP
 * header, or after a short header of the sender. Address: "a.b.c.d:port".
 */

#include "stage_util.h"
#include "ip_stats.h"
#include "ip_ts.h"

typedef struct udp_ts {
  uint32_t       addr;
  uint16_t       port;
  decap_out_cb_t out;
  void          *opaque;
  uint64_t       datagrams;     /* of its group */
  uint64_t       packets;       /* given */
  uint64_t       no_ts;         /* datagrams of its group without TS packets */
} udp_ts_t;

/* the probe: the IPv4 multicast groups of the IP input whose datagrams are
 * TS packets, found as "a.b.c.d:port". It has a table of its own, large
 * enough for the groups of a head end: a stream may have far more groups of
 * other kinds (radio, data, the RTCP of each RTP group) than a statistic
 * shows. It is bounded all the same - what a signal sends decides how many
 * groups there are: those beyond it are not looked at */

#define UDP_TS_PROBE_PACKETS 8  /* a group is told with as many datagrams, not before */
#define UDP_TS_GROUPS        2048
#define UDP_TS_SLOTS         (2 * UDP_TS_GROUPS)   /* a power of two */

typedef struct udp_ts_group {
  uint32_t       addr;
  uint16_t       port;
  uint8_t        used;
  uint8_t        told;
  ip_kind_t      kind;          /* what its first datagrams tell (ip_kind_take) */
  uint32_t       packets;
} udp_ts_group_t;

typedef struct udp_ts_probe {
  decap_found_cb_t found;
  void            *opaque;
  int              ngroups;
  udp_ts_group_t   g[UDP_TS_SLOTS];
} udp_ts_probe_t;

static void *
udp_ts_probe_open ( const decap_host_t *h, decap_found_cb_t found, void *opaque )
{
  udp_ts_probe_t *p = calloc(1, sizeof(*p));

  (void)h;
  if (p == NULL)
    return NULL;
  p->found = found;
  p->opaque = opaque;
  return p;
}

static void
udp_ts_probe_tell ( const udp_ts_probe_t *p, const udp_ts_group_t *g )
{
  decap_found_t f = { .flags = 0 };
  char address[32];

  decap_addr_format(address, sizeof(address), g->addr, g->port);
  f.address = address;
  f.label = address;
  f.info = NULL;
  p->found(p->opaque, &f);
}

/* the entry of a group, a new one if there is room; NULL: none */
static udp_ts_group_t *
udp_ts_probe_group ( udp_ts_probe_t *p, uint32_t addr, uint16_t port )
{
  uint32_t i = (addr * 2654435761u ^ port * 40503u) & (UDP_TS_SLOTS - 1);
  udp_ts_group_t *g;

  for (;; i = (i + 1) & (UDP_TS_SLOTS - 1)) {
    g = &p->g[i];
    if (!g->used)
      break;
    if (g->addr == addr && g->port == port)
      return g;
  }
  if (p->ngroups == UDP_TS_GROUPS)
    return NULL;
  p->ngroups++;
  g->used = 1;
  g->addr = addr;
  g->port = port;
  return g;
}

static void
udp_ts_probe_feed ( void *probe, const decap_unit_t *u )
{
  udp_ts_probe_t *p = probe;
  udp_ts_group_t *g;
  uint32_t addr;
  uint16_t port;
  size_t ulen;
  ip_flow_kind_t kind;
  const uint8_t *d = decap_udp_multicast(u->data, u->len, &addr, &port, &ulen);

  if (d == NULL || (g = udp_ts_probe_group(p, addr, port)) == NULL || g->told)
    return;
  /* the first datagrams of a group tell what it carries, by the rule of
   * the statistic (one that is cut or of another kind may come first, and a
   * single one that looks like RTP is no RTP group) */
  kind = ip_kind_take(&g->kind, NULL, d, ulen);
  g->packets++;
  if (g->packets < UDP_TS_PROBE_PACKETS || (kind != IP_FLOW_TS && kind != IP_FLOW_RTP_TS))
    return;
  g->told = 1;
  udp_ts_probe_tell(p, g);
}

static void
udp_ts_probe_close ( void *probe )
{
  free(probe);
}

static void *
udp_ts_open ( const decap_host_t *h, const char *address, decap_out_cb_t out, void *opaque )
{
  udp_ts_t *t = calloc(1, sizeof(*t));

  (void)h;
  if (t == NULL)
    return NULL;
  if (!decap_addr_group(address, &t->addr, &t->port)) {
    free(t);
    return NULL;
  }
  t->out = out;
  t->opaque = opaque;
  return t;
}

static void
udp_ts_feed ( void *inst, const decap_unit_t *u )
{
  udp_ts_t *t = inst;
  decap_unit_t o = { .stream = 0, .flags = 0 };
  size_t ulen;
  size_t off;
  int rtp_pt;
  const uint8_t *d = decap_udp_payload(u->data, u->len, t->addr, t->port, &ulen);

  if (d == NULL)
    return;
  t->datagrams++;
  if (!ip_ts_payload(d, ulen, &off, &rtp_pt)) {
    t->no_ts++;
    return;
  }
  o.data = d + off;
  o.len = ulen - off;
  t->packets += o.len / 188;
  t->out(t->opaque, &o);
}

/* datagrams of its group in, TS packets out; the datagrams without TS
 * packets in them */
static int
udp_ts_stats ( void *inst, decap_stats_t *st )
{
  const udp_ts_t *t = inst;

  st->in = t->datagrams;
  st->out = t->packets;
  st->lost = 0;
  st->errors = t->no_ts;
  st->resyncs = 0;
  return 0;
}

const decap_stage_t decap_stage_udp_ts = {
  DECAP_STAGE_HEAD("udp-ts", "TS in UDP", DECAP_IP, DECAP_TS),
  .probe_open  = udp_ts_probe_open,
  .probe_feed  = udp_ts_probe_feed,
  .probe_close = udp_ts_probe_close,
  .open        = udp_ts_open,
  .feed        = udp_ts_feed,
  .close       = free,
  .stats       = udp_ts_stats,
};
