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
 * The GS source tells a carrier whose MATYPE-2 counts the frames from a
 * multistream one: a counter by one or by six (with frames lost now and
 * then) is one stream; 100 input streams sent in turn are 100 streams,
 * though nearly all their steps go forward too. Frames in the packets of
 * the Neumo driver, a packet each, built here.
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

static void
unit ( void *opaque, const decap_unit_t *u )
{
  (void)opaque;
  (void)u;
}

/* 400 frames of continuous GSE (MATYPE-1 0x42, multistream), MATYPE-2 of
 * frame i next(i); 1 if the source took the number for a counter */
static int
counter ( int (*next)(int) )
{
  decap_gs_source_t *s = decap_gs_source_create(unit, NULL);
  uint8_t pkt[188];
  int counts;
  int i;

  for (i = 0; i < 400; i++) {
    memset(pkt, 0xff, sizeof(pkt));
    pkt[0] = 0x47;
    pkt[1] = DECAP_GS_PID >> 8;
    pkt[2] = DECAP_GS_PID & 0xff;
    pkt[3] = (uint8_t)(0x10 | (i & 15));
    pkt[5] = 0x80;
    pkt[6] = 0x00;
    pkt[7] = 1 + 10 + 20;
    pkt[8] = 0xb8;
    memset(pkt + 9, 0, 10);
    pkt[9] = 0x42;
    pkt[10] = (uint8_t)next(i);
    pkt[13] = (20 * 8) >> 8;
    pkt[14] = (20 * 8) & 0xff;
    pkt[18] = crc8(pkt + 9, 9);
    decap_gs_source_packet(s, pkt);
  }
  counts = decap_gs_source_counter(s);
  decap_gs_source_destroy(s);
  return counts;
}

static int by_one ( int i ) { return i + i / 50; }            /* a frame lost every 50 */
static int by_six ( int i ) { return 6 * i; }
static int in_turn ( int i ) { return 1 + i % 100; }
static int in_turn_64 ( int i ) { return i % 64; }
static int few ( int i ) { return i % 3; }

int
main ( void )
{
  int fails = 0;

  fails += counter(by_one) != 1;
  fails += counter(by_six) != 1;
  fails += counter(in_turn) != 0;
  fails += counter(in_turn_64) != 0;
  fails += counter(few) != 0;
  if (fails) {
    fprintf(stderr, "gs-order: counters by one %d, by six %d; streams in turn, 100 %d, 64 %d; three %d "
            "(expected 1 1 0 0 0)\n", counter(by_one), counter(by_six), counter(in_turn),
            counter(in_turn_64), counter(few));
    return 1;
  }
  printf("gs-order: ok\n");
  return 0;
}
