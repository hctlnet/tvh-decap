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

#include "mp4.h"

#include <stdlib.h>
#include <string.h>

#define FOURCC(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

static uint32_t rd32 ( const uint8_t *p ) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static uint32_t rd16 ( const uint8_t *p ) { return ((uint32_t)p[0] << 8) | p[1]; }
static uint64_t rd64 ( const uint8_t *p ) { return ((uint64_t)rd32(p) << 32) | rd32(p + 4); }

/* the next box in d[0..n): its type, where what is in it starts and how
 * long that is; returns the bytes of the whole box, 0 when there is none
 * that fits */
static size_t
mp4_box ( const uint8_t *d, size_t n, uint32_t *type, const uint8_t **body, size_t *blen )
{
  uint64_t size;
  size_t head = 8;

  if (n < 8)
    return 0;
  size = rd32(d);
  *type = rd32(d + 4);
  if (size == 1) {
    if (n < 16)
      return 0;
    size = rd64(d + 8);
    head = 16;
  } else if (size == 0) {
    size = n;                   /* to the end */
  }
  if (size < head || size > n)
    return 0;
  *body = d + head;
  *blen = (size_t)size - head;
  return (size_t)size;
}

/* the first box of a type among those in d[0..n) */
static int
mp4_find ( const uint8_t *d, size_t n, uint32_t want, const uint8_t **body, size_t *blen )
{
  uint32_t type;
  size_t l;

  while ((l = mp4_box(d, n, &type, body, blen)) != 0) {
    if (type == want)
      return 1;
    d += l;
    n -= l;
  }
  return 0;
}

/* parameter sets behind start codes are added to those of the track */
static int
mp4_ps_add ( mp4_track_t *t, const uint8_t *nal, size_t n )
{
  uint8_t *b = realloc(t->ps, t->ps_len + 4 + n);

  if (b == NULL)
    return 0;
  t->ps = b;
  memcpy(b + t->ps_len, "\0\0\0\1", 4);
  memcpy(b + t->ps_len + 4, nal, n);
  t->ps_len += 4 + n;
  return 1;
}

/* avcC: the length of the NAL lengths, SPS and PPS */
static void
mp4_avcc ( mp4_track_t *t, const uint8_t *d, size_t n )
{
  size_t o = 5;
  size_t l;
  int count;
  int pass;

  if (n < 7)
    return;
  t->nal_len = (d[4] & 3) + 1;
  for (pass = 0; pass < 2; pass++) {
    if (o >= n)
      return;
    count = pass == 0 ? d[o] & 0x1f : d[o];
    o++;
    while (count-- > 0) {
      if (o + 2 > n)
        return;
      l = rd16(d + o);
      o += 2;
      if (l > n - o)
        return;
      mp4_ps_add(t, d + o, l);
      o += l;
    }
  }
  t->codec = MP4_H264;
}

/* hvcC: the same, VPS, SPS and PPS in arrays */
static void
mp4_hvcc ( mp4_track_t *t, const uint8_t *d, size_t n )
{
  size_t o = 22;
  size_t l;
  int arrays;
  int count;

  if (n < 23)
    return;
  t->nal_len = (d[21] & 3) + 1;
  arrays = d[o++];
  while (arrays-- > 0) {
    if (o + 3 > n)
      return;
    count = (int)rd16(d + o + 1);
    o += 3;
    while (count-- > 0) {
      if (o + 2 > n)
        return;
      l = rd16(d + o);
      o += 2;
      if (l > n - o)
        return;
      mp4_ps_add(t, d + o, l);
      o += l;
    }
  }
  t->codec = MP4_HEVC;
}

/* the length of a descriptor of MPEG-4 systems: up to four bytes of seven
 * bits */
static size_t
mp4_desc_len ( const uint8_t *d, size_t n, size_t *o )
{
  size_t l = 0;
  int i;

  for (i = 0; i < 4 && *o < n; i++) {
    const uint8_t b = d[(*o)++];
    l = (l << 7) | (b & 0x7f);
    if (!(b & 0x80))
      break;
  }
  return l;
}

/* esds: the AudioSpecificConfig in its DecoderSpecificInfo */
static void
mp4_esds ( mp4_track_t *t, const uint8_t *d, size_t n )
{
  size_t o = 4;                 /* version and flags */
  size_t l;
  uint32_t bits;
  int flags;

  if (o >= n || d[o++] != 0x03)
    return;
  mp4_desc_len(d, n, &o);
  if (o + 3 > n)
    return;
  flags = d[o + 2];
  o += 3;
  if (flags & 0x80) o += 2;
  if (flags & 0x40) { if (o >= n) return; o += 1 + d[o]; }
  if (flags & 0x20) o += 2;
  if (o >= n || d[o++] != 0x04)
    return;
  mp4_desc_len(d, n, &o);
  /* (the object type of the stream: 0x40 is MPEG-4 audio) */
  if (o + 13 > n || d[o] != 0x40)
    return;
  o += 13;
  if (o >= n || d[o++] != 0x05)
    return;
  l = mp4_desc_len(d, n, &o);
  if (l < 2 || l > n - o)
    return;
  bits = ((uint32_t)d[o] << 24) | ((uint32_t)d[o + 1] << 16) |
         (l > 2 ? (uint32_t)d[o + 2] << 8 : 0) | (l > 3 ? d[o + 3] : 0);
  t->aot = (int)(bits >> 27);
  t->sfi = (int)((bits >> 23) & 0x0f);
  t->channels = (int)((bits >> 19) & 0x0f);
  /* (SBR or PS signalled first: the stream below is AAC-LC at the rate
   * told first, which is what an ADTS header says) */
  if (t->aot == 5 || t->aot == 29)
    t->aot = 2;
  if (t->aot < 1 || t->aot > 4 || t->sfi > 12 || t->channels == 0 || t->channels > 7)
    return;
  t->codec = MP4_AAC;
}

static void
mp4_stsd ( mp4_track_t *t, const uint8_t *d, size_t n )
{
  uint32_t type;
  const uint8_t *e;
  const uint8_t *b;
  size_t el;
  size_t bl;

  if (n < 8 || rd32(d + 4) == 0 || !mp4_box(d + 8, n - 8, &type, &e, &el))
    return;
  if (type == FOURCC('a', 'v', 'c', '1') || type == FOURCC('a', 'v', 'c', '3') ||
      type == FOURCC('h', 'v', 'c', '1') || type == FOURCC('h', 'e', 'v', '1')) {
    if (el < 78)
      return;
    t->width = (int)rd16(e + 24);
    t->height = (int)rd16(e + 26);
    if (mp4_find(e + 78, el - 78, FOURCC('a', 'v', 'c', 'C'), &b, &bl))
      mp4_avcc(t, b, bl);
    else if (mp4_find(e + 78, el - 78, FOURCC('h', 'v', 'c', 'C'), &b, &bl))
      mp4_hvcc(t, b, bl);
  } else if (type == FOURCC('m', 'p', '4', 'a')) {
    if (el >= 28 && mp4_find(e + 28, el - 28, FOURCC('e', 's', 'd', 's'), &b, &bl))
      mp4_esds(t, b, bl);
  }
}

int
mp4_init ( const uint8_t *d, size_t n, mp4_track_t *t )
{
  const uint8_t *moov;
  const uint8_t *trak;
  const uint8_t *b;
  const uint8_t *c;
  size_t ml;
  size_t tl;
  size_t bl;
  size_t cl;

  memset(t, 0, sizeof(*t));
  if (!mp4_find(d, n, FOURCC('m', 'o', 'o', 'v'), &moov, &ml) ||
      !mp4_find(moov, ml, FOURCC('t', 'r', 'a', 'k'), &trak, &tl))
    return 0;
  if (mp4_find(trak, tl, FOURCC('t', 'k', 'h', 'd'), &b, &bl) && bl >= 24)
    t->id = rd32(b + (b[0] == 1 ? 20 : 12));
  if (!mp4_find(trak, tl, FOURCC('m', 'd', 'i', 'a'), &b, &bl))
    return 0;
  if (mp4_find(b, bl, FOURCC('m', 'd', 'h', 'd'), &c, &cl) && cl >= 24)
    t->timescale = rd32(c + (c[0] == 1 ? 20 : 12));
  if (!mp4_find(b, bl, FOURCC('m', 'i', 'n', 'f'), &c, &cl) ||
      !mp4_find(c, cl, FOURCC('s', 't', 'b', 'l'), &b, &bl) ||
      !mp4_find(b, bl, FOURCC('s', 't', 's', 'd'), &c, &cl))
    return 0;
  mp4_stsd(t, c, cl);
  /* what its fragments take when they do not say */
  if (mp4_find(moov, ml, FOURCC('m', 'v', 'e', 'x'), &b, &bl) &&
      mp4_find(b, bl, FOURCC('t', 'r', 'e', 'x'), &c, &cl) && cl >= 24) {
    t->def_duration = rd32(c + 12);
    t->def_size = rd32(c + 16);
    t->def_flags = rd32(c + 20);
  }
  if (t->codec == 0 || t->timescale == 0) {
    mp4_track_clear(t);
    return 0;
  }
  return 1;
}

void
mp4_track_clear ( mp4_track_t *t )
{
  free(t->ps);
  memset(t, 0, sizeof(*t));
}

/* the samples of one fragment: moof at d (its whole box, mlen bytes), the
 * data they point into is the segment seg[0..n) */
static int
mp4_moof ( const uint8_t *seg, size_t n, const uint8_t *moof_box, const uint8_t *moof, size_t ml,
           const mp4_track_t *t, mp4_sample_cb_t cb, void *opaque )
{
  const uint8_t *traf;
  const uint8_t *b;
  const uint8_t *p;
  size_t tl;
  size_t bl;
  size_t l;
  uint32_t type;
  uint32_t flags;
  uint32_t def_dur = t->def_duration;
  uint32_t def_size = t->def_size;
  uint32_t def_flags = t->def_flags;
  uint64_t base = (uint64_t)(moof_box - seg);   /* default-base-is-moof, or none told */
  uint64_t dts = 0;
  uint64_t off;
  uint64_t next;
  size_t o;
  int count = 0;

  if (!mp4_find(moof, ml, FOURCC('t', 'r', 'a', 'f'), &traf, &tl))
    return 0;
  if (mp4_find(traf, tl, FOURCC('t', 'f', 'h', 'd'), &b, &bl) && bl >= 8) {
    flags = rd32(b) & 0xffffff;
    o = 8;
    if (flags & 0x000001) { if (o + 8 > bl) return 0; base = rd64(b + o); o += 8; }
    if (flags & 0x000002) o += 4;
    if (flags & 0x000008) { if (o + 4 > bl) return 0; def_dur = rd32(b + o); o += 4; }
    if (flags & 0x000010) { if (o + 4 > bl) return 0; def_size = rd32(b + o); o += 4; }
    if (flags & 0x000020) { if (o + 4 > bl) return 0; def_flags = rd32(b + o); }
  }
  if (mp4_find(traf, tl, FOURCC('t', 'f', 'd', 't'), &b, &bl) && bl >= 8)
    dts = b[0] == 1 && bl >= 12 ? rd64(b + 4) : rd32(b + 4);
  /* every run of the fragment: one without a data offset begins where the
   * one before it ended, the first at the base */
  next = base;
  p = traf;
  while ((l = mp4_box(p, tl - (size_t)(p - traf), &type, &b, &bl)) != 0) {
    p += l;
    if (type != FOURCC('t', 'r', 'u', 'n') || bl < 8)
      continue;
    {
      const uint32_t tf = rd32(b) & 0xffffff;
      const int v1 = b[0] == 1;
      uint32_t samples = rd32(b + 4);
      uint32_t first_flags = def_flags;
      int have_first = 0;
      uint32_t i;

      /* (samples without a size, neither their own nor one by default:
       * nothing of the segment is in them, and their count may be any) */
      if (!(tf & 0x000200) && def_size == 0)
        continue;
      o = 8;
      off = next;
      if (tf & 0x000001) { if (o + 4 > bl) return count; off = base + (uint64_t)(int64_t)(int32_t)rd32(b + o); o += 4; }
      if (tf & 0x000004) { if (o + 4 > bl) return count; first_flags = rd32(b + o); have_first = 1; o += 4; }
      for (i = 0; i < samples; i++) {
        mp4_sample_t s;
        uint32_t dur = def_dur;
        uint32_t size = def_size;
        uint32_t sf = i == 0 && have_first ? first_flags : def_flags;
        int64_t cto = 0;

        if (tf & 0x000100) { if (o + 4 > bl) return count; dur = rd32(b + o); o += 4; }
        if (tf & 0x000200) { if (o + 4 > bl) return count; size = rd32(b + o); o += 4; }
        if (tf & 0x000400) { if (o + 4 > bl) return count; sf = rd32(b + o); o += 4; }
        if (tf & 0x000800) {
          if (o + 4 > bl) return count;
          cto = v1 ? (int64_t)(int32_t)rd32(b + o) : (int64_t)rd32(b + o);
          o += 4;
        }
        if (off > n || size > n - off)
          return count;         /* beyond the segment */
        s.dts = dts;
        s.cto = cto;
        s.data = seg + off;
        s.size = size;
        /* (sample_is_non_sync_sample, and what it depends on) */
        s.sync = !(sf & 0x00010000) && ((sf >> 24) & 3) != 1;
        cb(opaque, &s);
        count++;
        off += size;
        dts += dur;
      }
      next = off;
    }
  }
  return count;
}

int
mp4_fragments ( const uint8_t *d, size_t n, const mp4_track_t *t, mp4_sample_cb_t cb, void *opaque )
{
  const uint8_t *p = d;
  const uint8_t *b;
  size_t bl;
  size_t l;
  uint32_t type;
  int count = 0;

  while ((l = mp4_box(p, n - (size_t)(p - d), &type, &b, &bl)) != 0) {
    if (type == FOURCC('m', 'o', 'o', 'f'))
      count += mp4_moof(d, n, p, b, bl, t, cb, opaque);
    p += l;
  }
  return count;
}
