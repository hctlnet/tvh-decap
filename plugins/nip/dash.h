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

#ifndef NIP_DASH_H
#define NIP_DASH_H

#include <stddef.h>
#include <stdint.h>

#include "hls.h"

/*
 * MPEG-DASH manifests (ISO/IEC 23009-1, the DVB profile of ETSI TS 103 285)
 * as far as a receiver of DVB-NIP needs them: the representations of the
 * first period with their segment templates. Over FLUTE the segments come
 * as files, not on request: a file is told as a segment of a representation
 * by its address, which its template makes ($Number$ or $Time$ in it), and
 * the number (or time) in the address says its place.
 */

#define DASH_REPS 16

enum { DASH_OTHER = 0, DASH_VIDEO, DASH_AUDIO, DASH_TEXT };

typedef struct dash_rep {
  char     id[64];
  int      kind;                /* DASH_... */
  uint32_t bandwidth;
  int      width;
  int      height;
  char     codecs[64];
  char     lang[16];
  int      main;                /* its adaptation set has the role "main" */
  char     init[HLS_URL];       /* the initialisation segment, absolute; "" none */
  char     media[HLS_URL];      /* the template of the segments, absolute, all but
                                 * $Number$ / $Time$ filled in */
  uint32_t timescale;
  uint64_t duration;            /* of a segment in timescale units; 0 not said */
  uint64_t first_d;             /* SegmentTimeline: the duration of its first S */
  int      by_time;             /* the template has $Time$, not $Number$ */
} dash_rep_t;

typedef struct dash_mpd {
  int        nreps;
  dash_rep_t rep[DASH_REPS];
  int        encrypted;         /* a ContentProtection element in it */
} dash_mpd_t;

/* the text is an MPD */
int dash_is_mpd ( const char *txt, size_t n );

/* url: where the manifest itself is, for the addresses in it that are relative */
void dash_mpd ( const char *txt, size_t n, const char *url, dash_mpd_t *m );

/* location is a segment of the representation: its number (or time) in *num.
 * Both addresses are compared from their host on, as the files of a stream
 * do not all write the scheme the same way */
int dash_match ( const dash_rep_t *r, const char *location, uint64_t *num );

/* a time of the representation ($Time$) in microseconds: each has its own
 * time base */
uint64_t dash_us ( const dash_rep_t *r, uint64_t t );

/* how long a segment of the representation is, milliseconds; 0 not known */
uint32_t dash_ms ( const dash_rep_t *r );

#endif /* NIP_DASH_H */
