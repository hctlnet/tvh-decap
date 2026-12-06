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
 * The gse stage at a lost frame of GSE-HEM: a packet begun in the frame
 * before the loss does not go on with the bytes the frame after it starts
 * with (the end of another packet), even where their length would fit. And
 * one that goes on in a frame with padding behind its data field (a frame
 * out of T2-MI) ends at the end of the data field. What the stage counts
 * (stats()): the frames, the datagrams, the gap, the packets found again
 * after it. Frames of GSE-HEM built here.
 */

#include "tvh_decap_host.h"

#include <stdio.h>
#include <string.h>

#define DATA 100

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

/* a frame of GSE-HEM (TS/GS 10, single stream, high efficiency mode) with
 * a data field of dfl bytes and the first packet that starts in it at syncd
 * bytes (0xffff: none) */
static void
hem_frame ( uint8_t *f, unsigned dfl, unsigned syncd )
{
  memset(f, 0, 10);
  f[0] = 0xb2;
  f[4] = (uint8_t)((dfl * 8) >> 8);
  f[5] = (uint8_t)(dfl * 8);
  if (syncd != 0xffff)
    syncd *= 8;
  f[7] = (uint8_t)(syncd >> 8);
  f[8] = (uint8_t)syncd;
  f[9] = crc8(f, 9) ^ 1;
}

/* a whole GSE packet (broadcast label, IPv4) of len bytes in all, its
 * data of the value v, at p */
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

static int datagrams;
static int foreign;
static int whole;               /* datagrams of the packet of 100 bytes as it was sent */

static void
datagram ( void *opaque, const decap_unit_t *u )
{
  size_t i;
  int all = u->len == 96;

  (void)opaque;
  datagrams++;
  for (i = 0; i < u->len; i++) {
    if (u->data[i] == 0xee)
      foreign = 1;
    if (i > 0 && u->data[i] != 0xaa)
      all = 0;
  }
  whole += all;
}

/* what the stage counted, as expected */
static int
counted ( const decap_stage_t *st, void *inst, const char *what, uint64_t in, uint64_t out,
          uint64_t lost, uint64_t errors, uint64_t resyncs )
{
  decap_stats_t c;

  if (!DECAP_STAGE_HAS(st, stats) || st->stats(inst, &c)) {
    fprintf(stderr, "gse-gap: %s: no stats\n", what);
    return 1;
  }
  if (c.in == in && c.out == out && c.lost == lost && c.errors == errors && c.resyncs == resyncs)
    return 0;
  fprintf(stderr, "gse-gap: %s: counted %llu in, %llu out, %llu lost, %llu errors, %llu resyncs; "
          "expected %llu, %llu, %llu, %llu, %llu\n", what, (unsigned long long)c.in,
          (unsigned long long)c.out, (unsigned long long)c.lost, (unsigned long long)c.errors,
          (unsigned long long)c.resyncs, (unsigned long long)in, (unsigned long long)out,
          (unsigned long long)lost, (unsigned long long)errors, (unsigned long long)resyncs);
  return 1;
}

int
main ( void )
{
  const decap_stage_t *st = decap_stage_find("gse");
  decap_unit_t u = { .stream = -1, .flags = 0, .len = 10 + DATA };
  uint8_t f1[10 + DATA], f3[10 + DATA], p[100];
  void *inst;

  /* frame 1: a packet of 40 bytes, then 60 of one of 100 */
  hem_frame(f1, DATA, 0);
  gse_packet(f1 + 10, 40, 0x11);
  gse_packet(p, 100, 0xaa);
  memcpy(f1 + 50, p, 60);
  /* frame 2 is lost; frame 3 starts with the end of another packet (40
   * bytes: what the one of 100 would need), then a packet of 60 */
  hem_frame(f3, DATA, 40);
  memset(f3 + 10, 0xee, 40);
  gse_packet(f3 + 50, 60, 0x22);

  if (st == NULL || (inst = st->open(NULL, "", datagram, NULL)) == NULL)
    return 2;
  u.data = f1;
  st->feed(inst, &u);
  u.data = f3;
  u.flags = DECAP_UNIT_GAP;
  st->feed(inst, &u);
  /* (the packets found again at SYNCD of the frame after the gap) */
  if (counted(st, inst, "a gap", 2, 2, 1, 0, 1))
    return 1;
  st->close(inst);

  if (datagrams != 2 || foreign) {
    fprintf(stderr, "gse-gap: %d datagrams%s, expected 2 of their own\n", datagrams,
            foreign ? ", one with the bytes of another packet" : "");
    return 1;
  }

  /* the packet of 100 bytes again, its 40 last bytes in a frame of a data
   * field of 40 bytes and 60 of padding behind it */
  if ((inst = st->open(NULL, "", datagram, NULL)) == NULL)
    return 2;
  datagrams = whole = 0;
  hem_frame(f1, 60, 0);
  memcpy(f1 + 10, p, 60);
  memset(f1 + 70, 0, 40);
  u.data = f1;
  u.flags = 0;
  st->feed(inst, &u);
  hem_frame(f3, 40, 0xffff);
  memcpy(f3 + 10, p + 60, 40);
  memset(f3 + 50, 0, 60);
  u.data = f3;
  st->feed(inst, &u);
  if (counted(st, inst, "a packet over two frames", 2, 1, 0, 0, 0))
    return 1;
  st->close(inst);
  if (datagrams != 1 || whole != 1) {
    fprintf(stderr, "gse-gap: %d datagrams (%d whole) of a packet that ends before padding, "
            "expected it whole\n", datagrams, whole);
    return 1;
  }
  printf("gse-gap: ok\n");
  return 0;
}
