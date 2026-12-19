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
 * rtp-av: H.264 video and Opus audio in RTP, on the ports of one IPv4
 * multicast group, as a transport stream with one service - the video as it
 * is, the audio as AAC-LC (rtp_av.h). The ports are not part of the address:
 * a programme has its picture and its sound on ports of their own, and what
 * each carries the stage sees from its packets. Address: "a.b.c.d"; the low
 * 16 bits of the group are the ID of the TS. The service is named as the
 * host says the mux calls the stream (an announcement beside it), else by
 * the group.
 */

#include "stage_util.h"
#include "rtp_av.h"
#include "opus_aac.h"

typedef struct rtp_av_stage {
  const decap_host_t *host;
  uint32_t       addr;
  rav_t         *rav;
  decap_out_cb_t out;
  void          *opaque;
  uint64_t       datagrams;     /* of its group */
  uint64_t       packets;       /* given */
} rtp_av_stage_t;

/* "a.b.c.d", an IPv4 multicast group (host byte order); 0: it is not that */
static int
rtp_av_addr ( const char *address, uint32_t *addr )
{
  unsigned a, b, c, d;
  char end;

  if (sscanf(address, "%u.%u.%u.%u%c", &a, &b, &c, &d, &end) != 4 ||
      a < 224 || a > 239 || b > 255 || c > 255 || d > 255)
    return 0;
  *addr = (a << 24) | (b << 16) | (c << 8) | d;
  return 1;
}

/* **************************************************************************
 * The probe: the groups with a port that is H.264 or Opus
 * *************************************************************************/

#define AV_PROBE_GROUPS 64

typedef struct av_group {
  uint32_t     addr;
  int          n;
  uint16_t     port[RAV_PORTS];
  rav_detect_t dt[RAV_PORTS];
  int          sure;          /* a port is certain */
  int          told;          /* ... and the probe said so */
} av_group_t;

typedef struct av_probe {
  decap_found_cb_t found;
  void            *opaque;
  int              n;
  av_group_t       g[AV_PROBE_GROUPS];
} av_probe_t;

static void *
rtp_av_probe_open ( const decap_host_t *h, decap_found_cb_t found, void *opaque )
{
  av_probe_t *p;

  (void)h;
  /* (built with a libavcodec without Opus: what it finds would not open) */
  if (!opus_aac_available() || (p = calloc(1, sizeof(*p))) == NULL)
    return NULL;
  p->found = found;
  p->opaque = opaque;
  return p;
}

static void
rtp_av_probe_tell ( const av_probe_t *p, const av_group_t *g )
{
  decap_found_t f = { .flags = 0 };
  char address[20];
  char info[256];

  decap_addr_format(address, sizeof(address), g->addr, -1);
  rav_detect_text(info, sizeof(info), g->dt, g->port, g->n);
  f.address = address;
  f.label = address;
  f.info = info;
  p->found(p->opaque, &f);
}

static void
rtp_av_probe_feed ( void *probe, const decap_unit_t *u )
{
  av_probe_t *p = probe;
  av_group_t *g = NULL;
  rtp_packet_t r;
  uint32_t addr;
  uint16_t port;
  size_t ulen;
  int i;
  const uint8_t *d = decap_udp_multicast(u->data, u->len, &addr, &port, &ulen);

  if (d == NULL || !rtp_parse(d, ulen, &r) || r.pt < 96)
    return;
  for (i = 0; i < p->n && g == NULL; i++)
    if (p->g[i].addr == addr)
      g = &p->g[i];
  if (g == NULL) {
    if (p->n == AV_PROBE_GROUPS)
      return;
    g = &p->g[p->n++];
    g->addr = addr;
  }
  for (i = 0; i < g->n; i++)
    if (g->port[i] == port)
      break;
  if (i == g->n) {
    if (g->n == RAV_PORTS)
      return;
    g->port[g->n++] = port;
  }
  if (g->dt[i].kind == RAV_NONE && rav_detect_feed(&g->dt[i], &r) != RAV_NONE) {
    g->sure = 1;
    if (!g->told) {
      g->told = 1;
      rtp_av_probe_tell(p, g);
    }
  }
}

/* at the end the line of each group once more: all its ports known by now */
static void
rtp_av_probe_close ( void *probe )
{
  av_probe_t *p = probe;
  int i;

  for (i = 0; i < p->n; i++)
    if (p->g[i].sure)
      rtp_av_probe_tell(p, &p->g[i]);
  free(p);
}

/* **************************************************************************
 * The stage
 * *************************************************************************/

static void
rtp_av_ts ( void *opaque, const uint8_t *ts, size_t len )
{
  rtp_av_stage_t *s = opaque;
  const decap_unit_t u = { .data = ts, .len = len, .stream = 0, .flags = 0 };

  s->packets += len / 188;
  s->out(s->opaque, &u);
}

static void
rtp_av_log ( void *opaque, int level, const char *msg )
{
  const rtp_av_stage_t *s = opaque;

  if (s->host && s->host->log)
    s->host->log(s->host->ctx, level, "rtp-av: %s", msg);
}

static void
rtp_av_stage_close ( void *inst )
{
  rtp_av_stage_t *s = inst;

  rav_destroy(s->rav);
  free(s);
}

static void *
rtp_av_stage_open ( const decap_host_t *h, const char *address, decap_out_cb_t out,
                    void *opaque )
{
  rtp_av_stage_t *s = calloc(1, sizeof(*s));
  char name[72] = { 0 };
  const char *svc = address;

  if (s == NULL)
    return NULL;
  s->host = h;
  s->out = out;
  s->opaque = opaque;
  if (DECAP_HOST_HAS(h, info) && h->info(h->ctx, "name", name, sizeof(name)) && name[0])
    svc = name;
  if (!opus_aac_available())
    rtp_av_log(s, 3, "no Opus decoder or AAC encoder in libavcodec");
  else if (rtp_av_addr(address, &s->addr))
    s->rav = rav_create((uint16_t)s->addr, svc, rtp_av_ts, rtp_av_log, s);
  if (s->rav == NULL) {
    free(s);
    return NULL;
  }
  return s;
}

static void
rtp_av_stage_feed ( void *inst, const decap_unit_t *u )
{
  rtp_av_stage_t *s = inst;
  uint32_t addr;
  uint16_t port;
  size_t ulen;
  const uint8_t *d = decap_udp_multicast(u->data, u->len, &addr, &port, &ulen);

  if (d == NULL || addr != s->addr)
    return;
  s->datagrams++;
  rav_datagram(s->rav, port, d, ulen);
}

/* datagrams of its group in, TS packets out; lost: RTP packets (sequence
 * numbers); errors: NAL units left out, audio the decoder refused, gaps */
static int
rtp_av_stage_stats ( void *inst, decap_stats_t *st )
{
  const rtp_av_stage_t *s = inst;
  rav_stats_t rs;

  rav_get_stats(s->rav, &rs);
  st->in = s->datagrams;
  st->out = s->packets;
  st->lost = rs.lost;
  st->errors = rs.errors;
  st->resyncs = 0;
  return 0;
}

static void
rtp_av_stage_out_pids ( void *inst, const uint16_t *pids, int n )
{
  rtp_av_stage_t *s = inst;

  rav_out_pids(s->rav, pids, n);
}

static const decap_stage_t decap_stage_rtp_av = {
  DECAP_STAGE_HEAD("rtp-av", "RTP A/V", DECAP_IP, DECAP_TS),
  .probe_open  = rtp_av_probe_open,
  .probe_feed  = rtp_av_probe_feed,
  .probe_close = rtp_av_probe_close,
  .open        = rtp_av_stage_open,
  .feed        = rtp_av_stage_feed,
  .close       = rtp_av_stage_close,
  .made        = DECAP_MADE_TSID | DECAP_MADE_ONID,
  /* the ports show what they are (a video may have an SPS only every 10 s),
   * then each stream's sender report: at most 12 s of the first one */
  .start_ms    = 20000,
  .stats       = rtp_av_stage_stats,
  .out_pids    = rtp_av_stage_out_pids,
};

/* this stage is a plugin: what the library exports */
static const decap_stage_t *const rtp_av_stages[] = { &decap_stage_rtp_av, NULL };

const decap_stage_t *const *
tvh_decap_stages ( int host_abi )
{
  return host_abi == TVH_DECAP_ABI ? rtp_av_stages : NULL;
}
