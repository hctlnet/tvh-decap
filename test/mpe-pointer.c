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
 * The MPE decoder (src/mpe.c) at a packet whose pointer field points past
 * its payload (a bit error): the section begun before ends there, and the
 * next packet does not complete it with the bytes of another one. Datagram
 * sections with a checksum (not checked), so that only the length decides.
 * And what the mpe stage counts of it (stats()), and of two sections with
 * a CRC-32, one of them with a byte changed.
 */

#include "tvh_decap_host.h"
#include "crc32.h"
#include "mpe.h"

#include <stdio.h>
#include <string.h>

#define PID 500

/* a datagram section with a checksum (section syntax indicator 0) of a
 * datagram of n bytes, each byte the value v; its length */
static size_t
section ( uint8_t *s, size_t n, uint8_t v )
{
  const size_t len = 12 + n + 4;

  memset(s, 0, len);
  s[0] = 0x3e;
  s[1] = (uint8_t)(0x30 | ((len - 3) >> 8));
  s[2] = (uint8_t)(len - 3);
  s[5] = 0xc1;
  memset(s + 12, v, n);
  s[12] = 0x45;                 /* an IPv4 packet, by its first byte */
  return len;
}

static void
packet ( uint8_t *p, int pusi, int cc, const uint8_t *payload, size_t n )
{
  p[0] = 0x47;
  p[1] = (uint8_t)((pusi ? 0x40 : 0) | (PID >> 8));
  p[2] = PID & 0xff;
  p[3] = (uint8_t)(0x10 | cc);
  memset(p + 4, 0xff, 184);
  memcpy(p + 4, payload, n);
}

static int datagrams;
static int foreign;

static void
datagram ( void *opaque, const mpe_datagram_t *d )
{
  size_t i;

  (void)opaque;
  datagrams++;
  for (i = 1; i < d->len; i++)
    if (d->data[i] != d->data[1])
      foreign++;
}

static void
unit ( void *opaque, const decap_unit_t *u )
{
  (void)u;
  (*(int *)opaque)++;
}

/* the mpe stage at PID over len bytes of packets: what it counted, as
 * expected */
static int
counted ( const uint8_t *ts, size_t len, const char *what, uint64_t in, uint64_t out,
          uint64_t lost, uint64_t errors )
{
  const decap_stage_t *st = decap_stage_find("mpe");
  const decap_unit_t u = { .data = ts, .len = len, .stream = 0, .flags = 0 };
  decap_stats_t c;
  void *inst;
  int units = 0;
  int r;

  if (st == NULL || (inst = st->open(NULL, "pid=500", unit, &units)) == NULL)
    return 1;
  st->feed(inst, &u);
  r = !DECAP_STAGE_HAS(st, stats) || st->stats(inst, &c);
  st->close(inst);
  if (r) {
    fprintf(stderr, "mpe-pointer: %s: no stats\n", what);
    return 1;
  }
  if (c.in == in && c.out == out && c.out == (uint64_t)units && c.lost == lost &&
      c.errors == errors && c.resyncs == 0)
    return 0;
  fprintf(stderr, "mpe-pointer: %s: counted %llu in, %llu out (%d given), %llu lost, %llu errors, "
          "%llu resyncs; expected %llu, %llu, %llu, %llu, 0\n", what, (unsigned long long)c.in,
          (unsigned long long)c.out, units, (unsigned long long)c.lost, (unsigned long long)c.errors,
          (unsigned long long)c.resyncs, (unsigned long long)in, (unsigned long long)out,
          (unsigned long long)lost, (unsigned long long)errors);
  return 1;
}

int
main ( void )
{
  static uint8_t a[400], b[400], ts[3 * 188], pay[184];
  mpe_t *m = mpe_create();
  const size_t la = section(a, 300, 0xaa);
  const size_t lb = section(b, 300, 0xbb);
  uint32_t crc;
  int fails = 0;

  if (m == NULL)
    return 2;
  /* A starts in the first packet; the second has a payload unit start with
   * a broken pointer field; the third goes on with B */
  pay[0] = 0;
  memcpy(pay + 1, a, 183);
  packet(ts, 1, 0, pay, 184);
  pay[0] = 0xb8;
  memcpy(pay + 1, a + 183, la - 183);
  memcpy(pay + 1 + la - 183, b, 184 - 1 - (la - 183));
  packet(ts + 188, 1, 1, pay, 184);
  memcpy(pay, b + 184 - 1 - (la - 183), 184);
  packet(ts + 376, 0, 2, pay, 184);
  (void)lb;
  mpe_feed(m, ts, sizeof(ts), PID, datagram, NULL);
  if (foreign || datagrams) {
    fprintf(stderr, "mpe-pointer: %d datagrams (%d bytes of another section in them), expected none\n",
            datagrams, foreign);
    fails++;
  }
  if (mpe_counts(m)->lost != 1) {
    fprintf(stderr, "mpe-pointer: %llu sections lost, expected 1\n",
            (unsigned long long)mpe_counts(m)->lost);
    fails++;
  }
  mpe_destroy(m);
  /* the stage: no section whole, one lost */
  fails += counted(ts, sizeof(ts), "a broken pointer field", 0, 0, 1, 0);

  /* two sections of 100 bytes with a CRC-32 (section syntax indicator
   * set), a packet each; the second has a byte changed after its CRC was
   * made */
  section(a, 100, 0xaa);
  a[1] |= 0x80;
  crc = decap_crc32_mpeg(0xffffffff, a, 12 + 100);
  a[112] = (uint8_t)(crc >> 24);
  a[113] = (uint8_t)(crc >> 16);
  a[114] = (uint8_t)(crc >> 8);
  a[115] = (uint8_t)crc;
  pay[0] = 0;
  memcpy(pay + 1, a, 116);
  packet(ts, 1, 3, pay, 117);
  a[50] ^= 0x01;
  memcpy(pay + 1, a, 116);
  packet(ts + 188, 1, 4, pay, 117);
  fails += counted(ts, 2 * 188, "a section with a wrong CRC-32", 2, 1, 0, 1);
  if (fails)
    return 1;
  printf("mpe-pointer: ok\n");
  return 0;
}
