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
 * rtp-mpa: MPEG audio in RTP (RFC 2250, payload type 14), or AAC in RTP as
 * ADTS frames or as the frames of an audio sync stream of LATM (a dynamic
 * payload type, the clock the sampling frequency or 90 kHz; ADTS frames
 * also in the payload type 14 after the header of RFC 2250),
 * in the UDP datagrams of one IPv4 multicast group and port, as a transport
 * stream with one radio service. RTP names nothing: the service is named
 * as the host says the mux calls the stream (an announcement beside it: the
 * stage sap), else by the group and port; the port is the ID of the TS.
 * Address: "a.b.c.d:port".
 */

#include "stage_util.h"
#include "rtp_mpa.h"

typedef struct rtp_mpa_stage {
  uint32_t       addr;
  uint16_t       port;
  rtp_mpa_t     *mpa;
  decap_out_cb_t out;
  void          *opaque;
  uint64_t       datagrams;     /* of its group */
  uint64_t       packets;       /* given */
} rtp_mpa_stage_t;

/* **************************************************************************
 * The probe: the multicast groups whose datagrams are such RTP packets
 * *************************************************************************/

#define MPA_PROBE_GROUPS  64
#define MPA_PROBE_PACKETS 8     /* as many packets that begin with a frame tell */

typedef struct mpa_group {
  uint32_t addr;
  uint16_t port;
  unsigned good;
  int      told;
  int      aac;           /* the last packet was AAC (1 in ADTS, 2 in LATM): */
  uint16_t seq;           /* ... its sequence number, its time stamp */
  uint32_t ts;
  uint32_t rate;          /* ... the sampling frequency and the samples of its frames */
  uint32_t samples;
} mpa_group_t;

typedef struct mpa_probe {
  decap_found_cb_t found;
  void            *opaque;
  int              n;
  mpa_group_t      g[MPA_PROBE_GROUPS];
} mpa_probe_t;

static void *
rtp_mpa_probe_open ( const decap_host_t *h, decap_found_cb_t found, void *opaque )
{
  mpa_probe_t *p = calloc(1, sizeof(*p));

  (void)h;
  if (p == NULL)
    return NULL;
  p->found = found;
  p->opaque = opaque;
  return p;
}

static void
rtp_mpa_probe_tell ( const mpa_probe_t *p, const mpa_group_t *g )
{
  decap_found_t f = { .flags = 0 };
  char address[32];
  char info[32];

  decap_addr_format(address, sizeof(address), g->addr, g->port);
  f.address = address;
  f.label = address;
  f.info = NULL;
  if (g->aac) {
    snprintf(info, sizeof(info), "AAC%s, %u Hz", g->aac == 2 ? " (LATM)" : "", (unsigned)g->rate);
    f.info = info;
  }
  p->found(p->opaque, &f);
}

static void
rtp_mpa_probe_feed ( void *probe, const decap_unit_t *u )
{
  mpa_probe_t *p = probe;
  mpa_group_t *g = NULL;
  uint32_t addr;
  uint16_t port;
  size_t ulen;
  size_t off;
  size_t len;
  uint32_t rate = 0;
  uint32_t samples = 0;
  uint32_t ts;
  uint16_t seq;
  int frag = 0;
  int aac = 0;
  int ok;
  int i;
  const uint8_t *d = decap_udp_multicast(u->data, u->len, &addr, &port, &ulen);

  if (d == NULL)
    return;
  for (i = 0; i < p->n && g == NULL; i++)
    if (p->g[i].addr == addr && p->g[i].port == port)
      g = &p->g[i];
  ok = rtp_mpa_payload(d, ulen, &off, &len, &frag);
  if (!ok)
    ok = aac = rtp_adts_payload(d, ulen, &off, &len, &rate, &samples);
  if (!ok && rtp_loas_payload(d, ulen, &off, &len, &rate, &samples))
    ok = aac = 2;
  /* a group is looked at from its first packet that begins with a frame */
  if (g == NULL) {
    if (!ok || frag || p->n == MPA_PROBE_GROUPS)
      return;
    g = &p->g[p->n++];
    g->addr = addr;
    g->port = port;
  }
  if (aac) {
    /* AAC: the packet after one counts when the time stamps are a clock of
     * the sampling frequency or of 90 kHz (after a packet that did not come
     * nothing is known of that, nor before a configuration of LATM told
     * the sampling frequency) */
    seq = (d[2] << 8) | d[3];
    ts = ((uint32_t)d[4] << 24) | ((uint32_t)d[5] << 16) | ((uint32_t)d[6] << 8) | d[7];
    if (g->aac != aac) {
      g->good = 0;
      g->rate = 0;
    }
    if (aac == 2 && rate == 0)
      rate = g->rate;           /* that of its last configuration */
    if (g->aac != aac || rate == 0 || seq != (uint16_t)(g->seq + 1))
      frag = 1;                 /* neither for it nor against it */
    else
      ok = rate == g->rate && rtp_aac_clock(rate, g->samples, ts - g->ts) != 0;
    g->seq = seq;
    g->ts = ts;
    g->rate = rate;
    g->samples = samples;
  } else if (ok && g->aac) {
    g->good = 0;
  }
  g->aac = aac;
  if (!ok)
    g->good = 0;                /* something else in between: from the start */
  else if (frag == 0)
    g->good++;
  if (!g->told && g->good >= MPA_PROBE_PACKETS) {
    g->told = 1;
    rtp_mpa_probe_tell(p, g);
  }
}

static void
rtp_mpa_probe_close ( void *probe )
{
  free(probe);
}

static void
rtp_mpa_stage_ts ( void *opaque, const uint8_t *ts, size_t len )
{
  rtp_mpa_stage_t *r = opaque;
  const decap_unit_t u = { .data = ts, .len = len, .stream = 0, .flags = 0 };

  r->packets += len / 188;
  r->out(r->opaque, &u);
}

static void
rtp_mpa_stage_close ( void *inst )
{
  rtp_mpa_stage_t *r = inst;

  rtp_mpa_destroy(r->mpa);
  free(r);
}

static void *
rtp_mpa_stage_open ( const decap_host_t *h, const char *address, decap_out_cb_t out,
                     void *opaque )
{
  rtp_mpa_stage_t *r = calloc(1, sizeof(*r));

  /* the name of the service: what the mux calls the stream, where it names
   * it (the first byte says such a name is UTF-8 when it is not ASCII);
   * else the group and port */
  char name[72] = { 0x15 };
  const char *svc = address;
  const char *c;

  if (r == NULL)
    return NULL;
  r->out = out;
  r->opaque = opaque;
  if (DECAP_HOST_HAS(h, info) && h->info(h->ctx, "name", name + 1, sizeof(name) - 1) && name[1]) {
    svc = name + 1;
    for (c = svc; *c; c++)
      if ((unsigned char)*c >= 0x80)
        svc = name;
  }
  if (decap_addr_group(address, &r->addr, &r->port))
    r->mpa = rtp_mpa_create(r->port, svc, rtp_mpa_stage_ts, r);
  if (r->mpa == NULL) {
    free(r);
    return NULL;
  }
  return r;
}

static void
rtp_mpa_stage_feed ( void *inst, const decap_unit_t *u )
{
  rtp_mpa_stage_t *r = inst;
  size_t ulen;
  const uint8_t *d = decap_udp_payload(u->data, u->len, r->addr, r->port, &ulen);

  if (d == NULL)
    return;
  r->datagrams++;
  rtp_mpa_packet(r->mpa, d, ulen);
}

/* datagrams of its group in, TS packets out; errors: UECP frames of the
 * serial data that were not whole */
static int
rtp_mpa_stage_stats ( void *inst, decap_stats_t *st )
{
  const rtp_mpa_stage_t *r = inst;
  rtp_mpa_stats_t ms;

  rtp_mpa_get_stats(r->mpa, &ms);
  st->in = r->datagrams;
  st->out = r->packets;
  st->lost = 0;
  st->errors = ms.rds_broken;
  st->resyncs = 0;
  return 0;
}

static const decap_stage_t decap_stage_rtp_mpa = {
  DECAP_STAGE_HEAD("rtp-mpa", "RTP audio", DECAP_IP, DECAP_TS),
  .probe_open  = rtp_mpa_probe_open,
  .probe_feed  = rtp_mpa_probe_feed,
  .probe_close = rtp_mpa_probe_close,
  .open        = rtp_mpa_stage_open,
  .feed        = rtp_mpa_stage_feed,
  .close       = rtp_mpa_stage_close,
  .made        = DECAP_MADE_TSID | DECAP_MADE_ONID,
  .stats       = rtp_mpa_stage_stats,
};

/* this stage is a plugin: what the library exports */
static const decap_stage_t *const rtp_mpa_stages[] = { &decap_stage_rtp_mpa, NULL };

const decap_stage_t *const *
tvh_decap_stages ( int host_abi )
{
  return host_abi == TVH_DECAP_ABI ? rtp_mpa_stages : NULL;
}
