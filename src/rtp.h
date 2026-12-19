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

#ifndef TVH_DECAP_RTP_H
#define TVH_DECAP_RTP_H

#include <stddef.h>
#include <stdint.h>

/*
 * RTP (RFC 3550): the header of a packet, and its two counters - the
 * sequence number and the time stamp - followed past their 16 and 32 bits,
 * over packets that are missing and over a sender that starts again.
 */

typedef struct rtp_packet {
  uint8_t        pt;
  int            marker;
  uint16_t       seq;
  uint32_t       ts;
  uint32_t       ssrc;
  const uint8_t *pl;
  size_t         pll;
} rtp_packet_t;

/* a UDP payload is an RTP packet (version 2, not RTCP) with something in
 * it: 1 */
int rtp_parse ( const uint8_t *d, size_t n, rtp_packet_t *r );

/* ---- the sequence numbers of a source ---------------------------------- */

typedef struct rtp_seq {
  int      set;
  uint16_t next;          /* the number expected */
  int      odd_set;       /* the packet before was far from it: */
  uint16_t odd;           /* ... the number that would follow that one */
} rtp_seq_t;

typedef enum {
  RTP_SEQ_NEXT,           /* goes on (with *lost missing before it) */
  RTP_SEQ_DROP,           /* late, twice, or far off and alone: not to be used */
  RTP_SEQ_ANEW,           /* the second in a row far off: the numbers go on from there */
} rtp_seq_kind_t;

/* as appendix A.1 has it: up to 3000 may be missing, up to 100 late; what is
 * farther off counts when the next packet follows it */
rtp_seq_kind_t rtp_seq_feed ( rtp_seq_t *s, uint16_t seq, unsigned *lost );

/* ---- the time stamps of a stream --------------------------------------- */

/* The time counted on from the first time stamp. It is never set back: where
 * the time stamps start anew it goes on 40 ms after the latest one, so a
 * time handed out before keeps its meaning. */
typedef struct rtp_clock {
  uint32_t rate;          /* ticks a second */
  int      set;
  uint32_t last;          /* the time stamp of the last packet ... */
  int64_t  ext;           /* ... counted on */
  int64_t  ext_max;       /* the latest one (a picture may come before older ones) */
} rtp_clock_t;

/* the time stamp of a packet; anew: another source, they start anew for
 * certain. So they do with a step of more than 10 s, or one back of more
 * than a second. 1: they did */
int  rtp_clock_feed ( rtp_clock_t *c, uint32_t ts, int anew );

/* a time stamp near the last one (a half round of the 32 bits) */
int64_t rtp_clock_at ( const rtp_clock_t *c, uint32_t ts );

/* the time from now on so many ticks later (or earlier) */
void rtp_clock_move ( rtp_clock_t *c, int64_t ticks );

#endif /* TVH_DECAP_RTP_H */
