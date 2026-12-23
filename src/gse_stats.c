/*
 *  Tvheadend - what the GSE streams of BBFrames carry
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
 *  along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "gse_stats.h"
#include "bbframe.h"

#include <stdlib.h>
#include <string.h>

struct gse_stats {
  gse_t             *gse;        /* the decoder of the stream */
  gse_stats_result_t r;
};

gse_stats_t *
gse_stats_create ( void )
{
  gse_stats_t *gs = calloc(1, sizeof(*gs));

  if (gs == NULL)
    return NULL;
  if ((gs->gse = gse_create()) == NULL) {
    free(gs);
    return NULL;
  }
  return gs;
}

void
gse_stats_destroy ( gse_stats_t *gs )
{
  if (gs == NULL)
    return;
  gse_destroy(gs->gse);
  free(gs);
}

static void
gs_pdu_cb ( void *opaque, const gse_pdu_t *pdu )
{
  gse_stats_pdu(opaque, pdu);
}

void
gse_stats_frame ( gse_stats_t *gs, const uint8_t *frame, size_t len )
{
  /* GSE, as the stage takes it */
  if (bbframe_kind(frame, len) != BBFRAME_KIND_GSE)
    return;
  gse_bbframe(gs->gse, frame, len, gs_pdu_cb, gs);
}

static void
gs_proto ( gse_stats_t *gs, const gse_pdu_t *pdu, size_t ip4 )
{
  gse_stats_proto_t *p;
  int i;

  for (i = 0; i < gs->r.nprotos; i++)
    if (gs->r.protos[i].type == pdu->protocol_type)
      break;
  if (i == gs->r.nprotos) {
    if (i == GSE_STATS_PROTOS)
      return;
    gs->r.nprotos++;
    gs->r.protos[i].type = pdu->protocol_type;
  }
  p = &gs->r.protos[i];
  p->pdus++;
  p->bytes += pdu->len;
  p->ip4 += ip4;
}

void
gse_stats_pdu ( gse_stats_t *gs, const gse_pdu_t *pdu )
{
  const uint8_t *ip;
  size_t len = 0;
  int v6 = 0;

  ip = gse_pdu_ip(pdu, &len, &v6);
  gs_proto(gs, pdu, ip != NULL && !v6 ? len : 0);
  if (ip == NULL)
    return;
  if (v6)
    ip_stats_ipv6(&gs->r.ip, ip, len);
  else
    ip_stats_ipv4(&gs->r.ip, ip, len);
}

static int
gs_cmp_proto ( const void *a, const void *b )
{
  const gse_stats_proto_t *x = a, *y = b;
  return x->bytes == y->bytes ? 0 : x->bytes > y->bytes ? -1 : 1;
}

void
gse_stats_get ( gse_stats_t *gs, gse_stats_result_t *out )
{
  *out = gs->r;
  qsort(out->protos, out->nprotos, sizeof(out->protos[0]), gs_cmp_proto);
}
