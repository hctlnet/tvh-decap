/*
 *  Tvheadend - GSE (Generic Stream Encapsulation, TS 102 606-1)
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

#ifndef __TVH_GSE_H__
#define __TVH_GSE_H__

#include <stddef.h>
#include <stdint.h>

/*
 * The PDUs (IP packets, ...) of a GSE stream, from its BBFrames: GSE packets
 * in the data field of a frame (continuous GSE), or across frames (GSE-HEM,
 * DVB-S2X), with label re-use, put together from their fragments (CRC-32).
 * Plain computation: no tvheadend state, no locks.
 */

#define GSE_BBHEADER 10

typedef struct gse_pdu {
  uint16_t       protocol_type;  /* < 0x0600: an extension header */
  uint8_t        label[6];
  int            label_len;      /* 6, 3, 0 (broadcast) */
  int            fragmented;     /* put together from fragments */
  const uint8_t *data;
  size_t         len;
} gse_pdu_t;

typedef void (*gse_pdu_cb_t) ( void *opaque, const gse_pdu_t *pdu );

/*
 * The IP datagram a PDU is, or holds. A PDU of the type of IPv4 or of IPv6
 * is one. One of the type 0x0002, as the hubs of VSAT networks send it (not
 * what the registry of the types means by that number), holds one behind a
 * header of 3 bytes - as it is, or in an Ethernet frame - and has 2 bytes
 * after it. Such a PDU is taken by what is in it, not by its type: an IPv4
 * header whose checksum is right and whose total length is, with those 2
 * bytes, what is left of the PDU. NULL: the PDU is no datagram and holds
 * none; else the datagram, its length and whether it is IPv6.
 */
const uint8_t *gse_pdu_ip ( const gse_pdu_t *pdu, size_t *len, int *v6 );

typedef struct gse_counts {
  uint64_t frames;               /* BBFrames taken */
  uint64_t crc_errors;           /* PDUs whose CRC-32 was wrong */
  uint64_t length_errors;        /* PDUs far longer than their total length */
  uint64_t corrupt;              /* data that was no GSE packet */
  uint64_t dropped;              /* PDUs begun that the fragment buffers had
                                    no room for */
  uint64_t hem_resyncs;          /* GSE-HEM: the packets were found again at
                                    SYNCD, after they were in step once */
  uint64_t frame_sums;           /* frames whose data field ended with a
                                    CRC-32 of its own, right: cut off */
  uint64_t frame_sum_errors;     /* frames of a stream with such sums whose
                                    sum was wrong: left out */
} gse_counts_t;

typedef struct gse gse_t;

gse_t *gse_create ( void );
void   gse_destroy ( gse_t *g );

/* a BBFrame: its 10 header bytes and its data field (len bytes in all; what
 * is behind the DFL of its header is padding); its PDUs go to cb */
void   gse_bbframe ( gse_t *g, const uint8_t *frame, size_t len,
                     gse_pdu_cb_t cb, void *opaque );

/* a frame was lost before the next one: a GSE-HEM packet begun before it
 * does not go on there, the packets are found again at SYNCD (PDUs in
 * fragments keep what they have: their CRC-32 tells whether a fragment of
 * them was lost) */
void   gse_gap ( gse_t *g );

const gse_counts_t *gse_counts ( const gse_t *g );

/* the bytes the decoder holds for PDUs and packets not whole yet: bounded,
 * whatever a stream sends */
size_t gse_buffered ( const gse_t *g );

#endif /* __TVH_GSE_H__ */
