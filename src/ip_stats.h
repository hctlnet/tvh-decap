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

#ifndef __TVH_IP_STATS_H__
#define __TVH_IP_STATS_H__

#include <stddef.h>
#include <stdint.h>

/*
 * IPv4 and IPv6 packets (of GSE, MPE): multicast, broadcast and unicast;
 * of multicast UDP the groups and ports and what they carry (MPEG-TS, also
 * after a header of the sender, RTP, MPEG-TS in RTP, RTCP, DAB EDI,
 * TelliCast); of unicast
 * traffic the packets and bytes only, no addresses: it is somebody's own.
 * Plain computation: no tvheadend state, no locks.
 */

#define IP_STATS_FLOWS 32

typedef enum {
  IP_FLOW_UDP = 0,            /* nothing of the below */
  IP_FLOW_TS,                 /* MPEG-TS packets */
  IP_FLOW_RTP,                /* RTP (its payload type) */
  IP_FLOW_RTP_TS,             /* MPEG-TS in RTP */
  IP_FLOW_EDI,                /* DAB EDI (AF or PF packets) */
  IP_FLOW_RTCP,               /* the reports of an RTP session */
  IP_FLOW_TELLICAST,          /* TelliCast (EUMETCast and others: files to receivers) */
} ip_flow_kind_t;

/*
 * What the UDP payloads of a group are, told by its first datagrams
 * (IP_FLOW_KIND_PACKETS of them: one that is cut or of another kind may come
 * first): the first kind that is not IP_FLOW_UDP stays. A TS behind a
 * header of the sender, RTP and TelliCast are told by two datagrams in a row. One rule
 * for whoever keeps a table of groups (the statistic here, the probe of
 * udp-ts).
 */
#define IP_FLOW_KIND_PACKETS 8

typedef struct ip_kind {
  ip_flow_kind_t kind;
  uint8_t  seen;              /* datagrams looked at */
  uint16_t ts_header;         /* the bytes before the TS packets of the datagram before, 0: none */
  /* an RTP header seen: that of the datagram before (the next one tells) */
  uint8_t  rtp_seen;
  uint8_t  rtp_pt;
  uint16_t rtp_seq;
  uint32_t rtp_ssrc;
  /* the datagram before was one of TelliCast (the next one tells) */
  uint8_t  tc_seen;
} ip_kind_t;

/* a UDP payload of the group (k: all 0 at first), src the IPv4 address of
 * its sender (NULL: not known, or IPv6 - then no TelliCast is told): what the
 * group is so far */
ip_flow_kind_t ip_kind_take ( ip_kind_t *k, const uint8_t *src, const uint8_t *d, size_t n );

/* the name of the TelliCast channel a payload (n bytes) of a TelliCast group
 * gives, into buf (len): 1, else 0 (only its packets of type 0x20 have it) */
int ip_tellicast_name ( const uint8_t *d, size_t n, char *buf, size_t len );

typedef struct ip_flow {
  int      v6;
  uint8_t  addr[16];          /* the multicast group */
  uint16_t port;
  uint64_t packets, bytes;    /* bytes of the UDP payloads */
  ip_flow_kind_t kind;
  ip_kind_t told;             /* (ip_kind_take) */
  char     name[32];          /* TelliCast: the name of its channel, "": none seen */
} ip_flow_t;

typedef struct ip_count {
  uint64_t packets, bytes;
} ip_count_t;

/* what a stream of DVB-NIP says it is: its NIP Actual Carrier Information
 * (ETSI TS 103 876 8.7, EXT_NACI in the LCT packets of TSI 1 to the
 * announcement channel) */
typedef struct ip_naci {
  int      have;
  uint16_t network;           /* NIPNetworkID: the original network id with MPE */
  uint16_t carrier;           /* NIPCarrierID: the transport stream id with MPE */
  uint16_t link;              /* NIPLinkID */
  uint16_t service;           /* NIPServiceID: the service with MPE, else 0 */
  char     provider[64];      /* NIPStreamProviderName, "" not said */
} ip_naci_t;

/* a UDP payload to the announcement channel (n bytes): when it is an LCT
 * packet of TSI 1 with EXT_NACI, what it says into *c and 1 */
int ip_nip_naci ( const uint8_t *d, size_t n, ip_naci_t *c );

typedef struct ip_stats {
  ip_count_t v4_multicast, v4_broadcast, v4_unicast_udp, v4_unicast_tcp, v4_unicast_other;
  ip_count_t v6_multicast, v6_unicast_udp, v6_unicast_tcp, v6_unicast_other;
  ip_count_t unicast_protos[256];   /* the other unicast ones by IP protocol
                                       (IPv4 protocol, IPv6 next header) */
  int        nflows;
  ip_flow_t  flows[IP_STATS_FLOWS];
  uint64_t   flows_other;     /* packets of further groups */
  uint64_t   nip_announce;    /* packets to the announcement channel of DVB-NIP
                                 (ETSI TS 103 876 8.2.2: 224.0.23.14 or
                                 ff0x::12d, port 3937), table full or not */
  ip_naci_t  nip_naci;        /* ... what the stream says it is, the last one said */
} ip_stats_t;

/* an IPv4 or IPv6 packet (n bytes) */
void ip_stats_ipv4 ( ip_stats_t *s, const uint8_t *d, size_t n );
void ip_stats_ipv6 ( ip_stats_t *s, const uint8_t *d, size_t n );


#endif /* __TVH_IP_STATS_H__ */
