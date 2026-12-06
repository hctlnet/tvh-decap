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
 * bbf-ts: the transport stream of one stream of a GS input - an input
 * stream of a multistream transponder, the single stream of a transponder
 * that sends its TS as a generic stream of 188 byte user packets, a PLP
 * out of T2-MI. Address: "stream=<n>", "" for the single stream.
 */

#include "stage_util.h"
#include "gs_util.h"
#include "bbframe.h"

typedef struct bbf_ts {
  int            stream;
  bbframe_ts_t   bt;
  decap_out_cb_t out;
  void          *opaque;
  uint64_t       frames;        /* of its stream */
  uint64_t       packets;       /* given */
  uint64_t       gaps;          /* its input told */
} bbf_ts_t;

/* the probe: the streams of the GS input whose frames carry TS packets,
 * found once most of the first frames of a stream say so */

typedef struct bbf_probe {
  decap_found_cb_t   found;
  void              *opaque;
  decap_gs_count_t   count[DECAP_GS_PROBE_STREAMS];
  uint8_t            told[DECAP_GS_PROBE_STREAMS];
} bbf_probe_t;

static void *
bbf_ts_probe_open ( const decap_host_t *h, decap_found_cb_t found, void *opaque )
{
  bbf_probe_t *p = calloc(1, sizeof(*p));

  (void)h;
  if (p == NULL)
    return NULL;
  p->found = found;
  p->opaque = opaque;
  return p;
}

static void
bbf_ts_probe_feed ( void *probe, const decap_unit_t *u )
{
  bbf_probe_t *p = probe;
  const int i = decap_gs_count(p->count, u);

  if (i < 0 || p->told[i] || decap_gs_count_kind(&p->count[i]) != BBFRAME_KIND_TS)
    return;
  p->told[i] = 1;
  decap_gs_tell(p->found, p->opaque, i, &p->count[i], NULL, NULL);
}

static void
bbf_ts_probe_close ( void *probe )
{
  free(probe);
}

static void *
bbf_ts_open ( const decap_host_t *h, const char *address, decap_out_cb_t out, void *opaque )
{
  const int stream = decap_addr_stream(address);
  bbf_ts_t *b;

  (void)h;
  if (stream < -1)
    return NULL;
  b = calloc(1, sizeof(*b));
  if (b == NULL)
    return NULL;
  b->stream = stream;
  b->out = out;
  b->opaque = opaque;
  bbframe_ts_init(&b->bt);
  return b;
}

static void
bbf_ts_packet ( void *opaque, const uint8_t *ts )
{
  bbf_ts_t *b = opaque;
  const decap_unit_t u = { .data = ts, .len = 188, .stream = 0, .flags = 0 };

  b->packets++;
  b->out(b->opaque, &u);
}

static void
bbf_ts_feed ( void *inst, const decap_unit_t *u )
{
  bbf_ts_t *b = inst;

  if (u->stream != b->stream)
    return;
  /* a frame was lost: the user packet begun in the one before has no end.
   * (Counted after a first frame: a source may say so of the first one,
   * which comes after what it did not see) */
  if (u->flags & DECAP_UNIT_GAP) {
    b->gaps += b->frames != 0;
    b->bt.bt_synced = 0;
  }
  b->frames++;
  /* what came of a frame that lost packets: no user packet in it is whole
   * for certain. The frame after it tells the loss, which counts there */
  if (bbframe_frame_cut(u->data, u->len)) {
    b->bt.bt_synced = 0;
    return;
  }
  bbframe_frame_ts(&b->bt, u->data, u->len, bbf_ts_packet, b);
}

/* frames in, TS packets out; a gap after the first frame counts one (how
 * many frames it was the input does not say; a frame that came cut short is
 * that gap, not an error beside it); the frames dropped for their header or
 * a length (of the data field, of a user packet); the times the user
 * packets were in step again */
static int
bbf_ts_stats ( void *inst, decap_stats_t *st )
{
  const bbf_ts_t *b = inst;

  st->in = b->frames;
  st->out = b->packets;
  st->lost = b->gaps;
  st->errors = b->bt.bt_errors;
  st->resyncs = b->bt.bt_resyncs;
  return 0;
}

const decap_stage_t decap_stage_bbf_ts = {
  DECAP_STAGE_HEAD("bbf-ts", "TS", DECAP_GS, DECAP_TS),
  .probe_open  = bbf_ts_probe_open,
  .probe_feed  = bbf_ts_probe_feed,
  .probe_close = bbf_ts_probe_close,
  .open        = bbf_ts_open,
  .feed        = bbf_ts_feed,
  .close       = free,
  .stats       = bbf_ts_stats,
};
