/*
 *  Tvheadend - MPEG-TS in the UDP datagrams of an IP multicast group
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

#ifndef __TVH_IP_TS_H__
#define __TVH_IP_TS_H__

#include <stddef.h>
#include <stdint.h>

/*
 * The TS packets of a UDP payload: all of it, or what follows an RTP header
 * or a short header of the sender (sync bytes every 188 bytes up to the end
 * tell it).
 * Plain computation: no tvheadend state, no locks.
 */

#define IP_TS_HEADER_MAX 32     /* the longest header of a sender */

/* the TS packets of a UDP payload (n bytes) start at *off and go to its
 * end: 0, or after the RTP header (*rtp_pt its payload type, else -1), or
 * after a header of the sender. 0: no TS */
int ip_ts_payload ( const uint8_t *d, size_t n, size_t *off, int *rtp_pt );

#endif /* __TVH_IP_TS_H__ */
