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

#include "ip_ts.h"

/* sync bytes every 188 bytes (n: a multiple of 188, not 0) */
static int
ip_ts_sync ( const uint8_t *d, size_t n )
{
  size_t i;

  for (i = 0; i < n; i += 188)
    if (d[i] != 0x47)
      return 0;
  return 1;
}

int
ip_ts_payload ( const uint8_t *d, size_t n, size_t *off, int *rtp_pt )
{
  size_t h;

  *off = 0;
  *rtp_pt = -1;
  if (n >= 188 && n % 188 == 0 && ip_ts_sync(d, n))
    return 1;
  /* RTP (version 2): its header, the CSRCs and the extension */
  if (n >= 12 + 188 && (d[0] >> 6) == 2) {
    h = 12 + 4 * (size_t)(d[0] & 0x0f);
    if ((d[0] & 0x10) && h + 4 <= n)
      h += 4 + 4 * (((size_t)d[h + 2] << 8) | d[h + 3]);
    if (h < n && (n - h) % 188 == 0 && ip_ts_sync(d + h, n - h)) {
      *off = h;
      *rtp_pt = d[1] & 0x7f;
      return 1;
    }
  }
  /* a header of the sender: two packets after it at least, a single sync
   * byte tells nothing */
  for (h = 1; h <= IP_TS_HEADER_MAX && h + 2 * 188 <= n; h++)
    if ((n - h) % 188 == 0 && ip_ts_sync(d + h, n - h)) {
      *off = h;
      return 1;
    }
  return 0;
}
