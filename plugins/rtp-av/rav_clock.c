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

#include "rav_clock.h"

#include <math.h>
#include <string.h>

int
rav_clock_feed ( rav_clock_t *c, uint32_t ssrc, uint32_t ts, int anew )
{
  if (!c->rtp.set)
    c->ssrc = ssrc;
  anew = rtp_clock_feed(&c->rtp, ts, anew || ssrc != c->ssrc);
  c->ssrc = ssrc;
  if (anew)
    c->sr.set = 0;
  if (c->sr_next.set && c->sr_next.ssrc == ssrc) {   /* came before its first packet */
    c->sr = c->sr_next;
    c->sr.ext = rtp_clock_at(&c->rtp, c->sr.rtp);
    c->sr_next.set = 0;
  }
  return anew;
}

void
rav_clock_report ( rav_clock_t *c, uint32_t ssrc, uint32_t ntp_s, uint32_t ntp_frac, uint32_t rtp )
{
  const int here = c->rtp.set && ssrc == c->ssrc;
  rav_report_t *r = here ? &c->sr : &c->sr_next;

  if (ntp_s == 0 && ntp_frac == 0)
    return;
  r->set = 1;
  r->ssrc = ssrc;
  r->ntp = ntp_s + ntp_frac / 4294967296.0;
  r->rtp = rtp;
  r->ext = here ? rtp_clock_at(&c->rtp, rtp) : 0;
}

void
rav_clock_anchor ( rav_clock_t *c, int64_t pts )
{
  c->ext_anchor = c->rtp.ext_max;
  c->pts_anchor = pts;
  c->anchored = 1;
}

int64_t
rav_clock_pts ( const rav_clock_t *c, int64_t ext )
{
  return c->pts_anchor + (ext - c->ext_anchor) * 90000 / (int64_t)c->rtp.rate;
}

int64_t
rav_clock_now ( const rav_clock_t *c )
{
  return rav_clock_pts(c, c->rtp.ext_max);
}

void
rav_clock_move ( rav_clock_t *c, int64_t pts )
{
  const int64_t ticks = llround((double)pts * c->rtp.rate / 90000.0);

  rtp_clock_move(&c->rtp, ticks);
  c->sr.ext += ticks;
}

rav_sync_t
rav_clock_sync ( rav_clock_t *c, const rav_clock_t *base, double *apart )
{
  double wall;
  int64_t want;

  if (!c->sr.set || !base->sr.set)
    return RAV_SYNC_NONE;
  wall = c->sr.ntp + (double)(c->rtp.ext_max - c->sr.ext) / c->rtp.rate;
  *apart = wall - base->sr.ntp - (double)(base->rtp.ext_max - base->sr.ext) / base->rtp.rate;
  if (fabs(*apart) > RAV_APART)
    return RAV_SYNC_APART;
  want = rav_clock_pts(base, base->sr.ext) + llround((wall - base->sr.ntp) * 90000.0);
  rav_clock_move(c, want - rav_clock_now(c));
  c->placed = 1;
  return RAV_SYNC_DONE;
}
