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

#include "tvh_decap_host.h"

#include <stdlib.h>
#include <string.h>

#define IQ_BLOCK_PACKETS 64     /* a packet that says what the samples are of, and those after it */
#define IQ_HEADER        24
#define IQ_UNIT          32768  /* samples go out in pieces of about this size */

/* the bytes of a sample */
static size_t
iq_sample_bytes ( int format )
{
  return format == DECAP_IQ_CU8 ? 2 : 1;
}

/* **************************************************************************
 * Samples into packets
 * *************************************************************************/

struct decap_iq_packer {
  decap_iq_t    iq;
  decap_ts_cb_t out;
  void         *opaque;
  uint8_t       pkt[188];
  size_t        fill;           /* bytes of the packet at hand, 0: none begun */
  int           in_block;       /* packets of the block so far */
  uint8_t       cc;
  uint64_t      sample;         /* the samples so far, the lost ones too: the
                                 * number of the next */
  size_t        part;           /* bytes of a sample begun */
};

decap_iq_packer_t *
decap_iq_packer_create ( const decap_iq_t *iq, decap_ts_cb_t out, void *opaque )
{
  decap_iq_packer_t *p = calloc(1, sizeof(*p));

  if (p == NULL)
    return NULL;
  p->iq = *iq;
  p->out = out;
  p->opaque = opaque;
  return p;
}

void
decap_iq_packer_destroy ( decap_iq_packer_t *p )
{
  free(p);
}

/* the next packet begins a block: what was begun is lost - its packet never
 * went out, so its number is free again; its samples stay counted (a
 * sample begun as well) */
static void
iq_packer_anew ( decap_iq_packer_t *p )
{
  if (p->fill)
    p->cc--;
  p->fill = 0;
  p->in_block = 0;
  if (p->part)
    p->sample++;
  p->part = 0;
}

void
decap_iq_packer_window ( decap_iq_packer_t *p, const decap_iq_t *iq )
{
  iq_packer_anew(p);
  p->iq = *iq;
}

void
decap_iq_packer_skip ( decap_iq_packer_t *p, uint64_t samples )
{
  if (samples == 0)
    return;
  iq_packer_anew(p);
  p->sample += samples;
}

/* a packet begins: its header, and in the first one of a block what the
 * samples are of, from which sample on */
static void
iq_packer_begin ( decap_iq_packer_t *p )
{
  uint8_t *h = p->pkt;
  int i;

  h[0] = 0x47;
  h[1] = (uint8_t)((p->in_block == 0 ? 0x40 : 0) | (DECAP_IQ_PID >> 8));
  h[2] = (uint8_t)(DECAP_IQ_PID & 0xff);
  h[3] = (uint8_t)(0x10 | (p->cc++ & 0x0f));
  p->fill = 4;
  if (p->in_block)
    return;
  h[4] = 'I';
  h[5] = 'Q';
  h[6] = (uint8_t)p->iq.format;
  h[7] = 0;
  for (i = 0; i < 4; i++)
    h[8 + i] = (uint8_t)(p->iq.rate >> (24 - 8 * i));
  for (i = 0; i < 8; i++)
    h[12 + i] = (uint8_t)(p->iq.centre_hz >> (56 - 8 * i));
  for (i = 0; i < 8; i++)
    h[20 + i] = (uint8_t)(p->sample >> (56 - 8 * i));
  p->fill = 4 + IQ_HEADER;
}

void
decap_iq_packer_samples ( decap_iq_packer_t *p, const uint8_t *data, size_t len )
{
  const size_t bytes = iq_sample_bytes(p->iq.format);
  size_t n;

  while (len > 0) {
    if (p->fill == 0)
      iq_packer_begin(p);
    n = 188 - p->fill;
    if (n > len)
      n = len;
    memcpy(p->pkt + p->fill, data, n);
    p->fill += n;
    data += n;
    len -= n;
    p->part += n;
    p->sample += p->part / bytes;
    p->part %= bytes;
    if (p->fill < 188)
      break;
    p->out(p->opaque, p->pkt, 188);
    p->fill = 0;
    p->in_block = (p->in_block + 1) % IQ_BLOCK_PACKETS;
  }
}

/* **************************************************************************
 * Packets into IQ units
 * *************************************************************************/

struct decap_iq_source {
  decap_out_cb_t out;
  void          *opaque;
  decap_iq_t     iq;            /* of the samples that are waiting, sample: the
                                 * number of the first of them */
  int            known;         /* a packet said what the samples are of */
  int            cc;            /* of the last packet, -1 none */
  int            gap;           /* samples were lost: the next unit says so */
  uint64_t       next;          /* the number of the sample after those taken */
  uint8_t        buf[IQ_UNIT + 188];
  size_t         fill;
};

decap_iq_source_t *
decap_iq_source_create ( decap_out_cb_t out, void *opaque )
{
  decap_iq_source_t *s = calloc(1, sizeof(*s));

  if (s == NULL)
    return NULL;
  s->out = out;
  s->opaque = opaque;
  s->cc = -1;
  return s;
}

void
decap_iq_source_destroy ( decap_iq_source_t *s )
{
  free(s);
}

void
decap_iq_source_flush ( decap_iq_source_t *s )
{
  decap_unit_t u = { .stream = 0, .flags = 0 };

  if (s->fill == 0)
    return;
  u.data = s->buf;
  u.len = s->fill;
  u.iq = &s->iq;
  if (s->gap) {
    u.flags = DECAP_UNIT_GAP;
    s->gap = 0;
  }
  s->fill = 0;
  s->out(s->opaque, &u);
}

/* samples were lost: what is there goes out, the next unit says so */
static void
iq_source_lost ( decap_iq_source_t *s )
{
  decap_iq_source_flush(s);
  s->gap = 1;
}

/* the packet that begins a block: what its samples are of, and the number
 * of the first; 0: it is none */
static int
iq_source_header ( decap_iq_source_t *s, const uint8_t *h )
{
  decap_iq_t iq = { .format = 0 };
  int i;

  if (h[0] != 'I' || h[1] != 'Q' || h[3] != 0)
    return 0;
  iq.format = h[2];
  for (i = 0; i < 4; i++)
    iq.rate = (iq.rate << 8) | h[4 + i];
  for (i = 0; i < 8; i++)
    iq.centre_hz = (iq.centre_hz << 8) | h[8 + i];
  for (i = 0; i < 8; i++)
    iq.sample = (iq.sample << 8) | h[16 + i];
  if (iq.rate == 0)
    return 0;
  /* another window: the samples of the one before go out first; not the
   * sample that comes next: some were lost in between */
  if (s->known && (iq.format != s->iq.format || iq.rate != s->iq.rate ||
                   iq.centre_hz != s->iq.centre_hz))
    decap_iq_source_flush(s);
  if (s->known && iq.sample != s->next)
    iq_source_lost(s);
  s->iq.format = iq.format;
  s->iq.rate = iq.rate;
  s->iq.centre_hz = iq.centre_hz;
  s->next = iq.sample;
  s->known = 1;
  return 1;
}

void
decap_iq_source_packet ( decap_iq_source_t *s, const uint8_t *pkt )
{
  const int start = pkt[1] & 0x40;
  const int cc = pkt[3] & 0x0f;
  size_t off = 4;

  if (pkt[0] != 0x47 || (((pkt[1] & 0x1f) << 8) | pkt[2]) != DECAP_IQ_PID || (pkt[3] & 0x30) != 0x10)
    return;
  /* packets lost: what is there goes out, and nothing more until a packet
   * says again what the samples are of, and from which on */
  if (s->cc >= 0 && cc != ((s->cc + 1) & 0x0f)) {
    iq_source_lost(s);
    s->known = 0;
  }
  s->cc = cc;
  if (start) {
    if (!iq_source_header(s, pkt + 4)) {
      /* (the samples of its block are dropped) */
      if (s->known)
        iq_source_lost(s);
      s->known = 0;
      return;
    }
    off += IQ_HEADER;
  }
  if (!s->known)
    return;
  if (s->fill == 0)
    s->iq.sample = s->next;
  memcpy(s->buf + s->fill, pkt + off, 188 - off);
  s->fill += 188 - off;
  s->next += (188 - off) / iq_sample_bytes(s->iq.format);
  if (s->fill >= IQ_UNIT)
    decap_iq_source_flush(s);
}
