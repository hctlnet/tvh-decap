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

#ifndef NIP_H
#define NIP_H

#include <stddef.h>
#include <stdint.h>

#include "tvh_decap.h"

/*
 * DVB-NIP (ETSI TS 103 876) as it is received: the IP datagrams of a NIP
 * stream in; the services it carries as HLS or MPEG-DASH presentations found (a probe),
 * or one of them out as a transport stream. A service is told by the
 * multicast group and port of the FLUTE session its segments come in.
 */

typedef struct nip nip_t;

typedef struct nip_ops {
  /* run: packets of the transport stream of the service */
  void (*ts)    (void *opaque, const uint8_t *ts, size_t len);
  /* probe: a service; info one line on it; playable: 0 for one that is
   * encrypted - it is there, and nothing can be made of it */
  void (*found) (void *opaque, uint32_t group, uint16_t port, const char *label, const char *info,
                 int playable);
  /* run: the logo of the service as it was sent */
  void (*logo)  (void *opaque, uint32_t service, const char *mime, const uint8_t *data, size_t len);
  /* a line for the log, level as in syslog */
  void (*log)   (void *opaque, int level, const char *line);
  /* probe, optional (NULL): a carrier of the broadcast network as the network
   * information file of the stream describes it; key: what tells it from the
   * others ("carrier=12441000V"), provider: of its stream ("" not said) */
  void (*carrier) (void *opaque, const decap_carrier_t *c, const char *key, const char *provider);
} nip_ops_t;

/* port 0: a probe - every service of the stream is told when it is seen,
 * and again when it is called something else (its name comes later) */
nip_t *nip_create ( const nip_ops_t *ops, void *opaque, uint32_t group, uint16_t port );
void nip_destroy ( nip_t *n );

/* run: of a presentation that comes as HLS and as MPEG-DASH, DASH is taken
 * (not HLS, which is taken else) */
void nip_set_dash ( nip_t *n, int dash );

/* run: what the host calls the service - before every name of the stream */
void nip_set_name ( nip_t *n, const char *name );

/* an IPv4 datagram of the stream */
void nip_datagram ( nip_t *n, const uint8_t *d, size_t len );

/* a probe: what was found is told as it is now (its end) */
void nip_flush ( nip_t *n );

typedef struct nip_stats {
  uint64_t datagrams;     /* of the protocol, taken */
  uint64_t packets;       /* TS packets given */
  uint64_t lost;          /* segments that did not come whole */
  uint64_t errors;        /* packets of the protocol that did not fit */
} nip_stats_t;

void nip_get_stats ( const nip_t *n, nip_stats_t *st );

#endif /* NIP_H */
