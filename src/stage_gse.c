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
 * gse: the IP datagrams of a GSE stream (TS 102 606), from the BBFrames of
 * one stream of a GS input. Address: "stream=<n>", "" for the single stream.
 * The PDUs that are datagrams, and those of VSAT hubs that hold one
 * (gse_pdu_ip()).
 */

#include "stage_util.h"
#include "gs_util.h"
#include "content.h"
#include "bbframe.h"
#include "gse.h"
#include "gse_stats.h"

typedef struct gse_stage {
  int            stream;
  gse_t         *gse;
  decap_out_cb_t out;
  void          *opaque;
  uint64_t       datagrams;     /* given */
  uint64_t       gaps;          /* its input told */
  const decap_host_t *host;
  int            sums_told;     /* that its frames have a checksum of their own */
} gse_stage_t;

/* **************************************************************************
 * The probe: the streams of the GS input that carry GSE, and what each has
 * *************************************************************************/

typedef struct gse_probe_stream {
  gse_stats_t *stats;           /* told as a GSE stream: what its PDUs are */
  int64_t      first;           /* the clock of the host then, and at its last frame */
  int64_t      last;
} gse_probe_stream_t;

typedef struct gse_probe {
  const decap_host_t *host;
  decap_found_cb_t    found;
  void               *opaque;
  decap_gs_count_t    count[DECAP_GS_PROBE_STREAMS];
  gse_probe_stream_t  s[DECAP_GS_PROBE_STREAMS];
} gse_probe_t;

static void *
gse_probe_open ( const decap_host_t *h, decap_found_cb_t found, void *opaque )
{
  gse_probe_t *p = calloc(1, sizeof(*p));

  if (p == NULL)
    return NULL;
  p->host = h;
  p->found = found;
  p->opaque = opaque;
  return p;
}

static void
gse_probe_feed ( void *probe, const decap_unit_t *u )
{
  gse_probe_t *p = probe;
  gse_probe_stream_t *s;
  const int i = decap_gs_count(p->count, u);

  if (i < 0)
    return;
  s = &p->s[i];
  if (s->stats == NULL && decap_gs_count_kind(&p->count[i]) == BBFRAME_KIND_GSE) {
    s->stats = gse_stats_create();
    if (s->stats == NULL)
      return;
    s->first = decap_now(p->host);
    decap_gs_tell(p->found, p->opaque, i, &p->count[i], NULL, NULL);
  }
  if (s->stats) {
    s->last = decap_now(p->host);
    /* (the statistics are of this stream alone) */
    gse_stats_frame(s->stats, u->data, u->len);
  }
}

static void
gse_probe_close ( void *probe )
{
  gse_probe_t *p = probe;
  gse_stats_result_t *r = malloc(sizeof(*r));
  char info[512];
  int i;

  for (i = 0; i < DECAP_GS_PROBE_STREAMS; i++) {
    if (p->s[i].stats == NULL)
      continue;
    if (r) {
      gse_stats_get(p->s[i].stats, r);
      decap_gse_text(r, p->s[i].last - p->s[i].first, info, sizeof(info));
      decap_gs_tell(p->found, p->opaque, i, &p->count[i], info, decap_ip_content(&r->ip));
    }
    gse_stats_destroy(p->s[i].stats);
  }
  free(r);
  free(p);
}

static void
gse_stage_close ( void *inst )
{
  gse_stage_t *g = inst;

  gse_destroy(g->gse);
  free(g);
}

static void *
gse_stage_open ( const decap_host_t *h, const char *address, decap_out_cb_t out, void *opaque )
{
  const int stream = decap_addr_stream(address);
  gse_stage_t *g;

  if (stream < -1)
    return NULL;
  g = calloc(1, sizeof(*g));
  if (g == NULL)
    return NULL;
  g->host = h;
  g->stream = stream;
  g->out = out;
  g->opaque = opaque;
  g->gse = gse_create();
  if (g->gse == NULL) {
    free(g);
    return NULL;
  }
  return g;
}

/* the PDUs that are IP, or hold it */
static void
gse_stage_pdu ( void *opaque, const gse_pdu_t *pdu )
{
  gse_stage_t *g = opaque;
  decap_unit_t u = { .stream = 0, .flags = 0 };
  int v6;

  if ((u.data = gse_pdu_ip(pdu, &u.len, &v6)) == NULL)
    return;
  g->datagrams++;
  g->out(g->opaque, &u);
}

static void
gse_stage_feed ( void *inst, const decap_unit_t *u )
{
  gse_stage_t *g = inst;

  /* frames with TS packets among those of the stream are none of GSE: what
   * the probe took for GSE the stage takes */
  if (u->stream != g->stream || bbframe_kind(u->data, u->len) != BBFRAME_KIND_GSE)
    return;
  /* a frame was lost: a GSE-HEM packet begun in the one before has no end
   * (counted after a first frame, as bbf-ts does) */
  if (u->flags & DECAP_UNIT_GAP) {
    g->gaps += gse_counts(g->gse)->frames != 0;
    gse_gap(g->gse);
  }
  gse_bbframe(g->gse, u->data, u->len, gse_stage_pdu, g);
  /* (told once: such a stream is no plain GSE, and its damaged frames are
   * left out by that sum) */
  if (!g->sums_told && gse_counts(g->gse)->frame_sums >= 8) {
    g->sums_told = 1;
    if (g->host != NULL && g->host->log != NULL)
      g->host->log(g->host->ctx, 6, "gse: the data field of its frames ends with a CRC-32 of the frame: "
                   "it is checked and cut off");
  }
}

/* GSE frames in, IP datagrams out; a gap after the first frame counts one
 * (how many frames it was the input does not say); the PDUs dropped (a wrong CRC-32, longer than
 * their total length, no room for their fragments), the data that was no
 * GSE packet and the frames left out for a wrong checksum of their own; the
 * times the packets of GSE-HEM were found again */
static int
gse_stage_stats ( void *inst, decap_stats_t *st )
{
  const gse_stage_t *g = inst;
  const gse_counts_t *c = gse_counts(g->gse);

  st->in = c->frames;
  st->out = g->datagrams;
  st->lost = g->gaps;
  st->errors = c->crc_errors + c->length_errors + c->dropped + c->corrupt + c->frame_sum_errors;
  st->resyncs = c->hem_resyncs;
  return 0;
}

const decap_stage_t decap_stage_gse = {
  DECAP_STAGE_HEAD("gse", "GSE", DECAP_GS, DECAP_IP),
  .probe_open  = gse_probe_open,
  .probe_feed  = gse_probe_feed,
  .probe_close = gse_probe_close,
  .open        = gse_stage_open,
  .feed        = gse_stage_feed,
  .close       = gse_stage_close,
  .stats       = gse_stage_stats,
};
