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

/*
 * The numbers of RTP followed past their 16 and 32 bits (src/rtp.c): over
 * their end, packets missing, late and twice, a sender that starts again.
 */

#include "rtp.h"

#include <stdio.h>

static int failed;

static void
is ( const char *what, long long got, long long want )
{
  if (got != want)
    failed = 1;
  printf("%s  rtp: %s", got == want ? "ok  " : "FAIL", what);
  if (got != want)
    printf(": got %lld, expected %lld", got, want);
  printf("\n");
}

int
main ( void )
{
  rtp_seq_t s = { 0 };
  rtp_clock_t c = { .rate = 90000 };
  unsigned lost;
  int64_t t;

  rtp_seq_feed(&s, 65534, &lost);
  is("the numbers go on over their end", rtp_seq_feed(&s, 65535, &lost) + rtp_seq_feed(&s, 0, &lost), RTP_SEQ_NEXT);
  rtp_seq_feed(&s, 5, &lost);
  is("four are missing", lost, 4);
  is("one of them late", rtp_seq_feed(&s, 3, &lost), RTP_SEQ_DROP);
  is("the last one twice", rtp_seq_feed(&s, 5, &lost), RTP_SEQ_DROP);
  is("2999 missing", rtp_seq_feed(&s, 3005, &lost) == RTP_SEQ_NEXT ? lost : 0, 2999);
  is("one far off alone", rtp_seq_feed(&s, 40000, &lost), RTP_SEQ_DROP);
  is("... and on as before", rtp_seq_feed(&s, 3006, &lost), RTP_SEQ_NEXT);
  rtp_seq_feed(&s, 23007, &lost);
  is("a long outage: anew with the second packet", rtp_seq_feed(&s, 23008, &lost), RTP_SEQ_ANEW);
  is("... 20001 missing", lost, 20001);
  rtp_seq_feed(&s, 0, &lost);
  is("a sender from 0 again", rtp_seq_feed(&s, 1, &lost), RTP_SEQ_ANEW);
  is("... nobody knows how many are missing", rtp_seq_feed(&s, 2, &lost) == RTP_SEQ_NEXT ? lost : 1, 0);

  rtp_clock_feed(&c, 0xffffff00u, 0);
  rtp_clock_feed(&c, 0xffffff00u + 3600, 0);
  is("the time goes on over the end of its 32 bits", c.ext, 0xffffff00LL + 3600);
  rtp_clock_feed(&c, 0xffffff00u, 0);
  is("a picture from before the last one", c.ext, 0xffffff00LL);
  is("... the latest stays", c.ext_max, 0xffffff00LL + 3600);
  t = c.ext_max;
  is("a step of 9 s is none anew", rtp_clock_feed(&c, 0xffffff00u + 3600 + 810000, 0), 0);
  is("... and counted", c.ext_max - t, 810000);
  t = c.ext_max;
  is("one of 11 s is", rtp_clock_feed(&c, c.last + 990000, 0), 1);
  is("... 40 ms on", c.ext_max - t, 3600);
  is("one back of 2 s is", rtp_clock_feed(&c, c.last - 180000, 0), 1);
  is("another source is", rtp_clock_feed(&c, c.last + 1, 1), 1);
  is("... the time never goes back", c.ext - t, 3 * 3600);
  is("a time stamp near the last one", rtp_clock_at(&c, c.last - 100) - c.ext, -100);
  return failed;
}
