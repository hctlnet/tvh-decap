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
 * bbf-ts and the CRC-8 of the user packets of a TS in normal mode: a packet
 * whose bytes were changed after its CRC-8 was made comes out with the
 * transport error indicator - that packet, not the next one; the others
 * as they were. The last packet waits for the CRC-8 in the one after it.
 * And what the stage counts (stats()): the frames, the packets, a frame
 * with a bad header, a gap and the times it was in step again. Frames built
 * here.
 */

#include "tvh_decap_host.h"

#include <stdio.h>
#include <string.h>

#define PACKETS 20
#define DFL     1000
#define BAD     7

static uint8_t
crc8 ( const uint8_t *p, size_t len )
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

static uint8_t ts[PACKETS][188];
static int got;
static int tei_at = -1;
static int teis;
static int same = 1;

static void
packet ( void *opaque, const decap_unit_t *u )
{
  (void)opaque;
  if (got < PACKETS) {
    if (u->data[1] & 0x80) {
      teis++;
      tei_at = got;
    }
    if (memcmp(u->data + 2, ts[got] + 2, 186) || (u->data[1] & 0x7f) != ts[got][1])
      same = 0;
  }
  got++;
}

/* the user packets ups (len bytes) in frames of dfl bytes to the stage: the
 * header of frame bad broken, frame gap with DECAP_UNIT_GAP (-1: none) */
static void
frames ( const decap_stage_t *st, void *inst, const uint8_t *ups, size_t len, size_t dfl,
         int bad, int gap )
{
  decap_unit_t u = { .stream = -1, .flags = 0 };
  uint8_t f[10 + DFL];
  size_t pos;
  size_t n;
  int k;

  for (pos = 0, k = 0; pos < len; pos += n, k++) {
    n = len - pos < dfl ? len - pos : dfl;
    memset(f, 0, 10);
    f[0] = 0xf2;                /* a TS, single input stream, normal mode */
    f[2] = (188 * 8) >> 8;
    f[3] = (188 * 8) & 0xff;
    f[4] = (uint8_t)((n * 8) >> 8);
    f[5] = (uint8_t)(n * 8);
    f[6] = 0x47;
    f[7] = (uint8_t)((((188 - pos % 188) % 188) * 8) >> 8);
    f[8] = (uint8_t)(((188 - pos % 188) % 188) * 8);
    f[9] = crc8(f, 9) ^ (k == bad ? 0x80 : 0);
    memcpy(f + 10, ups + pos, n);
    u.data = f;
    u.len = 10 + n;
    u.flags = k == gap ? DECAP_UNIT_GAP : 0;
    st->feed(inst, &u);
  }
}

/* what the stage counted, as expected */
static int
counted ( const decap_stage_t *st, void *inst, const char *what, uint64_t in, uint64_t out,
          uint64_t lost, uint64_t errors, uint64_t resyncs )
{
  decap_stats_t c;

  if (!DECAP_STAGE_HAS(st, stats) || st->stats(inst, &c)) {
    fprintf(stderr, "bbf-crc: %s: no stats\n", what);
    return 1;
  }
  if (c.in == in && c.out == out && c.lost == lost && c.errors == errors && c.resyncs == resyncs)
    return 0;
  fprintf(stderr, "bbf-crc: %s: counted %llu in, %llu out, %llu lost, %llu errors, %llu resyncs; "
          "expected %llu, %llu, %llu, %llu, %llu\n", what, (unsigned long long)c.in,
          (unsigned long long)c.out, (unsigned long long)c.lost, (unsigned long long)c.errors,
          (unsigned long long)c.resyncs, (unsigned long long)in, (unsigned long long)out,
          (unsigned long long)lost, (unsigned long long)errors, (unsigned long long)resyncs);
  return 1;
}

int
main ( void )
{
  static uint8_t ups[PACKETS * 188];
  const decap_stage_t *st = decap_stage_find("bbf-ts");
  void *inst;
  int i;

  for (i = 0; i < PACKETS; i++) {
    memset(ts[i], i, 188);
    ts[i][0] = 0x47;
    ts[i][1] = 0x01;
    ts[i][2] = 0x00;
    ts[i][3] = (uint8_t)(0x10 | (i & 15));
    ups[i * 188] = i ? crc8(ts[i - 1] + 1, 187) : 0;
    memcpy(ups + i * 188 + 1, ts[i] + 1, 187);
  }
  /* a byte of a packet changed on the way, after its CRC-8 was made */
  ups[BAD * 188 + 100] ^= 0x10;
  ts[BAD][100] ^= 0x10;
  if (st == NULL || (inst = st->open(NULL, "", packet, NULL)) == NULL)
    return 2;
  frames(st, inst, ups, sizeof(ups), DFL, -1, -1);
  /* (4 frames; the packet with TEI is given, not dropped) */
  i = counted(st, inst, "a clean stream", 4, PACKETS - 1, 0, 0, 0);
  st->close(inst);
  if (got != PACKETS - 1 || teis != 1 || tei_at != BAD || !same) {
    fprintf(stderr, "bbf-crc: %d packets, %d with TEI (the first: %d), %s; expected %d, one, %d, the same\n",
            got, teis, tei_at, same ? "the same" : "others", PACKETS - 1, BAD);
    return 1;
  }

  /* frames of 500 bytes: the third with a broken header, the sixth after a
   * gap - two times in step again, and the packets the stage gave counted */
  if ((inst = st->open(NULL, "", packet, NULL)) == NULL)
    return 2;
  got = 0;
  frames(st, inst, ups, sizeof(ups), 500, 2, 5);
  i |= counted(st, inst, "a broken header and a gap", 8, (uint64_t)got, 1, 1, 2);
  st->close(inst);
  /* ... a gap on the first frame is none of the stage's */
  if ((inst = st->open(NULL, "", packet, NULL)) == NULL)
    return 2;
  got = 0;
  frames(st, inst, ups, sizeof(ups), DFL, -1, 0);
  i |= counted(st, inst, "a gap on the first frame", 4, PACKETS - 1, 0, 0, 0);
  st->close(inst);
  if (i)
    return 1;
  printf("bbf-crc: ok\n");
  return 0;
}
