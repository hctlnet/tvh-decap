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
 * decap_gs_frame_plain_ts(): which BBFrames are those of a single transport
 * stream, as a tuner gives it without the frames. Headers of every kind,
 * built here with their CRC-8. And that the gse stage takes the frames the
 * probe takes for GSE: one of a TS MATYPE with UPL 0 among them.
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

/* a frame of 100 bytes of data: MATYPE-1, MATYPE-2, UPL, DFL, SYNC, SYNCD,
 * CRC-8 (hem: the CRC of high efficiency mode) */
static size_t
frame ( uint8_t *f, uint8_t matype1, uint8_t matype2, unsigned upl, int hem )
{
  memset(f, 0, 110);
  f[0] = matype1;
  f[1] = matype2;
  f[2] = (uint8_t)(upl >> 8);
  f[3] = (uint8_t)upl;
  f[4] = (100 * 8) >> 8;
  f[5] = (100 * 8) & 0xff;
  f[6] = 0x47;
  f[9] = crc8(f, 9) ^ (hem ? 1 : 0);
  return 110;
}

static int fails;
static int datagrams;

static void
datagram ( void *opaque, const decap_unit_t *u )
{
  (void)opaque;
  if (u->len == 20 && u->data[0] == 0x45)
    datagrams++;
}

/* the datagrams the gse stage makes of a frame with one GSE packet in it
 * (an IPv4 header, a broadcast label) */
static int
gse_datagrams ( uint8_t matype1, unsigned upl )
{
  const decap_stage_t *st = decap_stage_find("gse");
  decap_unit_t u = { .stream = -1, .flags = 0 };
  uint8_t f[110];
  void *inst;

  frame(f, matype1, 0, upl, 0);
  f[10] = 0x80 | 0x40 | 0x20;   /* S, E, a broadcast label; 22 bytes after these two */
  f[11] = 22;
  f[12] = 0x08;
  f[13] = 0x00;
  f[14] = 0x45;
  datagrams = 0;
  if (st == NULL || (inst = st->open(NULL, "", datagram, NULL)) == NULL)
    return -1;
  u.data = f;
  u.len = sizeof(f);
  st->feed(inst, &u);
  st->close(inst);
  return datagrams;
}

static void
expect ( const char *what, int got, int want )
{
  if (got == want)
    return;
  fprintf(stderr, "gs-plain: %s: %d, expected %d\n", what, got, want);
  fails++;
}

int
main ( void )
{
  uint8_t f[110];
  size_t n;

  /* a TS, single input stream, constant coding: roll-off 0.20 and 0.35 */
  n = frame(f, 0xf2, 0, 188 * 8, 0);
  expect("TS single 0xF2", decap_gs_frame_plain_ts(f, n), 1);
  n = frame(f, 0xf0, 0, 188 * 8, 0);
  expect("TS single 0xF0", decap_gs_frame_plain_ts(f, n), 1);
  /* ... with null packet deletion, variable coding (a TS all the same) */
  n = frame(f, 0xe4, 0, 188 * 8, 0);
  expect("TS single 0xE4", decap_gs_frame_plain_ts(f, n), 1);
  /* an input stream of several */
  n = frame(f, 0xd2, 21, 188 * 8, 0);
  expect("TS of several 0xD2", decap_gs_frame_plain_ts(f, n), 0);
  /* what a tuner told in place of 0xF2 once: generic, several streams */
  n = frame(f, 0x00, 0, 0, 0);
  expect("generic 0x00", decap_gs_frame_plain_ts(f, n), 0);
  /* GSE: a continuous generic stream, single */
  n = frame(f, 0x72, 0, 0, 0);
  expect("GSE 0x72", decap_gs_frame_plain_ts(f, n), 0);
  /* a continuous stream under the MATYPE of a TS: none */
  n = frame(f, 0xf2, 0, 0, 0);
  expect("TS MATYPE, UPL 0", decap_gs_frame_plain_ts(f, n), 0);
  /* TS packets in a generic packetized stream: no tuner gives that as a TS */
  n = frame(f, 0x32, 0, 188 * 8, 0);
  expect("generic of TS packets 0x32", decap_gs_frame_plain_ts(f, n), 0);
  /* a header that is none: the CRC, the length */
  n = frame(f, 0xf2, 0, 188 * 8, 0);
  f[9] ^= 0x10;
  expect("bad CRC", decap_gs_frame_plain_ts(f, n), -1);
  n = frame(f, 0xf2, 0, 188 * 8, 0);
  expect("short", decap_gs_frame_plain_ts(f, 5), -1);

  /* what the probe takes for GSE the stage takes: also a continuous stream
   * under the MATYPE of a TS; frames of TS packets it leaves */
  expect("gse stage: GSE 0x72", gse_datagrams(0x72, 0), 1);
  expect("gse stage: TS MATYPE, UPL 0", gse_datagrams(0xf2, 0), 1);
  expect("gse stage: TS 0xF2", gse_datagrams(0xf2, 188 * 8), 0);
  expect("gse stage: generic of TS packets 0x32", gse_datagrams(0x32, 188 * 8), 0);

  if (fails)
    return 1;
  printf("gs-plain: ok\n");
  return 0;
}
