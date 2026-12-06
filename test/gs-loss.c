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
 * The GS source (decap_gs_source_packet()) where the packets of the driver
 * lose the end of one frame and the start of the next: the first goes out
 * cut short, nothing of the second is put to it, and the next frame of the
 * stream says that something was lost - for an input stream of several, and
 * for a single one whose MATYPE-2 goes up with each frame. A frame whose
 * first packet has a broken header is lost as one whose first packet did not
 * come. And what the stages count of the frame cut short and the gap after
 * it: one frame lost, no error beside it. Packets of the Neumo driver,
 * built here.
 */

#include "tvh_decap_host.h"

#include <stdio.h>
#include <string.h>

#define DATA 600                /* a data field: four packets */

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

/* what the data field of a frame is filled with */
enum { FILL_VALUE, FILL_GSE, FILL_TS };

/* the packets of a frame (MATYPE, data of the value v - or whole GSE packets
 * of 50 bytes, or the bytes of TS packets with v in them): *n of them */
static void
frame_packets_of ( uint8_t pk[][188], int *n, uint8_t matype1, uint8_t matype2, uint8_t v, int fill )
{
  uint8_t f[10 + DATA];
  size_t off = 0;
  size_t len;
  size_t i;
  int k = 0;

  memset(f, 0, sizeof(f));
  f[0] = matype1;
  f[1] = matype2;
  f[4] = (DATA * 8) >> 8;
  f[5] = (DATA * 8) & 0xff;
  if (fill == FILL_TS) {
    f[2] = (188 * 8) >> 8;
    f[3] = (188 * 8) & 0xff;
    f[6] = 0x47;
  }
  f[9] = crc8(f, 9);
  memset(f + 10, v, DATA);
  if (fill == FILL_GSE) {
    for (i = 0; i + 50 <= DATA; i += 50) {
      f[10 + i] = 0x80 | 0x40 | 0x20;       /* start, end, a broadcast label */
      f[11 + i] = 48;
      f[12 + i] = 0x08;                     /* IPv4 */
      f[13 + i] = 0x00;
      f[14 + i] = 0x45;
    }
  }
  while (off < sizeof(f)) {
    memset(pk[k], 0xff, 188);
    pk[k][0] = 0x47;
    pk[k][1] = DECAP_GS_PID >> 8;
    pk[k][2] = DECAP_GS_PID & 0xff;
    pk[k][5] = 0x80;
    pk[k][6] = 0x00;
    if (k == 0) {
      len = sizeof(f) < 179 ? sizeof(f) : 179;
      pk[k][7] = (uint8_t)(1 + len);
      pk[k][8] = 0xb8;
      memcpy(pk[k] + 9, f, len);
    } else {
      len = sizeof(f) - off < 179 ? sizeof(f) - off : 179;
      pk[k][7] = (uint8_t)(1 + len);
      pk[k][8] = (uint8_t)k;
      memcpy(pk[k] + 9, f + off, len);
    }
    off += len;
    k++;
  }
  *n = k;
}

static void
frame_packets ( uint8_t pk[][188], int *n, uint8_t matype1, uint8_t matype2, uint8_t v )
{
  frame_packets_of(pk, n, matype1, matype2, v, FILL_VALUE);
}

typedef struct seen {
  int    units;
  size_t len[8];
  int    stream[8];
  int    gap[8];
  int    mixed[8];              /* bytes of two frames in it */
} seen_t;

static void
unit ( void *opaque, const decap_unit_t *u )
{
  seen_t *s = opaque;
  size_t i;

  if (s->units == 8)
    return;
  s->len[s->units] = u->len;
  s->stream[s->units] = u->stream;
  s->gap[s->units] = (u->flags & DECAP_UNIT_GAP) != 0;
  for (i = 11; i < u->len; i++)
    if (u->data[i] != u->data[10])
      s->mixed[s->units] = 1;
  s->units++;
}

static int fails;

static void
expect ( const char *what, long got, long want )
{
  if (got == want)
    return;
  fprintf(stderr, "gs-loss: %s: %ld, expected %ld\n", what, got, want);
  fails++;
}

/* frames A, B, C of the streams a, b, c (MATYPE-1 m); the last packet of A
 * and the first of B are lost */
static void
run ( const char *what, uint8_t m, uint8_t a, uint8_t b, uint8_t c, int want_stream )
{
  uint8_t pa[8][188], pb[8][188], pc[8][188];
  decap_gs_source_t *s;
  seen_t seen;
  char t[96];
  int na;
  int nb;
  int nc;
  int cc = 0;
  int i;

  memset(&seen, 0, sizeof(seen));
  frame_packets(pa, &na, m, a, 0xaa);
  frame_packets(pb, &nb, m, b, 0xbb);
  frame_packets(pc, &nc, m, c, 0xcc);
  if ((s = decap_gs_source_create(unit, &seen)) == NULL) {
    fails++;
    return;
  }
  for (i = 0; i < na - 1; i++, cc++) {
    pa[i][3] = (uint8_t)(0x10 | (cc & 15));
    decap_gs_source_packet(s, pa[i]);
  }
  cc += 2;
  for (i = 1; i < nb; i++, cc++) {
    pb[i][3] = (uint8_t)(0x10 | (cc & 15));
    decap_gs_source_packet(s, pb[i]);
  }
  for (i = 0; i < nc; i++, cc++) {
    pc[i][3] = (uint8_t)(0x10 | (cc & 15));
    decap_gs_source_packet(s, pc[i]);
  }
  decap_gs_source_destroy(s);

  snprintf(t, sizeof(t), "%s: frames out", what);
  expect(t, seen.units, 2);
  snprintf(t, sizeof(t), "%s: the first cut short", what);
  expect(t, seen.len[0] < 10 + DATA && seen.len[0] > 10, 1);
  snprintf(t, sizeof(t), "%s: ... with nothing of the second", what);
  expect(t, seen.mixed[0], 0);
  snprintf(t, sizeof(t), "%s: the third whole", what);
  expect(t, (long)seen.len[1], 10 + DATA);
  snprintf(t, sizeof(t), "%s: ... of its stream", what);
  expect(t, seen.stream[1], want_stream);
  snprintf(t, sizeof(t), "%s: ... with a gap before it", what);
  expect(t, seen.gap[1], 1);
}

/* frames A, B, C of a single stream; the first packet of B comes with a
 * broken header: B is lost, and C says so */
static void
run_bad_start ( void )
{
  uint8_t pa[8][188], pb[8][188], pc[8][188];
  decap_gs_source_t *s;
  seen_t seen;
  int na;
  int nb;
  int nc;
  int cc = 0;
  int i;

  memset(&seen, 0, sizeof(seen));
  frame_packets(pa, &na, 0x72, 40, 0xaa);
  frame_packets(pb, &nb, 0x72, 41, 0xbb);
  frame_packets(pc, &nc, 0x72, 42, 0xcc);
  pb[0][9 + 4] ^= 0x10;                 /* a bit of its DFL: the CRC-8 of the header fails */
  if ((s = decap_gs_source_create(unit, &seen)) == NULL) {
    fails++;
    return;
  }
  for (i = 0; i < na; i++, cc++) {
    pa[i][3] = (uint8_t)(0x10 | (cc & 15));
    decap_gs_source_packet(s, pa[i]);
  }
  for (i = 0; i < nb; i++, cc++) {
    pb[i][3] = (uint8_t)(0x10 | (cc & 15));
    decap_gs_source_packet(s, pb[i]);
  }
  for (i = 0; i < nc; i++, cc++) {
    pc[i][3] = (uint8_t)(0x10 | (cc & 15));
    decap_gs_source_packet(s, pc[i]);
  }
  decap_gs_source_destroy(s);

  expect("broken header: frames out", seen.units, 2);
  expect("broken header: the first whole", (long)seen.len[0], 10 + DATA);
  expect("broken header: ... with no gap before it", seen.gap[0], 0);
  expect("broken header: the third whole", (long)seen.len[1], 10 + DATA);
  expect("broken header: ... with nothing of the second", seen.mixed[1], 0);
  expect("broken header: ... with a gap before it", seen.gap[1], 1);
}

typedef struct fed {
  const decap_stage_t *st;
  void                *inst;
  long                 out;
} fed_t;

static void
fed_unit ( void *opaque, const decap_unit_t *u )
{
  fed_t *f = opaque;

  f->st->feed(f->inst, u);
}

static void
fed_out ( void *opaque, const decap_unit_t *u )
{
  fed_t *f = opaque;

  (void)u;
  f->out++;
}

/* frames A, B, C, D of a single stream into a stage; the last packet of B
 * and the first of C are lost: B comes cut short, D with a gap. The stage
 * counts a frame lost, and no error for the one cut short */
static void
run_counted ( const char *stage, int fill, uint8_t m )
{
  uint8_t pk[4][8][188];
  decap_gs_source_t *s;
  decap_stats_t c;
  fed_t fed = { .out = 0 };
  char t[96];
  int n[4];
  int cc = 0;
  int f;
  int i;

  if ((fed.st = decap_stage_find(stage)) == NULL ||
      (fed.inst = fed.st->open(NULL, "", fed_out, &fed)) == NULL ||
      (s = decap_gs_source_create(fed_unit, &fed)) == NULL) {
    fprintf(stderr, "gs-loss: no stage %s\n", stage);
    fails++;
    return;
  }
  for (f = 0; f < 4; f++) {
    frame_packets_of(pk[f], &n[f], m, (uint8_t)(40 + f), (uint8_t)(0xa0 + f), fill);
    if (f == 2)
      cc += 2;
    for (i = f == 2; i < n[f] - (f == 1); i++, cc++) {
      pk[f][i][3] = (uint8_t)(0x10 | (cc & 15));
      decap_gs_source_packet(s, pk[f][i]);
    }
  }
  decap_gs_source_destroy(s);
  memset(&c, 0, sizeof(c));
  if (!DECAP_STAGE_HAS(fed.st, stats) || fed.st->stats(fed.inst, &c)) {
    fprintf(stderr, "gs-loss: %s: no stats\n", stage);
    fails++;
  }
  fed.st->close(fed.inst);
  snprintf(t, sizeof(t), "%s: frames taken", stage);
  expect(t, (long)c.in, 3);
  snprintf(t, sizeof(t), "%s: counted lost", stage);
  expect(t, (long)c.lost, 1);
  snprintf(t, sizeof(t), "%s: counted as errors", stage);
  expect(t, (long)c.errors, 0);
  snprintf(t, sizeof(t), "%s: gave something", stage);
  expect(t, fed.out > 0, 1);
}

int
main ( void )
{
  /* input streams 5 and 7 of a multistream transponder (GSE, MATYPE-1 0x52) */
  run("multistream", 0x52, 5, 7, 5, 5);
  /* a single stream whose MATYPE-2 goes up with each frame (0x72) */
  run("single stream", 0x72, 40, 41, 42, -1);
  run_bad_start();
  /* (single streams: continuous GSE, and a TS in normal mode) */
  run_counted("gse", FILL_GSE, 0x72);
  run_counted("bbf-ts", FILL_TS, 0xf2);
  if (fails)
    return 1;
  printf("gs-loss: ok\n");
  return 0;
}
