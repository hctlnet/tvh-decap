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
 * iq-source - samples through the packets of a PID and back: what comes out
 * is what went in, each unit with the number of its first sample; a retuned
 * receiver gives units of the new window from its first sample on, and the
 * count goes on; after lost packets the next unit says so, nothing comes
 * out until a packet says again what the samples are of, and its number
 * says how many are missing; samples a host lost (a skip) reach the other
 * side as a gap of that many and of the packet that was begun.
 */
#include "tvh_decap_host.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TOTAL  (3 * 1000 * 1000)
#define BLOCK  (160 + 63 * 184)         /* the bytes of samples of a block */

static uint8_t in[TOTAL], out[TOTAL];
static size_t  nout;
static int     units, gaps, bad, numbers_bad, cc_jumps, headers_bad;
static int     drop_at = -1, packets, check_header = 1, last_cc = -1;
static uint64_t expect_hz;
static uint64_t next_sample;            /* the number the next unit should have */
static uint64_t gap_at[4];              /* the number of a unit with the flag ... */
static uint64_t gap_after[4];           /* ... and of the sample after the unit before */
static decap_iq_source_t *src;

static void
unit ( void *opaque, const decap_unit_t *u )
{
  (void)opaque;
  units++;
  if (u->iq && (u->flags & DECAP_UNIT_GAP)) {
    if (gaps < 4) {
      gap_at[gaps] = u->iq->sample;
      gap_after[gaps] = next_sample;
    }
    gaps++;
  } else if (u->iq && u->iq->sample != next_sample) {
    numbers_bad++;
  }
  if (u->iq == NULL || u->iq->rate != 2048000 || u->iq->format != DECAP_IQ_CU8 ||
      u->iq->centre_hz != expect_hz || u->len % 2 || nout + u->len > TOTAL) {
    bad++;
    return;
  }
  memcpy(out + nout, u->data, u->len);
  nout += u->len;
  next_sample = u->iq->sample + u->len / 2;
}

/* a number of 8 bytes, the most significant first */
static uint64_t
be64 ( const uint8_t *p )
{
  uint64_t v = 0;
  int i;

  for (i = 0; i < 8; i++)
    v = (v << 8) | p[i];
  return v;
}

static void
packet ( void *opaque, const uint8_t *ts, size_t len )
{
  (void)opaque;
  if (len != 188)
    bad++;
  /* the packets of a packer have no hole in their continuity counter */
  if (last_cc >= 0 && (ts[3] & 0x0f) != ((last_cc + 1) & 0x0f))
    cc_jumps++;
  last_cc = ts[3] & 0x0f;
  /* (in the first run) the header of the second block: the layout the host
   * header says, the number of its first sample, its samples */
  if (check_header && packets == 64 &&
      (!(ts[1] & 0x40) || ts[4] != 'I' || ts[5] != 'Q' || ts[6] != DECAP_IQ_CU8 || ts[7] != 0 ||
       ((uint32_t)ts[8] << 24 | (uint32_t)ts[9] << 16 | (uint32_t)ts[10] << 8 | ts[11]) != 2048000 ||
       be64(ts + 12) != 223936000 || be64(ts + 20) != BLOCK / 2 || memcmp(ts + 28, in + BLOCK, 160)))
    headers_bad++;
  if (packets++ == drop_at)
    return;
  decap_iq_source_packet(src, ts);
}

static int
fail ( const char *what )
{
  printf("FAIL iq-source: %s (units %d, gaps %d, bad %d, numbers bad %d, cc jumps %d, headers bad %d, "
         "out %zu)\n", what, units, gaps, bad, numbers_bad, cc_jumps, headers_bad, nout);
  return 1;
}

/* a new packer and source, the counts from 0 */
static decap_iq_packer_t *
pair ( const decap_iq_t *iq )
{
  nout = 0;
  units = gaps = bad = numbers_bad = cc_jumps = packets = 0;
  last_cc = -1;
  next_sample = 0;
  expect_hz = iq->centre_hz;
  src = decap_iq_source_create(unit, NULL);
  return decap_iq_packer_create(iq, packet, NULL);
}

static void
pair_end ( decap_iq_packer_t *p )
{
  decap_iq_packer_destroy(p);
  decap_iq_source_destroy(src);
}

int
main ( void )
{
  /* (the sample of an iq is not the packer's: it counts from its creation) */
  decap_iq_t iq = { .centre_hz = 223936000, .rate = 2048000, .format = DECAP_IQ_CU8, .sample = 99 };
  decap_iq_packer_t *p;
  size_t i, o, n;
  unsigned r = 12345;

  for (i = 0; i < TOTAL; i++) {
    r = r * 1103515245u + 12345u;
    in[i] = (uint8_t)(r >> 16);
  }

  /* 1: pieces of odd sizes in, the same bytes out but those still in a
   * packet that is not full; the units one after the other from sample 0 */
  p = pair(&iq);
  for (o = 0, n = 2; o < TOTAL; o += n, n = 2 * (1 + (o * 7) % 4099)) {
    if (n > TOTAL - o)
      n = TOTAL - o;
    decap_iq_packer_samples(p, in + o, n);
  }
  decap_iq_source_flush(src);
  check_header = 0;
  if (bad || gaps || numbers_bad || cc_jumps || headers_bad || nout > TOTAL || TOTAL - nout >= 184 ||
      memcmp(in, out, nout))
    return fail("the samples do not come out as they went in");

  /* 2: the receiver is retuned: what was waiting of the old window goes out
   * as of that one, the new samples as of the new one - after a gap: the
   * packet begun for the old window is lost, and the count goes on over it */
  nout = 0;
  decap_iq_packer_samples(p, in, 500000);
  decap_iq_source_flush(src);
  i = nout;
  iq.centre_hz = 187072000;
  decap_iq_packer_window(p, &iq);
  expect_hz = iq.centre_hz;
  decap_iq_packer_samples(p, in + 500000, 500000);
  decap_iq_source_flush(src);
  if (bad || numbers_bad || cc_jumps || gaps != 1 || gap_at[0] != (TOTAL + 500000) / 2 ||
      gap_at[0] - gap_after[0] >= 184 / 2 || memcmp(in + 500000, out + i, nout - i) ||
      nout - i < 500000 - 184)
    return fail("a retuned receiver");
  pair_end(p);

  /* ... retuned where a packet ends: no gap, the count goes on */
  iq.centre_hz = 223936000;
  p = pair(&iq);
  decap_iq_packer_samples(p, in, BLOCK);
  decap_iq_source_flush(src);
  iq.centre_hz = 187072000;
  decap_iq_packer_window(p, &iq);
  expect_hz = iq.centre_hz;
  decap_iq_packer_samples(p, in + BLOCK, 3 * BLOCK);
  decap_iq_source_flush(src);
  pair_end(p);
  if (bad || gaps || numbers_bad || cc_jumps || nout != 4 * BLOCK || memcmp(in, out, nout))
    return fail("a receiver retuned between two packets");
  iq.centre_hz = 223936000;

  /* 3: a packet is lost: one unit with the flag, and no sample of the block
   * the packet was in after it; the unit after the gap has the number of
   * the first sample of the block after */
  drop_at = 70;                 /* the seventh of the second block */
  p = pair(&iq);
  decap_iq_packer_samples(p, in, 4 * BLOCK);
  decap_iq_source_flush(src);
  pair_end(p);
  drop_at = -1;
  /* the first block and six packets, then from the third block on */
  n = BLOCK + 160 + 5 * 184;
  if (bad || numbers_bad || gaps != 1 || gap_after[0] != n / 2 || gap_at[0] != BLOCK ||
      nout != n + 2 * BLOCK || memcmp(in, out, n) || memcmp(in + 2 * BLOCK, out + n, nout - n))
    return fail("a lost packet");

  /* 4: the host lost samples before the packer: the next unit is that many
   * samples later, and the packet that was begun is lost with them - as many
   * samples later as it had; the continuity counter has no hole */
  p = pair(&iq);
  o = 5000;                     /* 27 packets, and 56 bytes of the 28th */
  n = 160 + 26 * 184;           /* what of it went out */
  decap_iq_packer_samples(p, in, o);
  decap_iq_packer_skip(p, 123456);
  decap_iq_packer_samples(p, in + o, 2 * BLOCK);
  decap_iq_source_flush(src);
  if (bad || numbers_bad || cc_jumps || gaps != 1 || gap_after[0] != n / 2 ||
      gap_at[0] != o / 2 + 123456 || gap_at[0] - gap_after[0] != 123456 + (o - n) / 2 ||
      nout != n + 2 * BLOCK || memcmp(in, out, n) || memcmp(in + o, out + n, 2 * BLOCK))
    return fail("samples lost before the packer");
  /* ... where a packet ends: a gap of just as many */
  i = nout;
  decap_iq_packer_skip(p, 1000);
  decap_iq_packer_samples(p, in, BLOCK);
  decap_iq_source_flush(src);
  pair_end(p);
  if (bad || numbers_bad || cc_jumps || gaps != 2 || gap_at[1] - gap_after[1] != 1000 ||
      gap_at[1] != o / 2 + 123456 + BLOCK + 1000 || nout != i + BLOCK || memcmp(in, out + i, BLOCK))
    return fail("samples lost before the packer, where a packet ends");
  printf("same  iq-source: samples through packets with their numbers, a retuned receiver, "
         "a lost packet, samples lost before the packer\n");
  return 0;
}
