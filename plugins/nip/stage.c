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
 * nip: a service of a DVB-NIP stream (ETSI TS 103 876) as a transport
 * stream. The stream is IP: files sent with FLUTE to multicast groups - the
 * playlists and segments of HLS presentations or the manifests (MPD) and
 * segments of MPEG-DASH ones, a service list that names them, their logos.
 * A service is the FLUTE session its segments come in; address: its group
 * and port, "a.b.c.d:port" - with the option "format=dash" a service that
 * comes as both is taken as DASH (else as HLS). A probe tells the carriers
 * the network information file of the stream describes too (told only).
 */

#include "stage_util.h"
#include "nip.h"

typedef struct nip_stage {
  nip_t             *nip;
  const decap_host_t *host;
  decap_out_cb_t     out;
  decap_found_cb_t   found;
  decap_side_cb_t    side;
  void              *opaque;
  void              *side_opaque;
} nip_stage_t;

static void
nip_stage_ts ( void *opaque, const uint8_t *ts, size_t len )
{
  nip_stage_t *s = opaque;
  const decap_unit_t u = { .data = ts, .len = len, .stream = 0, .flags = 0 };

  s->out(s->opaque, &u);
}

static void
nip_stage_found ( void *opaque, uint32_t group, uint16_t port, const char *label, const char *info,
                  int playable )
{
  nip_stage_t *s = opaque;
  decap_found_t f = { .flags = playable ? 0 : DECAP_FOUND_TOLD };
  char address[32];

  decap_addr_format(address, sizeof(address), group, port);
  f.address = address;
  f.label = label;
  f.info = info;
  s->found(s->opaque, &f);
}

static void
nip_stage_logo ( void *opaque, uint32_t service, const char *mime, const uint8_t *data, size_t len )
{
  nip_stage_t *s = opaque;
  const decap_side_t side = {
    .kind = DECAP_SIDE_SERVICE_LOGO, .service = service, .mime = mime, .data = data, .len = len,
  };

  if (s->side != NULL)
    s->side(s->side_opaque, &side);
}

/* a carrier of the network information: told only (a host built before
 * carriers were told lists it), with what describes it */
static void
nip_stage_carrier ( void *opaque, const decap_carrier_t *c, const char *key, const char *provider )
{
  nip_stage_t *s = opaque;
  decap_found_t f = { .flags = DECAP_FOUND_TOLD | DECAP_FOUND_CARRIER };
  char info[320];
  char ids[96] = "";
  char tuning[96] = "";

  if (s->found == NULL)
    return;
  if (c->symbol_rate)
    snprintf(tuning, sizeof(tuning), " %c %.1f MS/s%s%s%s%s", c->polarisation ? c->polarisation : '?',
             c->symbol_rate / 1e6, c->modulation ? " " : "", c->modulation ? c->modulation : "",
             c->fec ? " " : "", c->fec ? c->fec : "");
  if (c->ts_ids)
    snprintf(ids, sizeof(ids), ", MPE in service %u of onid %u tsid %u", c->sid, c->onid, c->tsid);
  else if (c->stream >= 0)
    snprintf(ids, sizeof(ids), ", GSE in input stream %d", c->stream);
  snprintf(info, sizeof(info), "DVB-NIP carrier: %s %.3f MHz%s%s%s", c->system, c->frequency / 1e3, tuning, ids,
           c->actual ? "" : ", of another network");
  f.address = key;
  f.label = provider;
  f.info = info;
  f.carrier = c;
  s->found(s->opaque, &f);
}

static void
nip_stage_log ( void *opaque, int level, const char *line )
{
  nip_stage_t *s = opaque;

  if (s->host != NULL && s->host->log != NULL)
    s->host->log(s->host->ctx, level, "%s", line);
}

static const nip_ops_t nip_stage_ops = {
  .ts = nip_stage_ts, .found = nip_stage_found, .logo = nip_stage_logo, .log = nip_stage_log,
  .carrier = nip_stage_carrier,
};

static void
nip_stage_close ( void *inst )
{
  nip_stage_t *s = inst;

  nip_destroy(s->nip);
  free(s);
}

static void *
nip_stage_probe_open ( const decap_host_t *h, decap_found_cb_t found, void *opaque )
{
  nip_stage_t *s = calloc(1, sizeof(*s));

  if (s == NULL)
    return NULL;
  s->host = h;
  s->found = found;
  s->opaque = opaque;
  if ((s->nip = nip_create(&nip_stage_ops, s, 0, 0)) == NULL) {
    free(s);
    return NULL;
  }
  return s;
}

static void
nip_stage_feed ( void *inst, const decap_unit_t *u )
{
  nip_stage_t *s = inst;

  nip_datagram(s->nip, u->data, u->len);
}

static void
nip_stage_probe_close ( void *probe )
{
  nip_stage_t *s = probe;

  nip_flush(s->nip);
  nip_stage_close(s);
}

static void *
nip_stage_open ( const decap_host_t *h, const char *address, decap_out_cb_t out, void *opaque )
{
  nip_stage_t *s;
  uint32_t group;
  uint16_t port;
  char where[64];
  char format[16];
  char name[128];

  /* the group and port, before the options ("format=dash") */
  snprintf(where, sizeof(where), "%.*s", (int)strcspn(address, ";"), address);
  if (!decap_addr_group(where, &group, &port) || port == 0)
    return NULL;
  if (decap_addr_text(address, "format", format, sizeof(format)) && strcmp(format, "dash") &&
      strcmp(format, "hls"))
    return NULL;
  if ((s = calloc(1, sizeof(*s))) == NULL)
    return NULL;
  s->host = h;
  s->out = out;
  s->opaque = opaque;
  if ((s->nip = nip_create(&nip_stage_ops, s, group, port)) == NULL) {
    free(s);
    return NULL;
  }
  nip_set_dash(s->nip, decap_addr_text(address, "format", format, sizeof(format)) && !strcmp(format, "dash"));
  if (DECAP_HOST_HAS(h, info) && h->info(h->ctx, "name", name, sizeof(name)))
    nip_set_name(s->nip, name);
  return s;
}

static void
nip_stage_side ( void *inst, decap_side_cb_t side, void *opaque )
{
  nip_stage_t *s = inst;

  s->side = side;
  s->side_opaque = opaque;
}

/* datagrams of the protocol in, TS packets out; segments that did not come
 * whole; packets of the protocol that did not fit */
static int
nip_stage_stats ( void *inst, decap_stats_t *st )
{
  const nip_stage_t *s = inst;
  nip_stats_t ns;

  nip_get_stats(s->nip, &ns);
  st->in = ns.datagrams;
  st->out = ns.packets;
  st->lost = ns.lost;
  st->errors = ns.errors;
  st->resyncs = 0;
  return 0;
}

static const decap_stage_t decap_stage_nip = {
  DECAP_STAGE_HEAD("nip", "DVB-NIP", DECAP_IP, DECAP_TS),
  .probe_open  = nip_stage_probe_open,
  .probe_feed  = nip_stage_feed,
  .probe_close = nip_stage_probe_close,
  .open        = nip_stage_open,
  .feed        = nip_stage_feed,
  .close       = nip_stage_close,
  .side        = nip_stage_side,
  .made        = DECAP_MADE_TSID | DECAP_MADE_ONID,
  /* a playlist and a whole segment come first */
  .start_ms    = 20000,
  .stats       = nip_stage_stats,
  /* of a service that comes as HLS and as MPEG-DASH: "format=dash" takes
   * DASH, "format=hls" (or none) HLS */
  .options     = "format",
};

static const decap_stage_t *const nip_stages[] = { &decap_stage_nip, NULL };

const decap_stage_t *const *
tvh_decap_stages ( int host_abi )
{
  return host_abi == TVH_DECAP_ABI ? nip_stages : NULL;
}
