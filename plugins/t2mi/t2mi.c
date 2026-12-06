/*
 *  Tvheadend - a TS carried in a PID of another TS (T2-MI, data piping)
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

#include <string.h>
#include "t2mi.h"
#include "crc32.h"

#define TS_SIZE           188
#define T2MI_TYPE_BBFRAME 0x00
#define T2MI_TYPE_L1CUR   0x10
/* an L1-current packet (TS 102 773): frame_idx, rfu, then the L1-pre
 * signalling of the T2 frame (168 bits), the length of the configurable
 * L1-post signalling (16 bits) and that signalling (EN 302 755 7.2.3.1:
 * SUB_SLICES_PER_FRAME 15 bits, NUM_PLP 8 bits, ...) */
#define T2MI_L1_PRE       (2 + 21)
#define T2MI_L1_CONF      (T2MI_L1_PRE + 2)
#define T2MI_BBF_HEADER   3       /* frame_idx, plp_id, intl_frame_start */

/* **************************************************************************
 * T2-MI
 * *************************************************************************/

/* something was lost: the next frame of every PLP says so */
static void
t2mi_gap ( t2mi_t *tm )
{
  memset(tm->tm_gap, 0xff, sizeof(tm->tm_gap));
}

/* the packet begun is lost: on at the next start of a packet */
static void
t2mi_t2mi_lost ( t2mi_t *tm )
{
  tm->tm_pkt_len = 0;
  tm->tm_pkt_sync = 0;
  t2mi_gap(tm);
}

/* a T2-MI packet with a good CRC, pl bytes of payload */
static void
t2mi_t2mi_packet ( t2mi_t *tm, const uint8_t *pkt, size_t pl )
{
  const uint8_t *d = pkt + T2MI_HEADER;
  int gap;
  int plp;

  /* the packets of one T2-MI stream: the PLPs, the packet count and the L1
   * are of a T2 system each, another one in the PID would be mixed in */
  if (tm->tm_stream_id < 0)
    tm->tm_stream_id = pkt[3] & 0x07;
  if ((pkt[3] & 0x07) != tm->tm_stream_id)
    return;
  tm->tm_packets++;
  /* the count goes over all packets: one lost, the user packet begun in
   * a BBFrame before may be lost with it. (Those with a wrong CRC are
   * counted as such, not as lost) */
  if (tm->tm_count >= 0 && pkt[1] != ((tm->tm_count + 1) & 0xff)) {
    const unsigned missing = (pkt[1] - tm->tm_count - 1) & 0xff;

    tm->tm_lost += missing > tm->tm_crc_since ? missing - tm->tm_crc_since : 0;
    t2mi_gap(tm);
  }
  tm->tm_count = pkt[1];
  tm->tm_crc_since = 0;
  /* how many PLPs the signal has */
  if (pkt[0] == T2MI_TYPE_L1CUR && pl >= T2MI_L1_CONF + 3 &&
      ((d[T2MI_L1_PRE] << 8) | d[T2MI_L1_PRE + 1]) >= 23) {
    const int n = ((d[T2MI_L1_CONF + 1] & 0x01) << 7) | (d[T2MI_L1_CONF + 2] >> 1);
    if (n > 0)
      tm->tm_num_plp = n;
  }
  if (pkt[0] != T2MI_TYPE_BBFRAME || pl < T2MI_BBF_HEADER + BBFRAME_HEADER)
    return;
  plp = d[1];
  gap = (tm->tm_gap[plp >> 5] >> (plp & 31)) & 1;
  tm->tm_gap[plp >> 5] &= ~(1u << (plp & 31));
  tm->tm_frame_cb(tm->tm_opaque, plp, d + T2MI_BBF_HEADER, pl - T2MI_BBF_HEADER, gap);
}

/* the complete packets of the buffer */
static void
t2mi_t2mi_parse ( t2mi_t *tm )
{
  const uint8_t *b = tm->tm_pkt;
  size_t start = 0;
  size_t pl;
  size_t tot;
  uint32_t crc;

  while (tm->tm_pkt_len - start >= T2MI_HEADER) {
    pl = ((((size_t)b[start + 4] << 8) | b[start + 5]) + 7) >> 3;
    tot = T2MI_HEADER + pl + 4;
    if (tm->tm_pkt_len - start < tot)
      break;
    crc = ((uint32_t)b[start + tot - 4] << 24) | ((uint32_t)b[start + tot - 3] << 16) |
          ((uint32_t)b[start + tot - 2] << 8) | b[start + tot - 1];
    if (decap_crc32_mpeg(0xffffffff, b + start, tot - 4) != crc) {
      tm->tm_crc_errors++;
      tm->tm_crc_since++;
      t2mi_t2mi_lost(tm);
      return;
    }
    t2mi_t2mi_packet(tm, b + start, pl);
    start += tot;
  }
  if (start > 0) {
    tm->tm_pkt_len -= start;
    memmove(tm->tm_pkt, tm->tm_pkt + start, tm->tm_pkt_len);
  }
}

static void
t2mi_t2mi_append ( t2mi_t *tm, const uint8_t *p, size_t len )
{
  if (tm->tm_pkt_len + len > sizeof(tm->tm_pkt)) {
    t2mi_t2mi_lost(tm);
    return;
  }
  memcpy(tm->tm_pkt + tm->tm_pkt_len, p, len);
  tm->tm_pkt_len += len;
  t2mi_t2mi_parse(tm);
}

/* the payload of a packet of the PID */
static void
t2mi_t2mi_input ( t2mi_t *tm, const uint8_t *p, size_t len, int pusi )
{
  size_t ptr;

  if (!pusi) {
    if (tm->tm_pkt_sync)
      t2mi_t2mi_append(tm, p, len);
    return;
  }
  ptr = p[0];
  p++;
  len--;
  if (ptr > len) {
    t2mi_t2mi_lost(tm);
    return;
  }
  /* the bytes before the pointer end the packet before; what is left of
   * it then (stuffing, or a packet that lost bytes) goes */
  if (tm->tm_pkt_sync)
    t2mi_t2mi_append(tm, p, ptr);
  else if (tm->tm_found)
    tm->tm_resyncs++;
  tm->tm_pkt_len = 0;
  tm->tm_pkt_sync = 1;
  tm->tm_found = 1;
  t2mi_t2mi_append(tm, p + ptr, len - ptr);
}

/* **************************************************************************
 * Plain piping
 * *************************************************************************/

/* from i on: a sync byte with the next one a packet on; len - TS_SIZE or
 * more if there is none */
static size_t
t2mi_pipe_sync ( const uint8_t *b, size_t i, size_t len )
{
  while (i + TS_SIZE < len && (b[i] != 0x47 || b[i + TS_SIZE] != 0x47))
    i++;
  return i;
}

static void
t2mi_pipe_input ( t2mi_t *tm, const uint8_t *p, size_t len )
{
  uint8_t *b = tm->tm_pipe;
  size_t i = 0;

  /* less than a packet is kept, or a packet whose successor is not there
   * yet: the payload fits behind it */
  memcpy(b + tm->tm_pipe_len, p, len);
  tm->tm_pipe_len += len;
  for (;;) {
    if (!tm->tm_pipe_sync) {
      i = t2mi_pipe_sync(b, i, tm->tm_pipe_len);
      if (i + TS_SIZE >= tm->tm_pipe_len)
        break;
      tm->tm_pipe_sync = 1;
      if (tm->tm_found)
        tm->tm_resyncs++;
      tm->tm_found = 1;
    }
    if (tm->tm_pipe_len - i < TS_SIZE)
      break;
    if (b[i] != 0x47) {
      tm->tm_pipe_sync = 0;
      continue;
    }
    tm->tm_ts_cb(tm->tm_opaque, b + i);
    i += TS_SIZE;
  }
  tm->tm_pipe_len -= i;
  memmove(b, b + i, tm->tm_pipe_len);
}

/* **************************************************************************
 * The packets of the PID
 * *************************************************************************/

void
t2mi_packet ( t2mi_t *tm, const uint8_t *ts )
{
  const uint8_t *p = ts + 4;
  size_t len = TS_SIZE - 4;
  int cc = ts[3] & 0x0f;

  tm->tm_in++;
  if ((ts[3] & 0x10) == 0)
    return;                       /* no payload */
  if (tm->tm_cc >= 0 && cc != ((tm->tm_cc + 1) & 0x0f)) {
    if (cc == tm->tm_cc)
      return;                     /* the packet again */
    t2mi_t2mi_lost(tm);
    tm->tm_pipe_len = 0;
    tm->tm_pipe_sync = 0;
    /* (T2-MI counts its own packets: their count tells what was lost) */
    if (tm->tm_format == T2MI_FORMAT_PIPING)
      tm->tm_lost += (unsigned)(cc - tm->tm_cc - 1) & 0x0f;
  }
  tm->tm_cc = cc;
  if (ts[3] & 0x20) {
    if (ts[4] > TS_SIZE - 6)
      return;                     /* the adaptation field takes it all */
    p += 1 + ts[4];
    len -= 1 + ts[4];
  }
  if (tm->tm_format == T2MI_FORMAT_T2MI)
    t2mi_t2mi_input(tm, p, len, ts[1] & 0x40);
  else
    t2mi_pipe_input(tm, p, len);
}

static void
t2mi_init ( t2mi_t *tm, int format, void *opaque )
{
  memset(tm, 0, sizeof(*tm));
  tm->tm_format = format;
  tm->tm_opaque = opaque;
  tm->tm_cc = -1;
  tm->tm_count = -1;
  tm->tm_stream_id = -1;
  t2mi_gap(tm);
}

void
t2mi_init_t2mi ( t2mi_t *tm, t2mi_frame_cb_t cb, void *opaque )
{
  t2mi_init(tm, T2MI_FORMAT_T2MI, opaque);
  tm->tm_frame_cb = cb;
}

void
t2mi_init_piping ( t2mi_t *tm, bbframe_ts_cb_t cb, void *opaque )
{
  t2mi_init(tm, T2MI_FORMAT_PIPING, opaque);
  tm->tm_ts_cb = cb;
}
