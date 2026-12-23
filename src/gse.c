/*
 *  Tvheadend - GSE (Generic Stream Encapsulation, TS 102 606-1)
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
 *
 *  The GSE header, the packets of a BBFrame, GSE-HEM and the putting
 *  together of fragments follow dvb-gse (https://github.com/daniestevez/dvb-gse),
 *  by Daniel Estevez, under this license:
 *
 *  Permission is hereby granted, free of charge, to any person obtaining a
 *  copy of this software and associated documentation files (the
 *  "Software"), to deal in the Software without restriction, including
 *  without limitation the rights to use, copy, modify, merge, publish,
 *  distribute, sublicense, and/or sell copies of the Software, and to permit
 *  persons to whom the Software is furnished to do so, subject to the
 *  following conditions:
 *
 *  The above copyright notice and this permission notice shall be included
 *  in all copies or substantial portions of the Software.
 *
 *  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 *  OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 *  MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN
 *  NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
 *  DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 *  OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
 *  USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/*
 * A GSE packet: S(tart), E(nd), LT (label type: 6 bytes, 3 bytes,
 * broadcast, re-use) and the GSE length (12 bits, the bytes after these
 * 2); a fragment ID unless S and E; the total length if S and not E; the
 * protocol type and the label if S; then the data, of a last fragment
 * with the CRC-32 of the PDU (total length, protocol type, label, data).
 * The CRC-32 decides: some encoders put another total length (NRK on 1W:
 * 2 bytes more in each PDU, every CRC-32 right), as dvb-gse's option to
 * skip the check of the length knows.
 * S = E = 0 with LT 0 is padding: the rest of the data field.
 *
 * Continuous GSE: the packets of a BBFrame start at its data field, a
 * label re-use takes the label of the packet before in the frame.
 * GSE-HEM (TS/GS 10, DVB-S2X): packets go on from frame to frame; SYNCD
 * says where the first one that starts in a frame begins (0xFFFF: none).
 */

#include "gse.h"
#include "crc32.h"

#include <stdlib.h>
#include <string.h>

#define GSE_LT_6     0
#define GSE_LT_3     1
#define GSE_LT_BC    2
#define GSE_LT_REUSE 3

/* bytes a PDU may have more than its total length says (a wrong total
 * length; more is data that does not belong to it) */
#define GSE_LENGTH_SLACK 64

/* What the fragments of PDUs may hold: a total length tells up to 64 KB, and
 * there are 256 fragment IDs - a stream that begins PDUs and never ends them
 * would keep 32 MB. A buffer that grew beyond GSE_DEFRAG_KEEP goes when its
 * PDU is done; the buffers of a decoder hold GSE_DEFRAG_BUDGET at most: when
 * more is asked for, PDUs begun more than GSE_DEFRAG_FRAMES frames before
 * (and the buffers of fragment IDs that have none) go first, else the PDU
 * that asks does */
#define GSE_DEFRAG_KEEP   16384
#define GSE_DEFRAG_BUDGET (1024 * 1024)
#define GSE_DEFRAG_FRAMES 256

typedef struct gse_label {
  uint8_t data[6];
  int     len;                   /* -1: none */
} gse_label_t;

typedef struct gse_header {
  int         start, end, lt;
  int         gse_length;        /* bytes after the first two */
  int         frag_id;           /* -1 none */
  int         total_length;      /* -1 none */
  int         protocol_type;     /* -1 none */
  gse_label_t label;             /* of a start packet (re-use: the one before) */
  int         len;               /* bytes of the header in the packet */
} gse_header_t;

typedef struct gse_defrag {
  int         active;
  int         total_length;
  uint16_t    protocol_type;
  gse_label_t label;
  uint32_t    crc;
  size_t      length;            /* counted against the total length */
  uint64_t    start;             /* the frame its first fragment came in */
  uint8_t    *buf;               /* the data of the fragments */
  size_t      have, cap;
} gse_defrag_t;

struct gse {
  gse_defrag_t defrag[256];
  size_t       defrag_bytes;     /* the buffers of all of them */
  /* GSE-HEM: the end of the frame before (a packet that goes on) */
  uint8_t     *hem;
  size_t       hem_len, hem_cap;
  gse_label_t  hem_label;
  int          hem_sync;         /* in step with the packets */
  int          hem_found;        /* ... once */
  /* a checksum of the frame's own (gse_frame_sum): frames in a row that had
   * it, up to GSE_FSUM_SURE; and, once it is sure, those in a row without */
  unsigned     fsum_run, fsum_miss;
  gse_counts_t counts;
};

gse_t *
gse_create ( void )
{
  gse_t *g = calloc(1, sizeof(*g));

  if (g == NULL)
    return NULL;
  g->hem_label.len = -1;
  return g;
}

void
gse_destroy ( gse_t *g )
{
  int i;

  if (g == NULL)
    return;
  for (i = 0; i < 256; i++)
    free(g->defrag[i].buf);
  free(g->hem);
  free(g);
}

const gse_counts_t *
gse_counts ( const gse_t *g )
{
  return &g->counts;
}

void
gse_gap ( gse_t *g )
{
  g->hem_len = 0;
  g->hem_label.len = -1;
  g->hem_sync = 0;
}

size_t
gse_buffered ( const gse_t *g )
{
  return g->defrag_bytes + g->hem_cap;
}

#define GSE_PADDING  -1
#define GSE_SHORT    -2
#define GSE_BAD      -3

/* the header at b (n bytes); 0, or GSE_PADDING, GSE_SHORT (the bytes end
 * in it), GSE_BAD (a label re-use without a label before) */
static int
gse_header ( const uint8_t *b, size_t n, const gse_label_t *reuse, gse_header_t *h )
{
  size_t p = 2, ll;

  /* (padding is told by four bits: a single byte left of a data field can
   * be it) */
  if (n < 1)
    return GSE_SHORT;
  h->start = !!(b[0] & 0x80);
  h->end = !!(b[0] & 0x40);
  h->lt = (b[0] >> 4) & 3;
  if (!h->start && !h->end && h->lt == GSE_LT_6)
    return GSE_PADDING;
  if (n < 2)
    return GSE_SHORT;
  h->gse_length = ((b[0] & 0x0f) << 8) | b[1];
  h->frag_id = h->total_length = h->protocol_type = -1;
  h->label.len = -1;
  if (!h->start || !h->end) {
    if (p + 1 > n)
      return GSE_SHORT;
    h->frag_id = b[p++];
  }
  if (h->start && !h->end) {
    if (p + 2 > n)
      return GSE_SHORT;
    h->total_length = (b[p] << 8) | b[p + 1];
    p += 2;
  }
  if (h->start) {
    if (p + 2 > n)
      return GSE_SHORT;
    h->protocol_type = (b[p] << 8) | b[p + 1];
    p += 2;
    if (h->lt == GSE_LT_REUSE) {
      if (reuse == NULL || reuse->len < 0)
        return GSE_BAD;
      h->label = *reuse;
    } else {
      ll = h->lt == GSE_LT_6 ? 6 : h->lt == GSE_LT_3 ? 3 : 0;
      if (p + ll > n)
        return GSE_SHORT;
      memcpy(h->label.data, b + p, ll);
      h->label.len = (int)ll;
      p += ll;
    }
  }
  h->len = (int)p;
  return 0;
}

/* the packet n bytes at b start with: 1 a whole one (*plen its length),
 * GSE_SHORT one that goes on after them, GSE_PADDING, GSE_BAD */
static int
gse_packet_at ( const uint8_t *b, size_t n, const gse_label_t *reuse,
                gse_header_t *h, size_t *plen )
{
  size_t total;
  int r;

  if ((r = gse_header(b, n, reuse, h)) != 0)
    return r;
  total = 2 + (size_t)h->gse_length;
  if (total < (size_t)h->len)
    return GSE_BAD;
  if (total > n)
    return GSE_SHORT;
  *plen = total;
  return 1;
}

static void
gse_defrag_free ( gse_t *g, gse_defrag_t *d )
{
  g->defrag_bytes -= d->cap;
  free(d->buf);
  d->buf = NULL;
  d->have = d->cap = 0;
}

/* the PDU of a fragment ID is done, put together or not: a large buffer goes */
static void
gse_defrag_end ( gse_t *g, gse_defrag_t *d )
{
  d->active = 0;
  if (d->cap > GSE_DEFRAG_KEEP)
    gse_defrag_free(g, d);
}

/* more is asked for than the budget has: the buffers of the other fragment
 * IDs that have no PDU, or one begun long ago, go */
static void
gse_defrag_sweep ( gse_t *g, const gse_defrag_t *keep )
{
  gse_defrag_t *d;
  int i;

  for (i = 0; i < 256; i++) {
    d = &g->defrag[i];
    if (d == keep || d->buf == NULL)
      continue;
    if (d->active && g->counts.frames - d->start <= GSE_DEFRAG_FRAMES)
      continue;
    if (d->active)
      g->counts.dropped++;
    d->active = 0;
    gse_defrag_free(g, d);
  }
}

/* the PDU of a fragment ID taken: its buffer for at least n more bytes */
static int
gse_defrag_room ( gse_t *g, gse_defrag_t *d, size_t n )
{
  uint8_t *b;
  size_t cap;

  if (d->have + n <= d->cap)
    return 0;
  cap = d->cap ? d->cap : 2048;
  while (cap < d->have + n)
    cap *= 2;
  if (g->defrag_bytes - d->cap + cap > GSE_DEFRAG_BUDGET) {
    gse_defrag_sweep(g, d);
    if (g->defrag_bytes - d->cap + cap > GSE_DEFRAG_BUDGET)
      return -1;
  }
  if ((b = realloc(d->buf, cap)) == NULL)
    return -1;
  g->defrag_bytes += cap - d->cap;
  d->buf = b;
  d->cap = cap;
  return 0;
}

/* a packet (header h, data d of n bytes): its PDU when complete to cb */
static void
gse_take ( gse_t *g, const gse_header_t *h, const uint8_t *d, size_t n,
           gse_pdu_cb_t cb, void *opaque )
{
  gse_defrag_t *f;
  gse_pdu_t pdu;
  uint8_t b[2];
  uint32_t crc;

  if (h->start && h->end) {
    pdu.protocol_type = (uint16_t)h->protocol_type;
    memcpy(pdu.label, h->label.data, sizeof(pdu.label));
    pdu.label_len = h->label.len;
    pdu.fragmented = 0;
    pdu.data = d;
    pdu.len = n;
    cb(opaque, &pdu);
    return;
  }
  f = &g->defrag[h->frag_id];
  if (h->start) {
    /* a new PDU (one of the same ID not finished goes) */
    f->active = 1;
    f->total_length = h->total_length;
    f->protocol_type = (uint16_t)h->protocol_type;
    f->label = h->label;
    f->have = 0;
    f->start = g->counts.frames;
    b[0] = h->total_length >> 8;
    b[1] = h->total_length;
    f->crc = decap_crc32_mpeg(0xffffffff, b, 2);
    b[0] = h->protocol_type >> 8;
    b[1] = h->protocol_type;
    f->crc = decap_crc32_mpeg(f->crc, b, 2);
    f->length = 2;
    if (h->lt != GSE_LT_REUSE) {
      f->crc = decap_crc32_mpeg(f->crc, h->label.data, h->label.len);
      f->length += h->label.len;
    }
  } else if (!f->active) {
    return;                                     /* its start was lost */
  }
  if (h->end) {
    f->active = 0;
    if (n < 4) {
      g->counts.length_errors++;
      gse_defrag_end(g, f);
      return;
    }
    n -= 4;
  }
  f->crc = decap_crc32_mpeg(f->crc, d, n);
  f->length += n;
  if (f->length > (size_t)f->total_length + GSE_LENGTH_SLACK) {
    g->counts.length_errors++;
    gse_defrag_end(g, f);
    return;
  }
  if (gse_defrag_room(g, f, n)) {
    g->counts.dropped++;
    gse_defrag_end(g, f);
    return;
  }
  memcpy(f->buf + f->have, d, n);
  f->have += n;
  if (!h->end)
    return;
  crc = ((uint32_t)d[n] << 24) | ((uint32_t)d[n + 1] << 16) | ((uint32_t)d[n + 2] << 8) | d[n + 3];
  if (crc != f->crc) {
    g->counts.crc_errors++;
    gse_defrag_end(g, f);
    return;
  }
  pdu.protocol_type = f->protocol_type;
  memcpy(pdu.label, f->label.data, sizeof(pdu.label));
  pdu.label_len = f->label.len;
  pdu.fragmented = 1;
  pdu.data = f->buf;
  pdu.len = f->have;
  cb(opaque, &pdu);
  gse_defrag_end(g, f);
}

/* the packets of n bytes from b on (label: re-use, updated); the bytes
 * used up by whole packets */
static size_t
gse_packets ( gse_t *g, const uint8_t *b, size_t n, gse_label_t *label,
              int hem, gse_pdu_cb_t cb, void *opaque )
{
  gse_header_t h;
  size_t p = 0, len = 0;
  int r;

  while (p < n) {
    r = gse_packet_at(b + p, n - p, label, &h, &len);
    if (r != 1) {
      /* GSE-HEM: a packet that goes on in the next frame stays; in a
       * frame of continuous GSE it is as wrong as a bad one */
      if (r == GSE_BAD || (r == GSE_SHORT && !hem))
        g->counts.corrupt++;
      return hem && r == GSE_SHORT ? p : n;
    }
    if (h.label.len >= 0)
      *label = h.label;
    gse_take(g, &h, b + p + h.len, len - h.len, cb, opaque);
    p += len;
  }
  return p;
}

/*
 * A checksum of the frame's own. A sender may end the data field of every
 * frame with a CRC-32 of what stands before it (CRC-32/MPEG-2, as that of
 * a GSE PDU). It is no part of the standard; seen on the carrier of a hub
 * with ACM (36E 11520.8 H), in every frame. Read as GSE the four bytes are
 * padding in a frame that has padding, and in a full one a packet header of
 * any kind - what no GSE packet is, and now and then a short one that is.
 *
 * A data field whose last four bytes are that sum of the rest is taken
 * without them. When GSE_FSUM_SURE frames in a row had it the stream has
 * it: a frame whose sum is wrong is a damaged one then and is left out,
 * until GSE_FSUM_GONE in a row were wrong (the stream has it no more).
 * 1: the data field is n bytes (as it was, or without the sum), 0: the
 * frame is left out.
 */
#define GSE_FSUM_SURE 8
#define GSE_FSUM_GONE 32

static int
gse_frame_sum ( gse_t *g, const uint8_t *d, size_t *n )
{
  const size_t m = *n;

  if (m > 4 && decap_crc32_mpeg(0xffffffffu, d, m - 4) ==
               (((uint32_t)d[m - 4] << 24) | ((uint32_t)d[m - 3] << 16) |
                ((uint32_t)d[m - 2] << 8) | d[m - 1])) {
    *n = m - 4;
    g->counts.frame_sums++;
    if (g->fsum_run < GSE_FSUM_SURE)
      g->fsum_run++;
    g->fsum_miss = 0;
    return 1;
  }
  if (g->fsum_run < GSE_FSUM_SURE) {
    g->fsum_run = 0;
    return 1;
  }
  g->counts.frame_sum_errors++;
  if (++g->fsum_miss >= GSE_FSUM_GONE)
    g->fsum_run = g->fsum_miss = 0;
  return 0;
}

static int
gse_hem_add ( gse_t *g, const uint8_t *b, size_t n )
{
  uint8_t *nb;
  size_t cap;

  if (g->hem_len + n > g->hem_cap) {
    cap = g->hem_cap ? g->hem_cap : 8192;
    while (cap < g->hem_len + n)
      cap *= 2;
    if ((nb = realloc(g->hem, cap)) == NULL)
      return -1;
    g->hem = nb;
    g->hem_cap = cap;
  }
  memcpy(g->hem + g->hem_len, b, n);
  g->hem_len += n;
  return 0;
}

void
gse_bbframe ( gse_t *g, const uint8_t *frame, size_t len,
              gse_pdu_cb_t cb, void *opaque )
{
  const uint8_t *d = frame + GSE_BBHEADER;
  size_t n, dfl, syncd, used, plen = 0;
  gse_label_t label = { .len = -1 };
  int cut;
  gse_header_t h;
  int step;
  int r;

  if (len < GSE_BBHEADER)
    return;
  /* the data field: what is behind it is padding (a frame of a T2 PLP out
   * of T2-MI has it, up to Kbch) */
  n = len - GSE_BBHEADER;
  dfl = ((size_t)frame[4] << 8 | frame[5]) >> 3;
  /* a frame that lost packets comes cut short (a source gives what came of
   * it): its packets up to there are whole. The one that is cut is no data
   * that is no GSE, and the end of the data field with a checksum of the
   * frame is not there - the loss is told with the frame after it */
  cut = n < dfl;
  if (n > dfl)
    n = dfl;
  g->counts.frames++;
  if (n == 0)
    return;                                     /* an empty data field */

  if (((frame[0] >> 6) & 3) != 2) {
    /* continuous GSE: the packets of the frame */
    g->hem_len = 0;
    if (cut)
      gse_packets(g, d, n, &label, 1, cb, opaque);
    else if (gse_frame_sum(g, d, &n))
      gse_packets(g, d, n, &label, 0, cb, opaque);
    return;
  }

  /* GSE-HEM: in step with its packets where the one begun goes on in the
   * frame, or none was begun and one starts with it; else they are found
   * again at SYNCD */
  syncd = ((size_t)frame[7] << 8) | frame[8];
  if (syncd == 0xffff) {
    /* no packet starts in it: all of it goes on the one before, which may
     * end with it (with none begun it is the rest of one not seen) */
    if (g->hem_len == 0) {
      g->hem_sync = 0;
      return;
    }
    if (gse_hem_add(g, d, n)) {
      g->hem_len = 0;
      g->hem_sync = 0;
      return;
    }
    r = gse_packet_at(g->hem, g->hem_len, &g->hem_label, &h, &plen);
    if (r == 1 && plen == g->hem_len) {
      if (h.label.len >= 0)
        g->hem_label = h.label;
      gse_take(g, &h, g->hem + h.len, plen - h.len, cb, opaque);
      g->hem_len = 0;
    } else if (r != GSE_SHORT) {
      g->hem_len = 0;
      g->hem_sync = 0;
    }
    return;
  }
  if (syncd & 7 || syncd / 8 >= n) {
    g->hem_len = 0;
    g->hem_sync = 0;
    return;
  }
  syncd /= 8;
  step = g->hem_sync && (g->hem_len || syncd == 0);
  if (g->hem_len) {
    /* the one begun ends where SYNCD says the next starts, or it is lost */
    if (syncd > 0 && gse_hem_add(g, d, syncd) == 0 &&
        gse_packet_at(g->hem, g->hem_len, &g->hem_label, &h, &plen) == 1 && plen == g->hem_len) {
      if (h.label.len >= 0)
        g->hem_label = h.label;
      gse_take(g, &h, g->hem + h.len, plen - h.len, cb, opaque);
    } else {
      step = 0;
    }
    g->hem_len = 0;
  }
  if (!step && g->hem_found)
    g->counts.hem_resyncs++;
  g->hem_sync = g->hem_found = 1;
  used = gse_packets(g, d + syncd, n - syncd, &g->hem_label, 1, cb, opaque);
  if (syncd + used < n && gse_hem_add(g, d + syncd + used, n - syncd - used)) {
    g->hem_len = 0;
    g->hem_sync = 0;
  }
}

/* **************************************************************************
 * The IP datagram of a PDU
 * *************************************************************************/

#define GSE_TYPE_HUB    0x0002  /* as VSAT hubs use it */
#define GSE_HUB_HEAD    3       /* its own header ... */
#define GSE_HUB_TAIL    2       /* ... and what follows the datagram */
#define GSE_ETHER_HEAD  14

/* an IPv4 datagram of n bytes at p: its header says so, and sums up */
static int
gse_ipv4_is ( const uint8_t *p, size_t n )
{
  uint32_t sum = 0;
  size_t hl, i;

  if (n < 20 || (p[0] >> 4) != 4)
    return 0;
  hl = (size_t)(p[0] & 0x0f) * 4;
  if (hl < 20 || hl > n || (((size_t)p[2] << 8) | p[3]) != n)
    return 0;
  for (i = 0; i < hl; i += 2)
    sum += ((uint32_t)p[i] << 8) | p[i + 1];
  sum = (sum & 0xffff) + (sum >> 16);
  sum = (sum & 0xffff) + (sum >> 16);
  return sum == 0xffff;
}

const uint8_t *
gse_pdu_ip ( const gse_pdu_t *pdu, size_t *len, int *v6 )
{
  const uint8_t *p = pdu->data;
  size_t n = pdu->len;

  *v6 = pdu->protocol_type == 0x86dd;
  *len = n;
  if (pdu->protocol_type == 0x0800 || pdu->protocol_type == 0x86dd)
    return p;
  if (pdu->protocol_type != GSE_TYPE_HUB || n < GSE_HUB_HEAD + 20 + GSE_HUB_TAIL)
    return NULL;
  p += GSE_HUB_HEAD;
  n -= GSE_HUB_HEAD + GSE_HUB_TAIL;
  if (!gse_ipv4_is(p, n)) {
    /* an Ethernet frame: its two addresses, the type of IPv4, the datagram */
    if (n < GSE_ETHER_HEAD + 20 || p[12] != 0x08 || p[13] != 0x00)
      return NULL;
    p += GSE_ETHER_HEAD;
    n -= GSE_ETHER_HEAD;
    if (!gse_ipv4_is(p, n))
      return NULL;
  }
  *len = n;
  return p;
}
