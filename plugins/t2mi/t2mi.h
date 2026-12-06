/*
 *  Tvheadend - a TS carried in a PID of another TS (T2-MI, data piping)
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

#ifndef __TVH_T2MI_H__
#define __TVH_T2MI_H__

#include "bbframe.h"

/*
 * The payload of the packets of a PID (EN 301 192 data piping) carries
 *  - T2-MI packets (TS 102 773), the feed of DVB-T2 transmitters: the
 *    BBFrames of the PLPs of a T2 multiplex. A packet starts where the
 *    pointer field of a packet with PUSI points; its CRC-32 covers header
 *    and payload. The frames of all PLPs go out as they come, each with its
 *    PLP and a mark when something was lost before it.
 *  - or the TS itself, its packets one after the other (plain piping).
 * Which of them a PID has the caller says. (tvheadend's parser before the
 * stages, which also told the format and made the TS of one PLP, is in
 * test/orig: the reference of the tests.) No tvheadend dependency: usable
 * offline.
 */

#define T2MI_FORMAT_T2MI    1
#define T2MI_FORMAT_PIPING  2

/* the largest T2-MI packet: header, payload (its length in bits: 16 bit),
 * CRC-32 */
#define T2MI_HEADER       6
#define T2MI_PACKET_MAX   (T2MI_HEADER + 8192 + 4)

/* a BBFrame of a PLP (header and data field); gap: T2-MI packets were lost
 * since the last frame of this PLP */
typedef void (*t2mi_frame_cb_t)(void *opaque, int plp, const uint8_t *frame,
                                size_t len, int gap);

typedef struct t2mi {
  int       tm_format;
  t2mi_frame_cb_t tm_frame_cb; /* T2-MI: the frames of all PLPs */
  bbframe_ts_cb_t tm_ts_cb;    /* piping: the packets of the TS */
  void     *tm_opaque;
  uint32_t  tm_gap[8];      /* the PLPs whose next frame follows a loss, a bit each */
  int       tm_cc;          /* the continuity counter of the PID, -1 */

  /* T2-MI */
  int       tm_stream_id;   /* the T2-MI stream taken (t2mi_stream_id of the header):
                             * the first one seen, -1 none yet */
  uint8_t   tm_pkt[T2MI_PACKET_MAX + 184];
  size_t    tm_pkt_len;
  int       tm_pkt_sync;    /* the start of a packet was seen */
  int       tm_count;       /* the packet_count of the packet before, -1 */
  int       tm_num_plp;     /* how many PLPs the T2 signal has, by its L1 (NUM_PLP of
                             * an L1-current packet); 0: none seen yet */

  /* plain piping */
  uint8_t   tm_pipe[2 * 188];
  size_t    tm_pipe_len;
  int       tm_pipe_sync;

  /* what came */
  uint64_t  tm_in;          /* packets of the PID */
  uint64_t  tm_packets;     /* T2-MI packets with a good CRC, of the stream taken */
  uint64_t  tm_crc_errors;  /* T2-MI packets with a wrong CRC */
  uint64_t  tm_lost;        /* T2-MI packets missing by their count (not those
                               with a wrong CRC); piping: packets of the PID
                               missing by its continuity counter */
  unsigned  tm_crc_since;   /* T2-MI packets with a wrong CRC since a good one */
  int       tm_found;       /* the start of a packet (piping: the sync bytes)
                               was found once */
  uint64_t  tm_resyncs;     /* ... and again after it was lost */
} t2mi_t;

/* a PID of T2-MI: its frames to cb */
void t2mi_init_t2mi ( t2mi_t *tm, t2mi_frame_cb_t cb, void *opaque );

/* a PID with a TS piped in it: its packets to cb */
void t2mi_init_piping ( t2mi_t *tm, bbframe_ts_cb_t cb, void *opaque );

/* a packet of the PID (188 bytes, not scrambled) */
void t2mi_packet ( t2mi_t *tm, const uint8_t *ts );

#endif /* __TVH_T2MI_H__ */
