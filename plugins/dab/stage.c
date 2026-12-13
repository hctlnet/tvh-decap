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
 * DAB ensembles as transport streams, with libdvbdab (the services of an
 * ensemble are the services of its TS). Three stages:
 *
 * dab-edi:  an ensemble in the UDP datagrams of an IPv4 multicast group
 *           (EDI). Address: "a.b.c.d:port".
 * dab-eti:  an ensemble as ETI-NA in the packets of a PID. Address:
 *           "pid=<n>;pad=<n>;bit=<n>;inv=<0|1>" - the leading 0xFF bytes,
 *           the bit position of the E1 sync, and whether the signal is
 *           inverted, as the probe found them.
 * dab-tsni: an ensemble as TS NI (V.11) in the packets of a PID. Address:
 *           "pid=<n>".
 */

#include "stage_util.h"

#include <limits.h>
#include <pthread.h>

#include <dvbdab/dvbdab_c.h>

/* **************************************************************************
 * What the library logs goes to the log of the host
 * *************************************************************************/

/*
 * libdvbdab has one log callback for the process, and writes to stderr
 * without one - nowhere, for a host that runs as a daemon. What it logs
 * comes from a call of a stage into it, on the thread of that call: the
 * host of that stage takes it. A host is valid during the calls of the
 * instance it was given to, not after its close(): it is not kept beyond a
 * call. Errors and warnings, as tvheadend took them before the stages.
 */
static __thread const decap_host_t *dab_host;
static pthread_once_t dab_log_once = PTHREAD_ONCE_INIT;

static void
dab_log_cb ( int level, const char *tag, const char *message )
{
  const decap_host_t *h = dab_host;
  const int l = level == DVBDAB_LOG_ERROR ? 3 : level == DVBDAB_LOG_WARN ? 4 :
                level == DVBDAB_LOG_INFO ? 6 : 7;

  if (h && h->log)
    h->log(h->ctx, l, "dvbdab %s: %s", tag ? tag : "", message ? message : "");
  else
    fprintf(stderr, "dvbdab %s: %s\n", tag ? tag : "", message ? message : "");
}

static void
dab_log_setup ( void )
{
  dvbdab_set_log_callback(dab_log_cb);
  dvbdab_set_log_level(DVBDAB_LOG_WARN);
}

/* the host of what the library logs from now on (in this thread); the one
 * before, to be set again when the call is done */
static const decap_host_t *
dab_log_host ( const decap_host_t *h )
{
  const decap_host_t *before = dab_host;

  pthread_once(&dab_log_once, dab_log_setup);
  dab_host = h;
  return before;
}

/* **************************************************************************
 * The stages at an address: a streamer of the library
 * *************************************************************************/

typedef struct dab_stage {
  const decap_host_t *host;
  dvbdab_streamer_t *streamer;
  int                started;   /* its services: as tvheadend's dab_stream.c does it */
  decap_out_cb_t     out;
  void              *opaque;
  decap_side_cb_t    side;      /* the host takes the logos of the services */
  void              *side_opaque;
  uint64_t           packets;   /* given */
} dab_stage_t;

static void
dab_stage_ts ( void *opaque, const uint8_t *data, size_t len )
{
  dab_stage_t *d = opaque;
  const decap_unit_t u = { .data = data, .len = len, .stream = 0, .flags = 0 };

  if (data == NULL || len == 0)
    return;
  d->packets += len / 188;
  d->out(d->opaque, &u);
}

/*
 * How the DAB+ audio of an ensemble comes out. DAB+ has 960 samples a
 * frame: ADTS cannot say so (a player then plays it 6.7 % slow), and few
 * players decode it right from LATM, which can. So it is made AAC-LC where
 * the library can do that (built with its transcoder), for the services
 * someone takes (out_pids). A field of the address may say otherwise:
 * "aac=adts" - as it is, in ADTS; "aac=latm" - as it is, in LATM with its
 * frame length; "aac=lc" - AAC-LC, or the stage does not open; "aac=lc+latm"
 * - AAC-LC, and as it is in LATM in a second audio stream of the service, for
 * a host that makes something without loss of it (libdvbdab 2.11 or later,
 * else the stage does not open). Returns 0 when the field is there and not
 * one of these.
 */
static int
dab_aac_output ( const decap_host_t *h, const char *address, int *aac )
{
  static int told;
  char f[8];

  *aac = dvbdab_aac_transcode() ? DVBDAB_AAC_TRANSCODE : DVBDAB_AAC_ADTS;
  if (!decap_addr_text(address, "aac", f, sizeof(f))) {
    if (strstr(address, ";aac=") || !strncmp(address, "aac=", 4))
      return 0;                 /* (one too long to be one of them) */
    /* once: why DAB+ comes in ADTS, which plays 6.7 % slow in some players */
    if (*aac == DVBDAB_AAC_ADTS && h && h->log && !__atomic_exchange_n(&told, 1, __ATOMIC_RELAXED))
      h->log(h->ctx, 4, "dab: DAB+ audio comes in ADTS - this libdvbdab cannot make AAC-LC of it");
    return 1;
  }
  if (!strcmp(f, "adts"))
    *aac = DVBDAB_AAC_ADTS;
  else if (!strcmp(f, "latm"))
    *aac = DVBDAB_AAC_LATM;
  else if (!strcmp(f, "lc") && dvbdab_aac_transcode())
    *aac = DVBDAB_AAC_TRANSCODE;
#ifdef DVBDAB_HAVE_AAC_LC_AND_LATM
  else if (!strcmp(f, "lc+latm") && dvbdab_aac_transcode())
    *aac = DVBDAB_AAC_LC_AND_LATM;
#endif
  else
    return 0;
  return 1;
}

static void *
dab_stage_create ( const decap_host_t *h, dvbdab_streamer_config_t *cfg, const char *address,
                   decap_out_cb_t out, void *opaque )
{
  const decap_host_t *was = dab_log_host(h);
  dab_stage_t *d = NULL;
  int aac;

  if (!dab_aac_output(h, address, &aac))
    goto done;
  cfg->aac_output = aac;
  d = calloc(1, sizeof(*d));
  if (d == NULL)
    goto done;
  d->streamer = dvbdab_streamer_create(cfg);
  if (d->streamer == NULL) {
    free(d);
    d = NULL;
    goto done;
  }
  d->host = h;
  d->out = out;
  d->opaque = opaque;
  dvbdab_streamer_set_output(d->streamer, dab_stage_ts, d);
done:
  dab_log_host(was);
  return d;
}

static void *
dab_edi_open ( const decap_host_t *h, const char *address, decap_out_cb_t out, void *opaque )
{
  dvbdab_streamer_config_t cfg;
  uint32_t addr;
  uint16_t port;

  char group[32];

  /* "a.b.c.d:port", and what may follow it after a ';' */
  snprintf(group, sizeof(group), "%.*s", (int)strcspn(address, ";"), address);
  if (!decap_addr_group(group, &addr, &port))
    return NULL;
  memset(&cfg, 0, sizeof(cfg));
  cfg.format = DVBDAB_FORMAT_IPV4;
  cfg.filter_ip = addr;
  cfg.filter_port = port;
  return dab_stage_create(h, &cfg, address, out, opaque);
}

static void *
dab_eti_open ( const decap_host_t *h, const char *address, decap_out_cb_t out, void *opaque )
{
  const long pid = decap_addr_field(address, "pid");
  const long pad = decap_addr_field(address, "pad");
  const long bit = decap_addr_field(address, "bit");
  const long inv = decap_addr_field(address, "inv");
  dvbdab_streamer_config_t cfg;

  if (pid < 0 || pid > 0x1fff || pad < 0 || pad > 255 || bit < 0 || bit > 7 || inv < 0 || inv > 1)
    return NULL;
  memset(&cfg, 0, sizeof(cfg));
  cfg.format = DVBDAB_FORMAT_ETI_NA;
  cfg.pid = (uint16_t)pid;
  cfg.eti_padding = (uint8_t)pad;
  cfg.eti_bit_offset = (uint8_t)bit;
  cfg.eti_inverted = (uint8_t)inv;
  return dab_stage_create(h, &cfg, address, out, opaque);
}

static void *
dab_tsni_open ( const decap_host_t *h, const char *address, decap_out_cb_t out, void *opaque )
{
  const long pid = decap_addr_field(address, "pid");
  dvbdab_streamer_config_t cfg;

  if (pid < 0 || pid > 0x1fff)
    return NULL;
  memset(&cfg, 0, sizeof(cfg));
  cfg.format = DVBDAB_FORMAT_TSNI;
  cfg.pid = (uint16_t)pid;
  return dab_stage_create(h, &cfg, address, out, opaque);
}

/* an IPv4 packet, or packets of the TS (the streamer takes those of its
 * PID); its services start when the ensemble is known. (start_all() once
 * at the start would do as well, the library waits for the ensemble - but
 * it starts them a little sooner, and the TS is no longer the one the
 * reference makes) */
static void
dab_stage_feed ( void *inst, const decap_unit_t *u )
{
  dab_stage_t *d = inst;
  const decap_host_t *was = dab_log_host(d->host);

  dvbdab_streamer_feed(d->streamer, u->data, u->len);
  if (!d->started && dvbdab_streamer_is_basic_ready(d->streamer)) {
    dvbdab_streamer_start_all(d->streamer);
    d->started = 1;
  }
  dab_log_host(was);
}

static void
dab_stage_close ( void *inst )
{
  dab_stage_t *d = inst;
  const decap_host_t *was = dab_log_host(d->host);

  dvbdab_streamer_destroy(d->streamer);
  dab_log_host(was);
  free(d);
}

/* a logo of a service from the programme guide of the ensemble: the service
 * id of DAB is the one the service has in the TS */
static void
dab_stage_logo ( void *opaque, const dvbdab_logo_t *logo )
{
  const dab_stage_t *d = opaque;
  const decap_side_t s = {
    .kind = DECAP_SIDE_SERVICE_LOGO, .service = logo->sid, .mime = logo->mime_type,
    .width = logo->width, .height = logo->height, .data = logo->data, .len = logo->len,
  };

  if (logo->data && logo->len > 0 && logo->mime_type)
    d->side(d->side_opaque, &s);
}

/* the library keeps the images of the guide only for a callback */
static void
dab_stage_side ( void *inst, decap_side_cb_t side, void *opaque )
{
  dab_stage_t *d = inst;
  const decap_host_t *was = dab_log_host(d->host);

  d->side = side;
  d->side_opaque = opaque;
  dvbdab_streamer_set_logo_callback(d->streamer, side ? dab_stage_logo : NULL, d);
  dab_log_host(was);
}

/* the PIDs of the output a client takes: the audio of the others is not made */
static void
dab_stage_out_pids ( void *inst, const uint16_t *pids, int n )
{
  dab_stage_t *d = inst;
  const decap_host_t *was = dab_log_host(d->host);

  dvbdab_streamer_set_wanted_pids(d->streamer, pids, n);
  dab_log_host(was);
}

#ifdef DVBDAB_HAVE_STATS
/* what the library counted of the ensemble: ETI frames in (those it took
 * and those dropped for the CRC of their header), TS packets out; the
 * frames missing by their counter and those of EDI with lost fragments;
 * the frames with a wrong CRC, of the header or the data; the times the
 * frame sync of ETI-NA was searched anew */
static int
dab_stage_stats ( void *inst, decap_stats_t *st )
{
  dab_stage_t *d = inst;
  const decap_host_t *was = dab_log_host(d->host);
  dvbdab_stats_t ds;
  int r;

  memset(&ds, 0, sizeof(ds));
  r = dvbdab_streamer_get_stats(d->streamer, &ds, sizeof(ds));
  dab_log_host(was);
  if (r)
    return -1;
  st->in = ds.eti_frames + ds.eti_bad_frames;
  st->out = d->packets;
  st->lost = ds.eti_frames_lost + ds.edi_partial_frames;
  st->errors = ds.eti_bad_frames + ds.eti_bad_data;
  st->resyncs = ds.etina_resyncs;
  return 0;
}
#define DAB_STATS dab_stage_stats
#else
#define DAB_STATS NULL
#endif

static int
dab_pid_in_pids ( const char *address, uint16_t *pids, int max )
{
  return decap_pid_in_pids(decap_addr_field(address, "pid"), pids, max);
}

/* **************************************************************************
 * The probe of dab-edi: the ensembles in the datagrams of an IP input
 * *************************************************************************/

#define DAB_EDI_LOOK 256        /* datagrams between two looks at what is known */
#define DAB_EDI_MAX  64         /* ensembles told */

typedef struct dab_edi_probe {
  const decap_host_t *host;
  decap_found_cb_t   found;
  void              *opaque;
  dvbdab_streamer_t *streamer;  /* of all groups: it finds the ensembles */
  unsigned           count;
  int                ntold;
  struct { uint32_t ip; uint16_t port; } told[DAB_EDI_MAX];
} dab_edi_probe_t;

static void *
dab_edi_probe_open ( const decap_host_t *h, decap_found_cb_t found, void *opaque )
{
  dab_edi_probe_t *p = calloc(1, sizeof(*p));
  dvbdab_streamer_config_t cfg;
  const decap_host_t *was;

  if (p == NULL)
    return NULL;
  memset(&cfg, 0, sizeof(cfg));
  cfg.format = DVBDAB_FORMAT_IPV4;
  was = dab_log_host(h);
  p->streamer = dvbdab_streamer_create(&cfg);
  dab_log_host(was);
  if (p->streamer == NULL) {
    free(p);
    return NULL;
  }
  p->host = h;
  p->found = found;
  p->opaque = opaque;
  return p;
}

/* what the ensemble of a find is: its id, its services */
static void
dab_info ( const dvbdab_ensemble_t *e, char *info, size_t len )
{
  if (e->eid == DVBDAB_EID_NO_FIC)
    snprintf(info, len, "no FIC, %d audio streams", e->service_count);
  else
    snprintf(info, len, "EId 0x%04X, %d services", e->eid, e->service_count);
}

/* the ensembles known now: those not told yet, or all of them with their
 * info line */
static void
dab_edi_probe_look ( dab_edi_probe_t *p, int with_info )
{
  dvbdab_ensemble_t *e;
  decap_found_t f = { .flags = 0 };
  char address[32];
  char info[64];
  int n = 0;
  int i;
  int j;

  e = dvbdab_streamer_get_all_ensembles(p->streamer, &n);
  for (i = 0; e && i < n; i++) {
    for (j = 0; j < p->ntold; j++)
      if (p->told[j].ip == e[i].source_ip && p->told[j].port == e[i].source_port)
        break;
    if (j == p->ntold) {
      if (p->ntold == DAB_EDI_MAX)
        continue;
      p->told[p->ntold].ip = e[i].source_ip;
      p->told[p->ntold++].port = e[i].source_port;
    } else if (!with_info) {
      continue;
    }
    decap_addr_format(address, sizeof(address), e[i].source_ip, e[i].source_port);
    dab_info(&e[i], info, sizeof(info));
    f.address = address;
    f.label = e[i].label[0] ? e[i].label : address;
    f.info = with_info ? info : NULL;
    p->found(p->opaque, &f);
  }
  if (e)
    dvbdab_streamer_free_all_ensembles(e, n);
}

static void
dab_edi_probe_feed ( void *probe, const decap_unit_t *u )
{
  dab_edi_probe_t *p = probe;
  const decap_host_t *was;

  if (u->len < 20 || (u->data[0] >> 4) != 4)
    return;
  was = dab_log_host(p->host);
  dvbdab_streamer_feed(p->streamer, u->data, u->len);
  if (++p->count % DAB_EDI_LOOK == 0)
    dab_edi_probe_look(p, 0);
  dab_log_host(was);
}

static void
dab_edi_probe_close ( void *probe )
{
  dab_edi_probe_t *p = probe;
  const decap_host_t *was = dab_log_host(p->host);

  dab_edi_probe_look(p, 1);
  dvbdab_streamer_destroy(p->streamer);
  dab_log_host(was);
  free(p);
}

/* **************************************************************************
 * The probe of dab-eti and dab-tsni: the scanner of the library on the TS.
 *
 * A probe lasts as long as the host feeds it, a capture goes through it
 * faster or slower than real time: the scanner runs without its clocks
 * (libdvbdab with DVBDAB_HAVE_SCANNER_NO_CLOCK). An older library gives up
 * a second after its first data without a trace of DAB; a scanner that did
 * so is replaced by a new one, which finds an ensemble only where enough of
 * it comes within a second.
 * *************************************************************************/

typedef struct dab_ts_probe {
  const decap_host_t *host;
  decap_found_cb_t  found;
  void             *opaque;
  dvbdab_scanner_t *scanner;
  int               tsni;       /* the probe of dab-tsni, else of dab-eti */
  int               told;       /* the scanner was done, its finds are told */
} dab_ts_probe_t;

static dvbdab_scanner_t *
dab_ts_probe_scanner ( void )
{
  dvbdab_scanner_t *sc = dvbdab_scanner_create();

#ifdef DVBDAB_HAVE_SCANNER_NO_CLOCK
  if (sc)
    dvbdab_scanner_set_timeout(sc, 0);
#else
  if (sc)
    dvbdab_scanner_set_timeout(sc, UINT_MAX);
#endif
  return sc;
}

static void *
dab_ts_probe_create ( const decap_host_t *h, int tsni, decap_found_cb_t found, void *opaque )
{
  dab_ts_probe_t *p = calloc(1, sizeof(*p));
  const decap_host_t *was;

  if (p == NULL)
    return NULL;
  was = dab_log_host(h);
  p->scanner = dab_ts_probe_scanner();
  dab_log_host(was);
  if (p->scanner == NULL) {
    free(p);
    return NULL;
  }
  p->host = h;
  p->tsni = tsni;
  p->found = found;
  p->opaque = opaque;
  return p;
}

static void *
dab_eti_probe_open ( const decap_host_t *h, decap_found_cb_t found, void *opaque )
{
  return dab_ts_probe_create(h, 0, found, opaque);
}

static void *
dab_tsni_probe_open ( const decap_host_t *h, decap_found_cb_t found, void *opaque )
{
  return dab_ts_probe_create(h, 1, found, opaque);
}

/* the ensemble found in a PID in this way, NULL: none (yet) */
static const dvbdab_ensemble_t *
dab_ts_probe_ensemble ( const dvbdab_results_t *r, int pid, int tsni )
{
  int i;

  for (i = 0; i < r->ensemble_count; i++)
    if (r->ensembles[i].source_pid == pid &&
        (tsni ? r->ensembles[i].is_tsni : r->ensembles[i].is_etina))
      return &r->ensembles[i];
  return NULL;
}

static void
dab_ts_probe_tell ( const dab_ts_probe_t *p, const char *address, int pid,
                    const dvbdab_ensemble_t *e )
{
  decap_found_t f = { .flags = 0 };
  char label[24];
  char info[64] = "no ensemble read yet";

  snprintf(label, sizeof(label), "PID %d", pid);
  if (e)
    dab_info(e, info, sizeof(info));
  f.address = address;
  f.label = e && e->label[0] ? e->label : label;
  f.info = info;
  p->found(p->opaque, &f);
}

/* what the scanner has so far goes to the host; returns how many finds */
static int
dab_ts_probe_results ( const dab_ts_probe_t *p )
{
  dvbdab_results_t *r = dvbdab_scanner_get_results(p->scanner);
  char address[48];
  int n = 0;
  int i;

  if (r == NULL)
    return 0;
  for (i = 0; !p->tsni && i < r->etina_count; i++) {
    const dvbdab_etina_info_t *e = &r->etina_streams[i];
    snprintf(address, sizeof(address), "pid=%u;pad=%d;bit=%d;inv=%d", e->pid,
             e->padding_bytes, e->sync_bit_offset, e->inverted ? 1 : 0);
    dab_ts_probe_tell(p, address, e->pid, dab_ts_probe_ensemble(r, e->pid, 0));
    n++;
  }
  for (i = 0; p->tsni && i < r->ensemble_count; i++) {
    if (!r->ensembles[i].is_tsni)
      continue;
    snprintf(address, sizeof(address), "pid=%u", r->ensembles[i].source_pid);
    dab_ts_probe_tell(p, address, r->ensembles[i].source_pid, &r->ensembles[i]);
    n++;
  }
  dvbdab_results_free(r);
  return n;
}

static void
dab_ts_probe_feed ( void *probe, const decap_unit_t *u )
{
  dab_ts_probe_t *p = probe;
  const decap_host_t *was;
  dvbdab_scanner_t *sc;

  if (p->told)
    return;
  was = dab_log_host(p->host);
  if (!dvbdab_scanner_feed(p->scanner, u->data, u->len))
    goto done;
  /* the scanner is done: with all it found read, or with nothing. Without
   * its clocks that is the end (it found all there is, of both kinds: a
   * probe of the other kind finds nothing more in a new one); an older
   * library gives up early, and a new scanner starts over */
#ifdef DVBDAB_HAVE_SCANNER_NO_CLOCK
  dab_ts_probe_results(p);
  p->told = 1;
  goto done;
#endif
  if (dab_ts_probe_results(p)) {
    p->told = 1;
    goto done;
  }
  sc = dab_ts_probe_scanner();
  if (sc == NULL)
    goto done;
  dvbdab_scanner_destroy(p->scanner);
  p->scanner = sc;
done:
  dab_log_host(was);
}

static void
dab_ts_probe_close ( void *probe )
{
  dab_ts_probe_t *p = probe;
  const decap_host_t *was = dab_log_host(p->host);

  /* what it had begun to read when the input ended */
  if (!p->told)
    dab_ts_probe_results(p);
  dvbdab_scanner_destroy(p->scanner);
  dab_log_host(was);
  free(p);
}

/* **************************************************************************
 * The stages
 * *************************************************************************/

static const decap_stage_t decap_stage_dab_edi = {
  DECAP_STAGE_HEAD("dab-edi", "DAB (EDI)", DECAP_IP, DECAP_TS),
  .probe_open  = dab_edi_probe_open,
  .probe_feed  = dab_edi_probe_feed,
  .probe_close = dab_edi_probe_close,
  .open        = dab_edi_open,
  .feed        = dab_stage_feed,
  .close       = dab_stage_close,
  .out_pids    = dab_stage_out_pids,
  .side        = dab_stage_side,
  /* (the transport stream id is the id of the ensemble: of the signal) */
  .made        = DECAP_MADE_ONID,
  .stats       = DAB_STATS,
  .options     = "aac",
};

static const decap_stage_t decap_stage_dab_eti = {
  DECAP_STAGE_HEAD("dab-eti", "DAB (ETI-NA)", DECAP_TS, DECAP_TS),
  .probe_open  = dab_eti_probe_open,
  .probe_feed  = dab_ts_probe_feed,
  .probe_close = dab_ts_probe_close,
  .open        = dab_eti_open,
  .feed        = dab_stage_feed,
  .close       = dab_stage_close,
  .in_pids     = dab_pid_in_pids,
  .out_pids    = dab_stage_out_pids,
  .side        = dab_stage_side,
  /* (the transport stream id is the id of the ensemble: of the signal) */
  .made        = DECAP_MADE_ONID,
  .stats       = DAB_STATS,
  .options     = "aac",
};

static const decap_stage_t decap_stage_dab_tsni = {
  DECAP_STAGE_HEAD("dab-tsni", "DAB (TS NI)", DECAP_TS, DECAP_TS),
  .probe_open  = dab_tsni_probe_open,
  .probe_feed  = dab_ts_probe_feed,
  .probe_close = dab_ts_probe_close,
  .open        = dab_tsni_open,
  .feed        = dab_stage_feed,
  .close       = dab_stage_close,
  .in_pids     = dab_pid_in_pids,
  .out_pids    = dab_stage_out_pids,
  .side        = dab_stage_side,
  /* (the transport stream id is the id of the ensemble: of the signal) */
  .made        = DECAP_MADE_ONID,
  .stats       = DAB_STATS,
  .options     = "aac",
};

/* the stages of this plugin: what the library exports */
static const decap_stage_t *const dab_stages[] = {
  &decap_stage_dab_edi, &decap_stage_dab_eti, &decap_stage_dab_tsni, NULL
};

const decap_stage_t *const *
tvh_decap_stages ( int host_abi )
{
  return host_abi == TVH_DECAP_ABI ? dab_stages : NULL;
}
