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
#ifndef NIP_GUIDE_H
#define NIP_GUIDE_H

#include <stddef.h>
#include <stdint.h>

/*
 * The content guide of a DVB-NIP stream for one service: the schedule of a
 * TV-Anytime document (ETSI TS 102 822-3-1 as DVB-I profiles it) read into
 * events, and those written as the sections of an EIT schedule
 * (EN 300 468), which is how a transport stream carries a guide.
 */

#define NIP_GUIDE_LANGS 4   /* languages a programme is described in, at most */

/* what a programme is called in a language */
typedef struct nip_prog_text {
  char  lang[4];          /* ISO 639-2, "und" not said */
  char *title;            /* UTF-8; NULL: none */
  char *second;           /* a secondary title */
  char *brief;            /* a short synopsis */
  char *text;             /* the longest other one */
} nip_prog_text_t;

/* a programme: what a schedule event shows */
typedef struct nip_prog {
  char           *crid;   /* its id in the document */
  nip_prog_text_t t[NIP_GUIDE_LANGS];
  int             nt;
  uint8_t         genre;  /* as a content descriptor has it (EN 300 468: two nibbles); 0 none */
  int             told;   /* the document describes it */
} nip_prog_t;

typedef struct nip_event {
  int64_t  start;         /* seconds since 1970, UTC */
  uint32_t duration;      /* seconds */
  int      prog;
} nip_event_t;

typedef struct nip_guide {
  nip_event_t *ev;        /* in the order of their start, no two of one start */
  int          nev;
  nip_prog_t  *prog;
  int          nprog;
} nip_guide_t;

/* the events of a service of a document are added to a guide (which starts
 * as zeroes): service is its id in the schedules, the serviceIDRef. Returns
 * how many events were added; -1 without memory */
int nip_guide_add ( nip_guide_t *g, const char *xml, size_t len, const char *service );
void nip_guide_clear ( nip_guide_t *g );

/* the sections of a transport stream */
typedef struct nip_eit {
  uint8_t **sec;
  size_t   *len;
  int       n;
  int       events;       /* in them */
  int       dropped;      /* that had no room: beyond the days a schedule has, or too many in three hours */
  int       untold;       /* left out: of a programme the document does not describe, or without a title */
  uint32_t  sum;          /* of the events of the last build, and the version of its sections: */
  int       version;      /* it goes on when they change (kept from one build to the next) */
} nip_eit_t;

/* the guide as EIT schedule sections of the actual transport stream, from
 * today on (days since 1970, UTC: its midnight is the start of the first
 * segment, events that ended before are left out); 0 without memory */
int nip_eit_build ( const nip_guide_t *g, uint16_t sid, uint16_t tsid, uint16_t onid, int64_t today,
                    nip_eit_t *e );
void nip_eit_clear ( nip_eit_t *e );

/* a time of a document ("2026-12-01T04:00:00Z", with a zone or a fraction)
 * as seconds since 1970; 0 when it is none. A duration ("PT1H30M") as
 * seconds */
int nip_iso_time ( const char *s, int64_t *t );
uint32_t nip_iso_duration ( const char *s );

#endif /* NIP_GUIDE_H */
