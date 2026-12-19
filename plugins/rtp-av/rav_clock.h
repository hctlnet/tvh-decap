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

#ifndef RAV_CLOCK_H
#define RAV_CLOCK_H

#include "rtp.h"

/*
 * Where the time stamps of one RTP stream are in the TS. The stream gets its
 * place once (rav_clock_anchor); from then on only its counted time moves,
 * never the place: a time handed out before (a frame in the encoder, say)
 * means the same after a sender started again.
 *
 * The sender reports of RTCP (RFC 3550 6.4.1) give a time stamp and the wall
 * clock then. With one of each of two streams, whose senders go by the same
 * wall clock, the one is put exactly where it belongs beside the other;
 * until then it is where it was when its packets came.
 */

#define RAV_APART 5             /* seconds: reports that put two streams farther from where they came are of
                                 * senders with clocks of their own */

typedef struct rav_report {
  int      set;
  uint32_t ssrc;
  double   ntp;                 /* s */
  uint32_t rtp;                 /* the time stamp then ... */
  int64_t  ext;                 /* ... counted on */
} rav_report_t;

typedef struct rav_clock {
  rtp_clock_t  rtp;
  uint32_t     ssrc;
  rav_report_t sr;              /* the last report of this source */
  rav_report_t sr_next;         /* one of another source: that may be the next one */
  int          anchored;        /* it has a place in the TS: */
  int64_t      ext_anchor;
  int64_t      pts_anchor;      /* 90 kHz */
  int          placed;          /* ... and is where it belongs beside the others */
} rav_clock_t;

/* a packet's source and time stamp; anew: they start anew for certain (they
 * do with another source, and with a jump). 1: they did */
int rav_clock_feed ( rav_clock_t *c, uint32_t ssrc, uint32_t ts, int anew );

/* a sender report; one without a wall clock (0) says nothing */
void rav_clock_report ( rav_clock_t *c, uint32_t ssrc, uint32_t ntp_s, uint32_t ntp_frac, uint32_t rtp );

/* the latest time stamp is at pts from now on */
void rav_clock_anchor ( rav_clock_t *c, int64_t pts );

/* the time in the TS: of a counted time stamp, of the latest one */
int64_t rav_clock_pts ( const rav_clock_t *c, int64_t ext );
int64_t rav_clock_now ( const rav_clock_t *c );

/* the stream so much (90 kHz) later from now on, or earlier */
void rav_clock_move ( rav_clock_t *c, int64_t pts );

typedef enum {
  RAV_SYNC_NONE,                /* not yet a report of both */
  RAV_SYNC_DONE,                /* it is where it belongs beside the other one */
  RAV_SYNC_APART,               /* their reports are of clocks too far apart (*apart seconds) */
} rav_sync_t;

rav_sync_t rav_clock_sync ( rav_clock_t *c, const rav_clock_t *base, double *apart );

#endif /* RAV_CLOCK_H */
