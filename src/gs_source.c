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

#include "gs_source.h"

#include <stdlib.h>
#include <string.h>

decap_gs_source_t *
decap_gs_source_create ( decap_out_cb_t out, void *opaque )
{
  decap_gs_source_t *s = calloc(1, sizeof(*s));

  if (s == NULL)
    return NULL;
  s->out = out;
  s->opaque = opaque;
  s->last = -1;
  bbframe_split_init(&s->bs, -1);
  return s;
}

void
decap_gs_source_destroy ( decap_gs_source_t *s )
{
  free(s);
}

int
decap_gs_source_counter ( const decap_gs_source_t *s )
{
  return s->order == DECAP_GS_ORDER_COUNTER;
}

/* a frame that did not get whole is counted by the splitter: it was one of
 * the stream begun before this packet (cur). One of which only later
 * packets came is of a stream not known: a single stream has a gap then,
 * the streams of a multistream input tell a lost frame by what follows
 * (SYNCD, the length of a GSE packet) - marking all of them would cost each
 * one a packet for every frame of any other one that was lost */
static void
gs_source_lost ( decap_gs_source_t *s, int cur )
{
  if (s->bs.bs_orphans != s->orphans) {
    s->orphans = s->bs.bs_orphans;
    s->gap_any = 1;
  }
  if (s->bs.bs_ts.bt_errors == s->lost)
    return;
  s->lost = s->bs.bs_ts.bt_errors;
  s->gap_any = 1;
  if (cur >= 0)
    s->gap[cur & 0xff] = 1;
}

/* the number of a frame after the one before; after as many steps as it
 * takes, what the numbers are */
static void
gs_source_follow ( decap_gs_source_t *s, uint8_t isi )
{
  const uint8_t step = (uint8_t)(isi - s->last);
  int values = 0;
  int i;

  s->seen[isi >> 3] |= (uint8_t)(1 << (isi & 7));
  if (s->last >= 0) {
    s->pairs++;
    if (step >= 1 && step <= 127)
      s->forward++;
    else if (step >= 128)
      s->back++;
  }
  s->last = isi;
  if (s->pairs < DECAP_GS_ORDER_PAIRS)
    return;
  for (i = 0; i < 256; i++)
    values += (s->seen[i >> 3] >> (i & 7)) & 1;
  s->order = values >= DECAP_GS_ORDER_VALUES &&
             s->forward * 100 >= s->pairs * DECAP_GS_ORDER_PERCENT &&
             s->back <= DECAP_GS_ORDER_BACK
             ? DECAP_GS_ORDER_COUNTER : DECAP_GS_ORDER_STREAMS;
}

static void
gs_source_frame ( void *opaque, const uint8_t *frame, size_t len, int isi )
{
  decap_gs_source_t *s = opaque;
  decap_unit_t u = { .data = frame, .len = len, .stream = isi & 0xff, .flags = 0 };
  int gap;

  gs_source_lost(s, s->cur);
  /* MATYPE-1 tells a single input stream: its second byte is no stream then */
  if (len && (frame[0] & 0x20)) {
    u.stream = -1;
  } else {
    if (s->order == DECAP_GS_ORDER_UNKNOWN)
      gs_source_follow(s, (uint8_t)isi);
    if (s->order == DECAP_GS_ORDER_COUNTER)
      u.stream = -1;
  }
  /* a single stream - by MATYPE-1, or one whose number counts the frames -
   * has a gap after any frame lost: its MATYPE-2 says nothing (reserved, or
   * a counter that went on) */
  if (u.stream < 0) {
    gap = s->gap_any;
  } else {
    gap = s->gap[isi & 0xff];
  }
  s->gap[isi & 0xff] = 0;
  s->gap_any = 0;
  if (gap)
    u.flags = DECAP_UNIT_GAP;
  s->out(s->opaque, &u);
}

void
decap_gs_source_packet ( decap_gs_source_t *s, const uint8_t *pkt )
{
  s->cur = s->bs.bs_cur;
  bbframe_split_frames(&s->bs, pkt, gs_source_frame, s);
  gs_source_lost(s, s->cur);
}
