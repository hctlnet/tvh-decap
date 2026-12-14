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
 * a CRC-32, one of them with a byte changed. And sections whose CRC-32 is
 * wrong while they carry a UDP datagram: taken when its checksums hold
 * (IPv4 not fragmented, IPv6), dropped without a UDP checksum or with a
 * wrong one.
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

/* the Internet checksum of n bytes after sum (RFC 1071) */
static uint16_t
inet_sum ( uint32_t sum, const uint8_t *p, size_t n )
{
  for ( ; n > 1; p += 2, n -= 2)
    sum += (uint32_t)((p[0] << 8) | p[1]);
  if (n)
    sum += (uint32_t)p[0] << 8;
  while (sum >> 16)
    sum = (sum & 0xffff) + (sum >> 16);
  return (uint16_t)~sum;
}

enum { UDP_RIGHT, UDP_NONE, UDP_WRONG, UDP_FRAGMENT, UDP_V6 };

/* a datagram section with a CRC-32 that carries a UDP datagram of n bytes
 * to a multicast group, as kind says (IPv4 with the UDP checksum right,
 * without one, with a byte changed after it was made, as a fragment; IPv6
 * with it right); crc_right: its CRC-32 right, else wrong in a bit; its
 * length */
static size_t
udp_section ( uint8_t *s, size_t n, int kind, int crc_right )
{
  const size_t iph = kind == UDP_V6 ? 40 : 20;
  const size_t dlen = iph + 8 + n;
  const size_t len = 12 + dlen + 4;
  uint8_t *ip = s + 12, *u = ip + iph;
  uint32_t sum, crc;
  uint16_t c;
  size_t i;

  memset(s, 0, len);
  s[0] = 0x3e;
  s[1] = (uint8_t)(0xb0 | ((len - 3) >> 8));
  s[2] = (uint8_t)(len - 3);
  s[5] = 0xc1;
  if (kind == UDP_V6) {
    ip[0] = 0x60;
    ip[4] = (uint8_t)((8 + n) >> 8);
    ip[5] = (uint8_t)(8 + n);
    ip[6] = 17;
    ip[7] = 64;
    ip[8] = 0x20; ip[9] = 0x01; ip[23] = 1;         /* 2001::1 */
    ip[24] = 0xff; ip[25] = 0x0e; ip[39] = 0x42;    /* ff0e::42 */
    sum = 17 + (uint32_t)(8 + n);
    for (i = 8; i < 40; i += 2)
      sum += (uint32_t)((ip[i] << 8) | ip[i + 1]);
  } else {
    ip[0] = 0x45;
    ip[2] = (uint8_t)(dlen >> 8);
    ip[3] = (uint8_t)dlen;
    if (kind == UDP_FRAGMENT)
      ip[6] = 0x20;                                 /* more fragments */
    ip[8] = 64;
    ip[9] = 17;
    ip[12] = 10; ip[15] = 1;                        /* 10.0.0.1 */
    ip[16] = 239; ip[17] = 1; ip[18] = 2; ip[19] = 3;
    c = inet_sum(0, ip, 20);
    ip[10] = (uint8_t)(c >> 8);
    ip[11] = (uint8_t)c;
    sum = 17 + (uint32_t)(8 + n) + ((ip[12] << 8) | ip[13]) + ((ip[14] << 8) | ip[15]) +
          ((ip[16] << 8) | ip[17]) + ((ip[18] << 8) | ip[19]);
  }
  u[0] = 0x04; u[1] = 0xd2;                         /* 1234 to 1234 */
  u[2] = 0x04; u[3] = 0xd2;
  u[4] = (uint8_t)((8 + n) >> 8);
  u[5] = (uint8_t)(8 + n);
  for (i = 0; i < n; i++)
    u[8 + i] = (uint8_t)(i * 7 + 1);
  if (kind != UDP_NONE) {
    c = inet_sum(sum, u, 8 + n);
    u[6] = (uint8_t)(c >> 8);
    u[7] = (uint8_t)c;
  }
  if (kind == UDP_WRONG)
    u[8 + n / 2] ^= 0x10;
  crc = decap_crc32_mpeg(0xffffffff, s, len - 4);
  if (!crc_right)
    crc ^= 0x00400000;
  s[len - 4] = (uint8_t)(crc >> 24);
  s[len - 3] = (uint8_t)(crc >> 16);
  s[len - 2] = (uint8_t)(crc >> 8);
  s[len - 1] = (uint8_t)crc;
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

  /* a UDP datagram in a section of a packet each: with the CRC-32 wrong,
   * taken when its checksums hold */
  {
    static const struct { int kind, crc_right, out; const char *what; } c[] = {
      { UDP_RIGHT,    1, 1, "UDP, CRC-32 right" },
      { UDP_RIGHT,    0, 1, "UDP with its checksum, CRC-32 wrong" },
      { UDP_V6,       0, 1, "UDP in IPv6 with its checksum, CRC-32 wrong" },
      { UDP_NONE,     0, 0, "UDP without a checksum, CRC-32 wrong" },
      { UDP_WRONG,    0, 0, "UDP with a byte changed, CRC-32 wrong" },
      { UDP_FRAGMENT, 0, 0, "a fragment of UDP, CRC-32 wrong" },
    };
    size_t i, l;

    for (i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
      l = udp_section(a, 100, c[i].kind, c[i].crc_right);
      pay[0] = 0;
      memcpy(pay + 1, a, l);
      packet(ts, 1, 5, pay, 1 + l);
      fails += counted(ts, 188, c[i].what, 1, (uint64_t)c[i].out, 0, (uint64_t)!c[i].out);
    }
    /* what the decoder counts: the one taken by its UDP checksum */
    m = mpe_create();
    if (m == NULL)
      return 2;
    l = udp_section(a, 100, UDP_RIGHT, 0);
    pay[0] = 0;
    memcpy(pay + 1, a, l);
    packet(ts, 1, 6, pay, 1 + l);
    datagrams = 0;
    mpe_feed(m, ts, 188, PID, datagram, NULL);
    if (datagrams != 1 || mpe_counts(m)->crc_udp != 1 || mpe_counts(m)->errors != 0) {
      fprintf(stderr, "mpe-pointer: a wrong CRC-32 with UDP right: %d datagrams, %llu taken by UDP, "
              "%llu errors; expected 1, 1, 0\n", datagrams, (unsigned long long)mpe_counts(m)->crc_udp,
              (unsigned long long)mpe_counts(m)->errors);
      fails++;
    }
    mpe_destroy(m);
  }
  if (fails)
    return 1;
  printf("mpe-pointer: ok\n");
  return 0;
}
