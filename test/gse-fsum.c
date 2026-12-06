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
 * The gse stage on a stream whose frames end their data field with a CRC-32
 * of the frame (no part of the standard; a hub on 36E does it): the sum is
 * cut off - a full frame gives its packets and nothing counted as an error
 * -, a frame of such a stream with a wrong sum is left out and counted, and
 * a stream without such sums is read as before. And a single byte of
 * padding at the end of a data field (before the sum, or without one) is
 * padding, no packet cut off. A frame that comes cut short (it lost packets)
 * gives the packets that are whole. Frames of continuous GSE built here.
 */

#include "tvh_decap_host.h"
#include "../src/crc32.h"

#include <stdio.h>
#include <string.h>

#define DATA 104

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

/* a whole GSE packet (broadcast label, IPv4) of len bytes in all at p */
static void
gse_packet ( uint8_t *p, size_t len, uint8_t v )
{
  p[0] = (uint8_t)(0x80 | 0x40 | 0x20 | ((len - 2) >> 8));
  p[1] = (uint8_t)(len - 2);
  p[2] = 0x08;
  p[3] = 0x00;
  memset(p + 4, v, len - 4);
  p[4] = 0x45;
}

/* a frame of continuous GSE: its data field of DATA bytes holds packets of
 * 50 bytes - two when it is full (sum: with the CRC-32 behind them; full 2:
 * the second one byte shorter, a single byte of padding behind it), one and
 * padding else; sum 2: a sum that is wrong */
static void
frame ( uint8_t *f, int full, int sum, uint8_t v )
{
  const size_t body = sum ? DATA - 4 : DATA;
  uint32_t c;

  memset(f, 0, 10 + DATA);
  f[0] = 0x72;
  f[4] = (uint8_t)((DATA * 8) >> 8);
  f[5] = (uint8_t)(DATA * 8);
  f[9] = crc8(f, 9);
  gse_packet(f + 10, 50, v);
  if (full)
    gse_packet(f + 60, body - 50 - (full == 2), v);
  if (sum) {
    c = decap_crc32_mpeg(0xffffffffu, f + 10, body) ^ (sum == 2 ? 0x00010000u : 0);
    f[10 + body] = (uint8_t)(c >> 24);
    f[11 + body] = (uint8_t)(c >> 16);
    f[12 + body] = (uint8_t)(c >> 8);
    f[13 + body] = (uint8_t)c;
  }
}

static int datagrams;

static void
datagram ( void *opaque, const decap_unit_t *u )
{
  (void)opaque;
  (void)u;
  datagrams++;
}

static int
counted ( const decap_stage_t *st, void *inst, const char *what, uint64_t in, uint64_t out, uint64_t errors )
{
  decap_stats_t c;

  if (!DECAP_STAGE_HAS(st, stats) || st->stats(inst, &c)) {
    fprintf(stderr, "gse-fsum: %s: no stats\n", what);
    return 1;
  }
  if (c.in == in && c.out == out && c.errors == errors && c.lost == 0)
    return 0;
  fprintf(stderr, "gse-fsum: %s: counted %llu in, %llu out, %llu lost, %llu errors; expected %llu, %llu, 0, %llu\n",
          what, (unsigned long long)c.in, (unsigned long long)c.out, (unsigned long long)c.lost,
          (unsigned long long)c.errors, (unsigned long long)in, (unsigned long long)out, (unsigned long long)errors);
  return 1;
}

int
main ( void )
{
  const decap_stage_t *st = decap_stage_find("gse");
  decap_unit_t u = { .stream = -1, .flags = 0, .len = 10 + DATA };
  uint8_t f[10 + DATA];
  void *inst;
  int i;

  if (st == NULL)
    return 2;
  u.data = f;

  /* frames with a sum, full ones and ones with padding in turn: every
   * packet comes, nothing is counted as an error */
  if ((inst = st->open(NULL, "", datagram, NULL)) == NULL)
    return 2;
  for (i = 0; i < 20; i++) {
    frame(f, i & 1, 1, (uint8_t)(0x10 + i));
    st->feed(inst, &u);
  }
  if (counted(st, inst, "frames with a sum", 20, 30, 0))
    return 1;
  /* what came of a frame that lost packets (cut short, in the middle of
   * its second packet): its first packet comes, and nothing counts as an
   * error - the sum it would end with is not there to be wrong */
  frame(f, 1, 1, 0x40);
  u.len = 10 + 70;
  st->feed(inst, &u);
  u.len = 10 + DATA;
  if (counted(st, inst, "a frame cut short", 21, 31, 0))
    return 1;
  /* one whose sum is wrong is left out and counted; the stream goes on */
  frame(f, 1, 2, 0x55);
  st->feed(inst, &u);
  frame(f, 1, 1, 0x56);
  st->feed(inst, &u);
  if (counted(st, inst, "a frame with a wrong sum", 23, 33, 1))
    return 1;
  /* one byte of padding before the sum: its two packets, no error */
  frame(f, 2, 1, 0x57);
  st->feed(inst, &u);
  if (counted(st, inst, "a byte of padding before the sum", 24, 35, 1))
    return 1;
  st->close(inst);

  /* a stream without such sums: its frames as before - the two packets of a
   * full frame, the one of a frame with padding */
  datagrams = 0;
  if ((inst = st->open(NULL, "", datagram, NULL)) == NULL)
    return 2;
  for (i = 0; i < 20; i++) {
    frame(f, i & 1, 0, (uint8_t)(0x30 + i));
    st->feed(inst, &u);
  }
  if (counted(st, inst, "frames without a sum", 20, 30, 0))
    return 1;
  frame(f, 2, 0, 0x58);
  st->feed(inst, &u);
  if (counted(st, inst, "a byte of padding at the end of a data field", 21, 32, 0))
    return 1;
  st->close(inst);
  if (datagrams != 32) {
    fprintf(stderr, "gse-fsum: %d datagrams of a stream without sums, expected 32\n", datagrams);
    return 1;
  }
  printf("gse-fsum: ok\n");
  return 0;
}
