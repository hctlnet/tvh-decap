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
 * The gse stage on PDUs of the type 0x0002 as VSAT hubs send them: a header
 * of 3 bytes, an IPv4 datagram - as it is, or in an Ethernet frame - and 2
 * bytes after it. The datagram comes out, exactly it; a PDU of that type
 * that holds none by its content (a wrong header checksum, a length that
 * does not fit, another Ethernet type, something else) gives nothing; one
 * of the type of IPv4 comes as before. Frames of continuous GSE built here.
 */

#include "tvh_decap_host.h"

#include <stdio.h>
#include <string.h>

#define IPLEN 40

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

/* an IPv4 datagram of IPLEN bytes (UDP to a multicast group) */
static void
ipv4 ( uint8_t *p, uint8_t v )
{
  uint32_t sum = 0;
  int i;

  memset(p, v, IPLEN);
  memset(p, 0, 20);
  p[0] = 0x45;
  p[3] = IPLEN;
  p[8] = 64;
  p[9] = 17;
  p[12] = 10;
  p[15] = 1;
  p[16] = 239;
  p[19] = v;
  for (i = 0; i < 20; i += 2)
    sum += ((uint32_t)p[i] << 8) | p[i + 1];
  sum = (sum & 0xffff) + (sum >> 16);
  sum = ~((sum & 0xffff) + (sum >> 16)) & 0xffff;
  p[10] = (uint8_t)(sum >> 8);
  p[11] = (uint8_t)sum;
}

/* what a PDU is made of */
enum { PLAIN, HUB, HUB_ETHER, BAD_SUM, NO_TAIL, ETHER_ARP, OTHER };

/* a frame of continuous GSE with one whole packet (broadcast label): the PDU
 * of that kind, the datagram in it with the byte v. Returns its length */
static size_t
frame ( uint8_t *f, int kind, uint8_t v )
{
  uint8_t pdu[3 + 14 + IPLEN + 2];
  size_t n = 0, len;

  memset(pdu, 0xee, sizeof(pdu));
  if (kind != PLAIN) {
    pdu[0] = v;
    pdu[1] = 0x01;
    pdu[2] = 0x92;
    n = 3;
  }
  if (kind == HUB_ETHER || kind == ETHER_ARP) {
    memset(pdu + n, 0x02, 12);
    pdu[n + 12] = 0x08;
    pdu[n + 13] = kind == ETHER_ARP ? 0x06 : 0x00;
    n += 14;
  }
  ipv4(pdu + n, v);
  if (kind == BAD_SUM)
    pdu[n + 10] ^= 0x01;
  if (kind == OTHER)
    pdu[n] = 0x02;
  n += IPLEN;
  if (kind != PLAIN && kind != NO_TAIL)
    n += 2;

  len = 4 + n;                  /* the GSE header, the type, the PDU */
  memset(f, 0, 10 + len);
  f[0] = 0x72;
  f[4] = (uint8_t)((len * 8) >> 8);
  f[5] = (uint8_t)(len * 8);
  f[9] = crc8(f, 9);
  f[10] = (uint8_t)(0x80 | 0x40 | 0x20 | ((len - 2) >> 8));
  f[11] = (uint8_t)(len - 2);
  f[12] = kind == PLAIN ? 0x08 : 0x00;
  f[13] = kind == PLAIN ? 0x00 : 0x02;
  memcpy(f + 14, pdu, n);
  return 10 + len;
}

static int     datagrams;
static int     wrong;
static uint8_t expect;

/* a datagram: the one built, whole and nothing else */
static void
datagram ( void *opaque, const decap_unit_t *u )
{
  uint8_t ip[IPLEN];

  (void)opaque;
  datagrams++;
  ipv4(ip, expect);
  if (u->len != IPLEN || memcmp(u->data, ip, IPLEN))
    wrong++;
}

int
main ( void )
{
  static const struct { int kind; int gives; const char *what; } t[] = {
    { PLAIN,     1, "a PDU of the type of IPv4" },
    { HUB,       1, "a datagram behind the header of a hub" },
    { HUB_ETHER, 1, "a datagram in an Ethernet frame behind it" },
    { BAD_SUM,   0, "a header checksum that is wrong" },
    { NO_TAIL,   0, "a length that does not fit" },
    { ETHER_ARP, 0, "an Ethernet frame of another type" },
    { OTHER,     0, "no datagram" },
  };
  const decap_stage_t *st = decap_stage_find("gse");
  decap_unit_t u = { .stream = -1, .flags = 0 };
  uint8_t f[10 + 4 + 3 + 14 + IPLEN + 2];
  decap_stats_t c;
  void *inst;
  size_t i;
  int given = 0;

  if (st == NULL || (inst = st->open(NULL, "", datagram, NULL)) == NULL)
    return 2;
  u.data = f;
  for (i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
    expect = (uint8_t)(0x20 + i);
    u.len = frame(f, t[i].kind, expect);
    st->feed(inst, &u);
    given += t[i].gives;
    if (datagrams != given || wrong) {
      fprintf(stderr, "gse-hub: %s: %d datagrams, %d of them not as built; expected %d\n",
              t[i].what, datagrams, wrong, given);
      return 1;
    }
  }
  /* what holds no datagram is no error of the stream */
  if (!DECAP_STAGE_HAS(st, stats) || st->stats(inst, &c) || c.in != i || c.out != (uint64_t)given ||
      c.errors != 0) {
    fprintf(stderr, "gse-hub: counted %llu in, %llu out, %llu errors\n",
            (unsigned long long)c.in, (unsigned long long)c.out, (unsigned long long)c.errors);
    return 1;
  }
  st->close(inst);
  printf("gse-hub: ok\n");
  return 0;
}
