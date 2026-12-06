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

#ifndef DECAP_CONTENT_H
#define DECAP_CONTENT_H

#include "gse_stats.h"
#include "ip_stats.h"

/*
 * What a carrier brings, as one line: the info of the finds of "mpe" and
 * "gse". us: the microseconds the counts cover, for rates; 0: not known,
 * amounts then.
 */

/* IP traffic: multicast with its groups by what they carry, broadcast, and
 * unicast by protocol (no addresses: it is somebody's own). Returns the
 * length of the text, 0: no IP traffic */
size_t decap_ip_text ( const ip_stats_t *st, int64_t us, char *buf, size_t len );

/* what more than half of the IP traffic (its bytes) is: the kind of its
 * multicast groups ("tellicast", "rtp", ... as decap_found_t has it); NULL
 * none is - nothing known of the groups ("udp"), or no kind is the most;
 * "dvb-nip" where the announcement channel of DVB-NIP is, whatever its share */
const char *decap_ip_content ( const ip_stats_t *st );

/* a GSE stream: its IP traffic, the other protocol types, the PDUs and the
 * share of IPv4 */
size_t decap_gse_text ( const gse_stats_result_t *r, int64_t us, char *buf, size_t len );

#endif /* DECAP_CONTENT_H */
