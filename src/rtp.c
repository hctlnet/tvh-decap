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

#include "rtp.h"

#define RTP_SEQ_MISSING 3000    /* packets that may be missing ... */
#define RTP_SEQ_LATE    100     /* ... and how many a packet may be late */
#define RTP_CLOCK_JUMP  10      /* seconds forward: the time stamps start anew */
#define RTP_CLOCK_BACK  1       /* ... and back */

static uint32_t
rtp_be32 ( const uint8_t *p )
{
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

int
rtp_parse ( const uint8_t *d, size_t n, rtp_packet_t *r )
{
  size_t h;
  size_t pad = 0;

  if (n < 12 || (d[0] >> 6) != 2)
    return 0;
  if ((d[1] & 0x7f) >= 72 && (d[1] & 0x7f) <= 76)
    return 0;                   /* RTCP (RFC 5761 4) */
  h = 12 + 4 * (size_t)(d[0] & 0x0f);
  if (n < h)
    return 0;
  if (d[0] & 0x10) {
    if (n < h + 4)
      return 0;
    h += 4 + 4 * (size_t)((d[h + 2] << 8) | d[h + 3]);
    if (n < h)
      return 0;
  }
  if (d[0] & 0x20) {
    pad = d[n - 1];
    if (pad == 0 || h + pad > n)
      return 0;
  }
  r->pt = d[1] & 0x7f;
  r->marker = d[1] >> 7;
  r->seq = (uint16_t)((d[2] << 8) | d[3]);
  r->ts = rtp_be32(d + 4);
  r->ssrc = rtp_be32(d + 8);
  r->pl = d + h;
  r->pll = n - h - pad;
  return r->pll > 0;
}

rtp_seq_kind_t
rtp_seq_feed ( rtp_seq_t *s, uint16_t seq, unsigned *lost )
{
  const uint16_t step = (uint16_t)(seq - s->next);
  rtp_seq_kind_t k = RTP_SEQ_NEXT;

  *lost = 0;
  if (s->set && step >= RTP_SEQ_MISSING) {
    if (step >= 0x10000 - RTP_SEQ_LATE)
      return RTP_SEQ_DROP;
    if (!s->odd_set || seq != s->odd) {
      s->odd_set = 1;
      s->odd = (uint16_t)(seq + 1);
      return RTP_SEQ_DROP;
    }
    k = RTP_SEQ_ANEW;
  }
  /* (half a round and more ahead is rather behind: nobody knows how many) */
  if (s->set && step < 0x8000)
    *lost = step;
  s->set = 1;
  s->next = (uint16_t)(seq + 1);
  s->odd_set = 0;
  return k;
}

int64_t
rtp_clock_at ( const rtp_clock_t *c, uint32_t ts )
{
  return c->ext + (int32_t)(ts - c->last);
}

int
rtp_clock_feed ( rtp_clock_t *c, uint32_t ts, int anew )
{
  int64_t ext;

  if (!c->set) {
    c->set = 1;
    c->last = ts;
    c->ext = c->ext_max = ts;
    return 0;
  }
  ext = rtp_clock_at(c, ts);
  if (ext - c->ext > (int64_t)RTP_CLOCK_JUMP * c->rate || c->ext_max - ext > (int64_t)RTP_CLOCK_BACK * c->rate)
    anew = 1;
  if (anew)
    ext = c->ext_max + c->rate / 25;
  c->last = ts;
  c->ext = ext;
  if (ext > c->ext_max)
    c->ext_max = ext;
  return anew;
}

void
rtp_clock_move ( rtp_clock_t *c, int64_t ticks )
{
  c->ext += ticks;
  c->ext_max += ticks;
}
