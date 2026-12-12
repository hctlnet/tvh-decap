/*
 *  Tvheadend - what IP packets carry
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
 *  along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "ip_stats.h"
#include "ip_ts.h"

#include <string.h>
#include <stdlib.h>

/* the first datagrams of a group tell what it carries: one that is cut or
 * of another kind may come first */

/* what a UDP payload that is no TS has of RTP: the reports of a session, or
 * packets of a payload type */
static ip_flow_kind_t
ip_rtp_kind ( const uint8_t *d, size_t n )
{
  if (n < 8 || (d[0] >> 6) != 2)
    return IP_FLOW_UDP;
  /* RTCP: a sender or receiver report comes first, with its length */
  if ((d[1] == 200 || d[1] == 201) && 4 * (1 + (((size_t)d[2] << 8) | d[3])) <= n)
    return IP_FLOW_RTCP;
  if (n < 12)
    return IP_FLOW_UDP;
  return IP_FLOW_RTP;
}

/*
 * TelliCast (a protocol of its own, no description of it published: what
 * the streams of EUMETCast on 13E and another network on 9E show): every
 * payload starts with a header of 20 bytes - 0x01, the type of the packet,
 * two bytes that number the channel, 12 zero bytes, the IPv4 address of the
 * sender, the same as in the IP header. That last one makes it sure: no
 * other kind of UDP repeats the address of its sender there (none of 1077
 * groups of other kinds; all 35 of TelliCast). The type varies (0x00 data,
 * 0x01, 0x04, 0x20, 0x22, ...): not looked at. A packet of type 0x20 names
 * its channel ("E1B-EPS-11", "TSL Announcement Channel"): from byte 54, its
 * length with the closing zero in byte 53.
 */
#define TC_HEADER   20
#define TC_NAME_LEN 53

static int
ip_is_tellicast ( const uint8_t *src, const uint8_t *d, size_t n )
{
  static const uint8_t zero[12];

  return src != NULL && n >= TC_HEADER && d[0] == 0x01 &&
         !memcmp(d + 4, zero, sizeof(zero)) && !memcmp(d + 16, src, 4);
}

int
ip_tellicast_name ( const uint8_t *d, size_t n, char *buf, size_t len )
{
  size_t l, i;

  if (n <= TC_NAME_LEN || d[1] != 0x20)
    return 0;
  l = d[TC_NAME_LEN];
  if (l < 2 || TC_NAME_LEN + 1 + l > n || l > len || d[TC_NAME_LEN + l] != 0)
    return 0;
  for (i = 0; i + 1 < l; i++)
    if (d[TC_NAME_LEN + 1 + i] < 0x20 || d[TC_NAME_LEN + 1 + i] > 0x7e)
      return 0;
  memcpy(buf, d + TC_NAME_LEN + 1, l);
  return 1;
}

/* what a UDP payload (n bytes) is. header: of its group - the length of the
 * header of the sender the datagram before had before its TS packets, 0
 * none (it starts as 0, and is kept here). A TS behind such a header is
 * told by two datagrams in a row with a header of one length: one datagram
 * of other data has sync bytes in step by chance - a piece of a TS file
 * sent in pieces (FLUTE) has them wherever the piece starts, each piece
 * elsewhere */
static ip_flow_kind_t
ip_udp_kind ( const uint8_t *src, const uint8_t *d, size_t n, uint16_t *header )
{
  const uint16_t before = *header;
  size_t off;
  int rtp_pt;

  *header = 0;
  if (ip_ts_payload(d, n, &off, &rtp_pt)) {
    if (rtp_pt >= 0)
      return IP_FLOW_RTP_TS;
    if (off == 0)
      return IP_FLOW_TS;
    /* after a header of the sender: three packets (two sync bytes may be
     * chance among the first datagrams of many groups), and the datagram
     * before had a header of this length too */
    if (n - off < 3 * 188)
      return IP_FLOW_UDP;
    *header = (uint16_t)off;
    return before == off ? IP_FLOW_TS : IP_FLOW_UDP;
  }
  if (n >= 2 && (d[0] == 'A' || d[0] == 'P') && d[1] == 'F')
    return IP_FLOW_EDI;
  if (ip_is_tellicast(src, d, n))
    return IP_FLOW_TELLICAST;
  return ip_rtp_kind(d, n);
}

ip_flow_kind_t
ip_kind_take ( ip_kind_t *k, const uint8_t *src, const uint8_t *d, size_t n )
{
  ip_flow_kind_t kind;
  int tc;

  if (k->seen >= IP_FLOW_KIND_PACKETS || k->kind != IP_FLOW_UDP)
    return k->kind;
  k->seen++;
  kind = ip_udp_kind(src, d, n, &k->ts_header);
  /* TelliCast: two datagrams in a row, as RTP */
  tc = kind == IP_FLOW_TELLICAST;
  if (tc && !k->tc_seen)
    kind = IP_FLOW_UDP;
  k->tc_seen = tc;
  /* an RTP header is any payload with 10 in its first bits, a quarter of
   * what is no RTP: two datagrams in a row tell it - one session (SSRC),
   * one payload type, the next sequence number */
  if (kind == IP_FLOW_RTP) {
    const uint32_t ssrc = ((uint32_t)d[8] << 24) | ((uint32_t)d[9] << 16) |
                          ((uint32_t)d[10] << 8) | d[11];
    const uint16_t seq = (uint16_t)((d[2] << 8) | d[3]);
    const uint8_t pt = d[1] & 0x7f;

    if (!k->rtp_seen || k->rtp_ssrc != ssrc || k->rtp_pt != pt || (uint16_t)(k->rtp_seq + 1) != seq)
      kind = IP_FLOW_UDP;
    k->rtp_seen = 1;
    k->rtp_ssrc = ssrc;
    k->rtp_seq = seq;
    k->rtp_pt = pt;
  }
  if (kind != IP_FLOW_UDP)
    k->kind = kind;
  return k->kind;
}

/* the announcement channel of DVB-NIP (ETSI TS 103 876 8.2.2): a group
 * registered with IANA, the same in every stream */
#define NIP_ANNOUNCE_PORT 3937
static const uint8_t NIP_ANNOUNCE_V4[4] = { 224, 0, 23, 14 };

/* ff0x::12d, x: any scope */
static int
ip_nip_announce_v6 ( const uint8_t *a )
{
  static const uint8_t zero[12];

  return a[0] == 0xff && (a[1] & 0xf0) == 0 && !memcmp(a + 2, zero, 12) &&
         a[14] == 0x01 && a[15] == 0x2d;
}

int
ip_nip_naci ( const uint8_t *d, size_t n, ip_naci_t *c )
{
  size_t hl;
  size_t i;
  size_t tl;
  size_t ol;
  size_t el;
  size_t pl;
  uint32_t tsi;

  /* the LCT header (RFC 5651): version 1, the length of the CCI by C, of
   * the TSI by S and H, of the TOI by O and H, the header extensions behind
   * them up to HDR_LEN */
  if (n < 4 || (d[0] >> 4) != 1 || (hl = 4 * (size_t)d[2]) > n)
    return 0;
  i = 4 + 4 * (size_t)(((d[0] >> 2) & 3) + 1);
  tl = 4 * (size_t)(d[1] >> 7) + 2 * (size_t)((d[1] >> 4) & 1);
  ol = 4 * (size_t)((d[1] >> 5) & 3) + 2 * (size_t)((d[1] >> 4) & 1);
  if (i + tl + ol > hl || tl == 0)
    return 0;
  tsi = 0;
  for (el = 0; el < tl; el++)
    tsi = (tsi << 8) | d[i + el];
  if (tsi != 1)
    return 0;
  for (i += tl + ol; i + 4 <= hl; i += el) {
    /* (HET 128 and up: four bytes; below: HEL words of four bytes) */
    if (d[i] >= 128) {
      el = 4;
      continue;
    }
    if ((el = 4 * (size_t)d[i + 1]) == 0 || i + el > hl)
      return 0;
    /* EXT_NACI (HET 68): the ids, the length of the name, the name */
    if (d[i] == 68 && el >= 12) {
      c->network = (uint16_t)((d[i + 2] << 8) | d[i + 3]);
      c->carrier = (uint16_t)((d[i + 4] << 8) | d[i + 5]);
      c->link = (uint16_t)((d[i + 6] << 8) | d[i + 7]);
      c->service = (uint16_t)((d[i + 8] << 8) | d[i + 9]);
      pl = d[i + 11];
      if (12 + pl > el)
        pl = el - 12;
      if (pl >= sizeof(c->provider))
        pl = sizeof(c->provider) - 1;
      memcpy(c->provider, d + i + 12, pl);
      c->provider[pl] = '\0';
      /* (a name as the stream sends it: what is no printable character is a '?') */
      for (el = 0; el < pl; el++)
        if ((unsigned char)c->provider[el] < 0x20 || c->provider[el] == 0x7f)
          c->provider[el] = '?';
      c->have = 1;
      return 1;
    }
  }
  return 0;
}

static void
ip_flow ( ip_stats_t *s, int v6, const uint8_t *src, const uint8_t *addr, uint16_t port,
          const uint8_t *payload, size_t n )
{
  ip_flow_t *f;
  size_t alen = v6 ? 16 : 4;
  int i;

  for (i = 0; i < s->nflows; i++) {
    f = &s->flows[i];
    if (f->v6 == v6 && f->port == port && !memcmp(f->addr, addr, alen))
      break;
  }
  if (i == s->nflows) {
    if (i == IP_STATS_FLOWS) {
      s->flows_other++;
      return;
    }
    s->nflows++;
    f = &s->flows[i];
    memset(f, 0, sizeof(*f));
    f->v6 = v6;
    memcpy(f->addr, addr, alen);
    f->port = port;
  }
  f = &s->flows[i];
  f->kind = ip_kind_take(&f->told, src, payload, n);
  if (f->kind == IP_FLOW_TELLICAST && !f->name[0])
    ip_tellicast_name(payload, n, f->name, sizeof(f->name));
  f->packets++;
  f->bytes += n;
}

static void
ip_add ( ip_count_t *s, size_t bytes )
{
  s->packets++;
  s->bytes += bytes;
}

void
ip_stats_ipv4 ( ip_stats_t *s, const uint8_t *d, size_t n )
{
  size_t ihl, tot;
  const uint8_t *dst;

  if (n < 20 || (d[0] >> 4) != 4 || (ihl = 4 * (size_t)(d[0] & 0x0f)) < 20 || ihl > n)
    return;
  tot = ((size_t)d[2] << 8) | d[3];
  if (tot < ihl || tot > n)
    tot = n;
  dst = d + 16;
  if ((dst[0] & 0xf0) == 0xe0) {
    ip_add(&s->v4_multicast, tot);
    /* (a later fragment of a datagram has no UDP header: its bytes would be
     * a port) */
    if (d[9] == 17 && tot >= ihl + 8 && !((d[6] & 0x1f) || d[7])) {
      const uint16_t port = (uint16_t)((d[ihl + 2] << 8) | d[ihl + 3]);
      if (port == NIP_ANNOUNCE_PORT && !memcmp(dst, NIP_ANNOUNCE_V4, 4)) {
        s->nip_announce++;
        ip_nip_naci(d + ihl + 8, tot - ihl - 8, &s->nip_naci);
      }
      ip_flow(s, 0, d + 12, dst, port, d + ihl + 8, tot - ihl - 8);
    }
  } else if (dst[0] == 0xff && dst[1] == 0xff && dst[2] == 0xff && dst[3] == 0xff) {
    ip_add(&s->v4_broadcast, tot);
  } else if (d[9] == 17) {
    ip_add(&s->v4_unicast_udp, tot);
  } else if (d[9] == 6) {
    ip_add(&s->v4_unicast_tcp, tot);
  } else {
    ip_add(&s->v4_unicast_other, tot);
    ip_add(&s->unicast_protos[d[9]], tot);
  }
}

void
ip_stats_ipv6 ( ip_stats_t *s, const uint8_t *d, size_t n )
{
  size_t tot;

  if (n < 40 || (d[0] >> 4) != 6)
    return;
  tot = 40 + (((size_t)d[4] << 8) | d[5]);
  if (tot > n)
    tot = n;
  if (d[24] == 0xff) {
    ip_add(&s->v6_multicast, tot);
    if (d[6] == 17 && tot >= 48) {
      const uint16_t port = (uint16_t)((d[42] << 8) | d[43]);
      if (port == NIP_ANNOUNCE_PORT && ip_nip_announce_v6(d + 24)) {
        s->nip_announce++;
        ip_nip_naci(d + 48, tot - 48, &s->nip_naci);
      }
      ip_flow(s, 1, NULL, d + 24, port, d + 48, tot - 48);
    }
  } else if (d[6] == 17) {
    ip_add(&s->v6_unicast_udp, tot);
  } else if (d[6] == 6) {
    ip_add(&s->v6_unicast_tcp, tot);
  } else {
    ip_add(&s->v6_unicast_other, tot);
    ip_add(&s->unicast_protos[d[6]], tot);
  }
}
