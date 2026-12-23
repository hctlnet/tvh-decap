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

#include "content.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static const char *const flow_kinds[] = {
  [IP_FLOW_UDP] = "udp", [IP_FLOW_TS] = "ts", [IP_FLOW_RTP] = "rtp",
  [IP_FLOW_RTP_TS] = "rtp-ts", [IP_FLOW_EDI] = "edi", [IP_FLOW_RTCP] = "rtcp",
  [IP_FLOW_TELLICAST] = "tellicast",
};
#define FLOW_KINDS (sizeof(flow_kinds) / sizeof(flow_kinds[0]))

/* more text at buf + *n (of len), cut at the end */
static void
text_add ( char *buf, size_t len, size_t *n, const char *fmt, ... )
{
  va_list ap;
  int r;

  if (*n + 1 >= len)
    return;
  va_start(ap, fmt);
  r = vsnprintf(buf + *n, len - *n, fmt, ap);
  va_end(ap);
  if (r > 0)
    *n = *n + (size_t)r < len ? *n + (size_t)r : len - 1;
}

/* bytes as a rate over us microseconds, else as an amount */
static void
text_amount ( char *a, size_t len, uint64_t bytes, int64_t us )
{
  double r;

  if (us > 0) {
    r = (double)bytes * 8 / (double)us;         /* bit per microsecond: Mbit/s */
    if (r >= 0.1)
      snprintf(a, len, "%.1f Mbit/s", r);
    else
      snprintf(a, len, "%.0f kbit/s", r * 1000);
  } else {
    snprintf(a, len, "%.1f MB", (double)bytes / 1e6);
  }
}

/* a part of total that is 1 % or more: "<sep><name> <p> %" */
static void
text_share ( char *buf, size_t len, size_t *n, const char *name, uint64_t part,
             uint64_t total, const char **sep )
{
  if (total == 0 || part * 100 < total)
    return;
  text_add(buf, len, n, "%s%s %d %%", *sep, name, (int)(part * 100 / total));
  *sep = ", ";
}

static const char *
ip_proto_name ( int proto, char *tmp, size_t len )
{
  switch (proto) {
  case 1:   return "ICMP";
  case 2:   return "IGMP";
  case 4:   return "IP in IP";
  case 41:  return "IPv6 in IP";
  case 47:  return "GRE";
  case 50:  return "ESP";
  case 51:  return "AH";
  case 58:  return "ICMPv6";
  case 132: return "SCTP";
  case 253: return "protocol 253 (experimental)";
  case 254: return "protocol 254 (experimental)";
  default:  break;
  }
  snprintf(tmp, len, "protocol %d", proto);
  return tmp;
}

/* the TelliCast channels by name, the largest first, as many as there is
 * room for: "; TelliCast E1B-EPS-11, E1B-GEO-1, ..." */
static void
ip_text_tellicast ( const ip_stats_t *st, char *buf, size_t len, size_t *n )
{
  uint8_t done[IP_STATS_FLOWS] = { 0 };
  const char *s = "; TelliCast ";
  size_t need;
  int best, i;

  for (;;) {
    best = -1;
    for (i = 0; i < st->nflows; i++)
      if (!done[i] && st->flows[i].kind == IP_FLOW_TELLICAST && st->flows[i].name[0] &&
          (best < 0 || st->flows[i].bytes > st->flows[best].bytes))
        best = i;
    if (best < 0)
      return;
    done[best] = 1;
    /* (a name that does not fit whole: "..." - with room for it) */
    need = strlen(s) + strlen(st->flows[best].name) + 5;
    if (*n + need >= len) {
      if (s[0] == ',')
        text_add(buf, len, n, ", ...");
      return;
    }
    text_add(buf, len, n, "%s%s", s, st->flows[best].name);
    s = ", ";
  }
}

/* the multicast traffic: its rate, the groups and what they carry */
static void
ip_text_multicast ( const ip_stats_t *st, uint64_t mc, int64_t us, char *buf, size_t len,
                    size_t *n )
{
  int kinds[FLOW_KINDS] = { 0 };
  const char *s = "";
  char a[32];
  size_t k;
  int i;

  for (i = 0; i < st->nflows; i++)
    if ((size_t)st->flows[i].kind < FLOW_KINDS)
      kinds[st->flows[i].kind]++;
  text_amount(a, sizeof(a), mc, us);
  text_add(buf, len, n, "multicast %s, %d group%s%s", a, st->nflows,
           st->nflows == 1 ? "" : "s", st->flows_other ? " and more" : "");
  if (st->nflows == 0)
    return;
  text_add(buf, len, n, " (");
  for (k = 0; k < FLOW_KINDS; k++)
    if (kinds[k]) {
      text_add(buf, len, n, "%s%d %s", s, kinds[k], flow_kinds[k]);
      s = ", ";
    }
  text_add(buf, len, n, ")");
  if (kinds[IP_FLOW_TELLICAST])
    ip_text_tellicast(st, buf, len, n);
}

/* the unicast traffic: its rate, and by protocol - UDP, TCP, the three
 * largest of the others */
static void
ip_text_unicast ( const ip_stats_t *st, uint64_t uc, int64_t us, char *buf, size_t len,
                  size_t *n )
{
  const char *s = " (";
  char a[32];
  char tmp[24];
  uint8_t done[256] = { 0 };
  int best;
  int i;
  int k;

  text_amount(a, sizeof(a), uc, us);
  text_add(buf, len, n, "unicast %s", a);
  text_share(buf, len, n, "UDP", st->v4_unicast_udp.bytes + st->v6_unicast_udp.bytes, uc, &s);
  text_share(buf, len, n, "TCP", st->v4_unicast_tcp.bytes + st->v6_unicast_tcp.bytes, uc, &s);
  for (k = 0; k < 3; k++) {
    best = -1;
    for (i = 0; i < 256; i++)
      if (!done[i] && st->unicast_protos[i].bytes &&
          (best < 0 || st->unicast_protos[i].bytes > st->unicast_protos[best].bytes))
        best = i;
    if (best < 0)
      break;
    done[best] = 1;
    text_share(buf, len, n, ip_proto_name(best, tmp, sizeof(tmp)),
               st->unicast_protos[best].bytes, uc, &s);
  }
  if (s[0] == ',')
    text_add(buf, len, n, ")");
}

const char *
decap_ip_content ( const ip_stats_t *st )
{
  const uint64_t all = st->v4_multicast.bytes + st->v6_multicast.bytes + st->v4_broadcast.bytes +
                       st->v4_unicast_udp.bytes + st->v4_unicast_tcp.bytes +
                       st->v4_unicast_other.bytes + st->v6_unicast_udp.bytes +
                       st->v6_unicast_tcp.bytes + st->v6_unicast_other.bytes;
  uint64_t bytes[FLOW_KINDS] = { 0 };
  size_t k;
  int i;

  /* DVB-NIP: told by its announcement channel, however small; the
   * groups of its files are FLUTE ("udp") */
  if (st->nip_announce)
    return "dvb-nip";
  /* (the bytes of a group are its UDP payloads, those of all the IP packets:
   * a kind that has half of all by its payloads has more by its packets) */
  for (i = 0; i < st->nflows; i++)
    if ((size_t)st->flows[i].kind < FLOW_KINDS)
      bytes[st->flows[i].kind] += st->flows[i].bytes;
  for (k = 0; k < FLOW_KINDS; k++)
    if (k != IP_FLOW_UDP && all > 0 && bytes[k] * 2 > all)
      return flow_kinds[k];
  return NULL;
}

size_t
decap_ip_text ( const ip_stats_t *st, int64_t us, char *buf, size_t len )
{
  const uint64_t mc = st->v4_multicast.bytes + st->v6_multicast.bytes;
  const uint64_t bc = st->v4_broadcast.bytes;
  const uint64_t uc = st->v4_unicast_udp.bytes + st->v4_unicast_tcp.bytes +
                      st->v4_unicast_other.bytes + st->v6_unicast_udp.bytes +
                      st->v6_unicast_tcp.bytes + st->v6_unicast_other.bytes;
  size_t n = 0;
  char a[32];

  buf[0] = '\0';
  /* (what a stream of DVB-NIP says it is comes first: its provider and ids) */
  if (st->nip_naci.have)
    text_add(buf, len, &n, "DVB-NIP %s%snetwork %u, carrier %u, link %u, service %u", st->nip_naci.provider,
             st->nip_naci.provider[0] ? ": " : "", st->nip_naci.network, st->nip_naci.carrier,
             st->nip_naci.link, st->nip_naci.service);
  if (mc) {
    text_add(buf, len, &n, "%s", n ? "; " : "");
    ip_text_multicast(st, mc, us, buf, len, &n);
  }
  if (bc) {
    text_amount(a, sizeof(a), bc, us);
    text_add(buf, len, &n, "%sbroadcast %s", n ? "; " : "", a);
  }
  if (uc) {
    text_add(buf, len, &n, "%s", n ? "; " : "");
    ip_text_unicast(st, uc, us, buf, len, &n);
  }
  return n;
}

/* the name of a GSE protocol type (an EtherType from 0x0600 on, below that
 * an extension header) */
static const char *
gse_type_name ( unsigned type, char *tmp, size_t len )
{
  switch (type) {
  case 0x0800: return "IPv4";
  case 0x86dd: return "IPv6";
  case 0x0806: return "ARP";
  case 0x8100: return "VLAN";
  default:     break;
  }
  snprintf(tmp, len, "type 0x%04X", type);
  return tmp;
}

size_t
decap_gse_text ( const gse_stats_result_t *r, int64_t us, char *buf, size_t len )
{
  uint64_t all = 0;
  uint64_t v4 = 0;
  size_t n;
  const char *s;
  char tmp[16];
  char name[40];
  int shown = 0;
  int i;

  for (i = 0; i < r->nprotos; i++) {
    all += r->protos[i].bytes;
    v4 += r->protos[i].ip4;
  }
  /* what the stream carries first (a short field cuts the end): the IP
   * traffic, the other protocol types - one whose PDUs hold datagrams says
   * so -; then the share of IPv4, in PDUs of whatever type */
  n = decap_ip_text(&r->ip, us, buf, len);
  for (i = 0; i < r->nprotos && shown < 3 && v4 < all; i++) {
    if (r->protos[i].type == 0x0800)
      continue;
    s = n ? "; " : "";
    snprintf(name, sizeof(name), "%s%s", gse_type_name(r->protos[i].type, tmp, sizeof(tmp)),
             r->protos[i].ip4 ? " with IPv4" : "");
    text_share(buf, len, &n, name, r->protos[i].bytes, all, &s);
    shown++;
  }
  if (r->nprotos == 0) {
    text_add(buf, len, &n, "%sGSE: no PDUs", n ? "; " : "");
    return n;
  }
  if (all)
    text_add(buf, len, &n, "%s%d %% IPv4", n ? "; " : "", (int)(v4 * 100 / all));
  return n;
}
