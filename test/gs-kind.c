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

/*
 * The probes of a GS input on a stream with frames of both kinds: what its
 * first frames are decides once, for the two probes, so one of them tells
 * the stream and the other one does not - whatever comes after. Before,
 * each probe asked the counts as they stood and held its own answer: with
 * four frames of GSE among the first eight bbf-ts told the stream, and gse
 * told it too when the ninth was one of GSE. Frames built here.
 */

#include "tvh_decap_host.h"

#include <stdio.h>
#include <string.h>

static uint8_t
crc8 ( const uint8_t *p, int len )
{
  uint8_t c = 0;
  int i;

  while (len-- > 0) {
    c ^= *p++;
    for (i = 0; i < 8; i++)
      c = (c & 0x80) ? (uint8_t)((c << 1) ^ 0xd5) : (uint8_t)(c << 1);
  }
  return c;
}

/* a frame of the single stream: of TS packets, or of continuous GSE */
static void
frame ( uint8_t *f, int gse )
{
  memset(f, 0, 10 + 188);
  f[0] = gse ? 0x72 : 0xf2;
  if (!gse) {
    f[2] = (188 * 8) >> 8;
    f[3] = (188 * 8) & 0xff;
    f[6] = 0x47;
  }
  f[4] = (188 * 8) >> 8;
  f[5] = (188 * 8) & 0xff;
  f[9] = crc8(f, 9);
}

static void
found ( void *opaque, const decap_found_t *f )
{
  (void)f;
  ++*(int *)opaque;
}

static int fails;

/* the first eight frames with ngse of GSE (in turn with the others), then
 * 24 of the kind `then`: which probe tells the stream */
static void
run ( const char *what, int ngse, int then, int want_gse, int want_ts )
{
  const decap_stage_t *sg = decap_stage_find("gse");
  const decap_stage_t *st = decap_stage_find("bbf-ts");
  decap_unit_t u = { .stream = -1, .flags = 0, .len = 10 + 188 };
  uint8_t f[10 + 188];
  int told_gse = 0, told_ts = 0;
  void *pg, *pt;
  int i;

  if (sg == NULL || st == NULL ||
      (pg = sg->probe_open(NULL, found, &told_gse)) == NULL ||
      (pt = st->probe_open(NULL, found, &told_ts)) == NULL) {
    fails++;
    return;
  }
  u.data = f;
  for (i = 0; i < 32; i++) {
    frame(f, i < 8 ? (i & 1 ? i / 2 < ngse : 0) || (ngse > 4 && i / 2 < ngse - 4) : then);
    sg->probe_feed(pg, &u);
    st->probe_feed(pt, &u);
  }
  /* (told while it is fed; a probe may tell again when it closes) */
  if ((told_gse != 0) != want_gse || (told_ts != 0) != want_ts) {
    fprintf(stderr, "gs-kind: %s: gse told %d, bbf-ts told %d; expected %d and %d\n",
            what, told_gse != 0, told_ts != 0, want_gse, want_ts);
    fails++;
  }
  sg->probe_close(pg);
  st->probe_close(pt);
}

int
main ( void )
{
  run("all TS", 0, 0, 0, 1);
  run("all GSE", 8, 1, 1, 0);
  /* half of the first eight GSE: a stream of TS packets, also when GSE follows */
  run("four of eight GSE, then GSE", 4, 1, 0, 1);
  /* most of the first eight GSE: a GSE stream, also when TS packets follow */
  run("six of eight GSE, then TS", 6, 0, 1, 0);
  if (fails)
    return 1;
  printf("gs-kind: ok\n");
  return 0;
}
