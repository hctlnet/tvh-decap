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

#include "gs_util.h"
#include "bbframe.h"
#include "tvh_decap_host.h"

#include <stdio.h>

int
decap_frame_is_gse ( const uint8_t *frame, size_t len )
{
  return bbframe_kind(frame, len) == BBFRAME_KIND_GSE;
}

int
decap_gs_count ( decap_gs_count_t *c, const decap_unit_t *u )
{
  decap_gs_count_t *s;

  if (u->stream < -1 || u->stream > 255 || u->len < BBFRAME_HEADER ||
      bbframe_header_mode(u->data) < 0)
    return -1;
  s = &c[u->stream + 1];
  s->frames++;
  s->plp = (u->flags & DECAP_UNIT_PLP) != 0;
  s->gse += decap_frame_is_gse(u->data, u->len);
  if (s->frames == DECAP_GS_PROBE_FRAMES)
    s->kind = s->gse * 2 > s->frames ? BBFRAME_KIND_GSE : BBFRAME_KIND_TS;
  return u->stream + 1;
}

int
decap_gs_count_kind ( const decap_gs_count_t *c )
{
  return c->kind;
}

void
decap_gs_tell ( decap_found_cb_t found, void *opaque, int index, const decap_gs_count_t *c,
                const char *info, const char *content )
{
  decap_found_t f = { .flags = DECAP_FOUND_CONTENT };
  char address[24] = "";
  char label[24] = "";

  if (index > 0) {
    snprintf(address, sizeof(address), "stream=%d", index - 1);
    snprintf(label, sizeof(label), "%s %d", c->plp ? "PLP" : "ISI", index - 1);
  }
  f.address = address;
  f.label = label;
  f.info = info;
  f.content = content;
  found(opaque, &f);
}

int
decap_gs_frame_plain_ts ( const uint8_t *frame, size_t len )
{
  if (len < BBFRAME_HEADER || bbframe_header_mode(frame) < 0)
    return -1;
  /* MATYPE-1: a TS (bits 7-6 both set) of a single input stream (bit 5);
   * and user packets - a continuous stream under that MATYPE is none */
  return (frame[0] & 0xe0) == 0xe0 && !decap_frame_is_gse(frame, len);
}
