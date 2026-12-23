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

#ifndef __TVH_GSE_STATS_H__
#define __TVH_GSE_STATS_H__

#include "gse.h"
#include "ip_stats.h"

/*
 * What the PDUs of a GSE stream (continuous, GSE-HEM) are, from its
 * BBFrames: their protocol types, and what the datagrams carry that they
 * are or hold (gse_pdu_ip(), ip_stats.h) - what the info line of a find says.
 * Plain computation: no tvheadend state, no locks.
 */

#define GSE_STATS_PROTOS 16

typedef struct gse_stats_proto {
  uint16_t type;
  uint64_t pdus, bytes;
  uint64_t ip4;         /* of the bytes: the IPv4 datagrams its PDUs are or hold */
} gse_stats_proto_t;

typedef struct gse_stats_result {
  int               nprotos;        /* 0: no PDU came */
  gse_stats_proto_t protos[GSE_STATS_PROTOS];   /* by bytes, the most first */
  ip_stats_t        ip;             /* of the PDUs that are IP, or hold it */
} gse_stats_result_t;

typedef struct gse_stats gse_stats_t;

gse_stats_t *gse_stats_create ( void );
void gse_stats_destroy ( gse_stats_t *gs );

/* a BBFrame (header and data field, len bytes) of the stream */
void gse_stats_frame ( gse_stats_t *gs, const uint8_t *frame, size_t len );

/* a PDU (the decoder of gse.c gives them) */
void gse_stats_pdu ( gse_stats_t *gs, const gse_pdu_t *pdu );

void gse_stats_get ( gse_stats_t *gs, gse_stats_result_t *out );

#endif /* __TVH_GSE_STATS_H__ */
