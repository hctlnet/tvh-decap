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

/* how many bytes the parameter sets of a track may have. They usually have a
 * few hundred, and go out before every picture that decoding can start at */
#define MP4_PS_MAX 16384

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

/* adds a parameter set to those of the track, behind a start code; 0 when
 * that is more than a track may have */
static int
mp4_ps_add ( mp4_track_t *t, const uint8_t *nal, size_t n )
{
  uint8_t *b;

  if (n == 0)
    return 1;
  if (t->ps_len + 4 + n > MP4_PS_MAX || (b = realloc(t->ps, t->ps_len + 4 + n)) == NULL)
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
      if (l > n - o || !mp4_ps_add(t, d + o, l))
        return;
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
      if (l > n - o || !mp4_ps_add(t, d + o, l))
        return;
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

/* a sample entry: what its type says of the samples */
static void
mp4_entry ( mp4_track_t *t, uint32_t type, const uint8_t *e, size_t el )
{
  const uint8_t *b;
  size_t bl;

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

/* the sample entries of a track (stsd): the first one that is known is
 * taken. A track may have several of them, for example one for its clear and
 * one for its encrypted samples, and a fragment says which one it uses */
static void
mp4_stsd ( mp4_track_t *t, const uint8_t *d, size_t n )
{
  const uint8_t *p;
  const uint8_t *e;
  size_t left;
  size_t l;
  size_t el;
  uint32_t type;
  uint32_t count = 0;

  if (n < 8 || rd32(d + 4) == 0)
    return;
  p = d + 8;
  left = n - 8;
  while ((l = mp4_box(p, left, &type, &e, &el)) != 0) {
    p += l;
    left -= l;
    count++;
    if (t->codec != 0)
      continue;
    mp4_entry(t, type, e, el);
    if (t->codec != 0) {
      t->entry = count;
    } else {
      free(t->ps);
      t->ps = NULL;
      t->ps_len = 0;
    }
  }
  if (count == 1)
    t->entry = 0;
}

/* the edit list of a track (elst), as far as the files of a stream use one.
 * It says how much of the media is left out at the start: the delay that
 * reordered pictures add to the composition times, or what an audio encoder
 * puts before the first sound. An empty edit (in the timescale of the movie)
 * says how much later than the presentation the track begins */
static void
mp4_elst ( mp4_track_t *t, const uint8_t *d, size_t n, uint32_t movie )
{
  const int v1 = n > 0 && d[0] == 1;
  const size_t each = v1 ? 20 : 12;
  uint64_t shift = 0;
  uint64_t duration;
  int64_t at;
  uint32_t count;
  size_t o = 8;

  if (n < 8)
    return;
  for (count = rd32(d + 4); count > 0 && o + each <= n; count--, o += each) {
    duration = v1 ? rd64(d + o) : rd32(d + o);
    at = v1 ? (int64_t)rd64(d + o + 8) : (int64_t)(int32_t)rd32(d + o + 4);
    if (at != -1) {
      if (at > 0)
        shift += (uint64_t)at;
      break;
    }
    if (movie != 0)
      shift -= duration / movie * t->timescale + duration % movie * t->timescale / movie;
  }
  t->shift = (int64_t)shift;
}

/* a track of the file (trak). Returns whether it is video or audio
 * (MP4_VIDEO, MP4_AUDIO; 0 something else). If it is one that is known, its
 * codec is set */
static int
mp4_trak ( mp4_track_t *t, const uint8_t *trak, size_t tl, uint32_t movie )
{
  const uint8_t *mdia;
  const uint8_t *b;
  const uint8_t *c;
  size_t ml;
  size_t bl;
  size_t cl;
  uint32_t handler = 0;

  memset(t, 0, sizeof(*t));
  if (mp4_find(trak, tl, FOURCC('t', 'k', 'h', 'd'), &b, &bl) && bl >= 24)
    t->id = rd32(b + (b[0] == 1 ? 20 : 12));
  if (!mp4_find(trak, tl, FOURCC('m', 'd', 'i', 'a'), &mdia, &ml))
    return 0;
  if (mp4_find(mdia, ml, FOURCC('m', 'd', 'h', 'd'), &b, &bl) && bl >= 24)
    t->timescale = rd32(b + (b[0] == 1 ? 20 : 12));
  if (mp4_find(mdia, ml, FOURCC('h', 'd', 'l', 'r'), &b, &bl) && bl >= 12)
    handler = rd32(b + 8);
  if (t->timescale != 0 && mp4_find(mdia, ml, FOURCC('m', 'i', 'n', 'f'), &b, &bl) &&
      mp4_find(b, bl, FOURCC('s', 't', 'b', 'l'), &c, &cl) &&
      mp4_find(c, cl, FOURCC('s', 't', 's', 'd'), &b, &bl))
    mp4_stsd(t, b, bl);
  if (mp4_find(trak, tl, FOURCC('e', 'd', 't', 's'), &b, &bl) &&
      mp4_find(b, bl, FOURCC('e', 'l', 's', 't'), &c, &cl))
    mp4_elst(t, c, cl, movie);
  if (t->codec != 0)
    return t->codec == MP4_AAC ? MP4_AUDIO : MP4_VIDEO;
  return handler == FOURCC('v', 'i', 'd', 'e') ? MP4_VIDEO :
         handler == FOURCC('s', 'o', 'u', 'n') ? MP4_AUDIO : 0;
}

/* the defaults for the fragments of a track (trex) */
static void
mp4_trex ( mp4_track_t *t, const uint8_t *moov, size_t ml )
{
  const uint8_t *mvex;
  const uint8_t *p;
  const uint8_t *b;
  size_t vl;
  size_t bl;
  size_t l;
  uint32_t type;

  if (!mp4_find(moov, ml, FOURCC('m', 'v', 'e', 'x'), &mvex, &vl))
    return;
  p = mvex;
  while ((l = mp4_box(p, vl - (size_t)(p - mvex), &type, &b, &bl)) != 0) {
    p += l;
    if (type != FOURCC('t', 'r', 'e', 'x') || bl < 24 || !(t->alone || rd32(b + 4) == t->id))
      continue;
    t->def_entry = rd32(b + 8);
    t->def_duration = rd32(b + 12);
    t->def_size = rd32(b + 16);
    t->def_flags = rd32(b + 20);
    return;
  }
}

int
mp4_init ( const uint8_t *d, size_t n, mp4_track_t t[2] )
{
  mp4_track_t one;
  const uint8_t *moov;
  const uint8_t *p;
  const uint8_t *b;
  size_t ml;
  size_t bl;
  size_t l;
  uint32_t type;
  uint32_t movie = 0;
  int tracks = 0;
  int has = 0;
  int unknown = 0;
  int kind;
  int i;

  memset(t, 0, 2 * sizeof(*t));
  if (!mp4_find(d, n, FOURCC('m', 'o', 'o', 'v'), &moov, &ml))
    return 0;
  if (mp4_find(moov, ml, FOURCC('m', 'v', 'h', 'd'), &b, &bl) && bl >= 24)
    movie = rd32(b + (b[0] == 1 ? 20 : 12));
  p = moov;
  while ((l = mp4_box(p, ml - (size_t)(p - moov), &type, &b, &bl)) != 0) {
    p += l;
    if (type != FOURCC('t', 'r', 'a', 'k'))
      continue;
    tracks++;
    kind = mp4_trak(&one, b, bl, movie);
    if (one.codec != 0 && !(has & kind)) {
      t[kind == MP4_AUDIO] = one;
      has |= kind;
      continue;
    }
    if (one.codec == 0)
      unknown |= kind;
    mp4_track_clear(&one);
  }
  for (i = 0; i < 2; i++)
    if (t[i].codec != 0) {
      t[i].alone = tracks == 1;
      mp4_trex(&t[i], moov, ml);
    }
  if ((unknown & MP4_VIDEO) && !(has & MP4_VIDEO))
    has |= MP4_VIDEO_UNKNOWN;
  if ((unknown & MP4_AUDIO) && !(has & MP4_AUDIO))
    has |= MP4_AUDIO_UNKNOWN;
  return has;
}

void
mp4_track_clear ( mp4_track_t *t )
{
  free(t->ps);
  memset(t, 0, sizeof(*t));
}

/* the samples of a segment while they are read */
typedef struct mp4_read {
  const uint8_t     *seg;       /* the segment, n bytes */
  size_t             n;
  uint64_t           room;      /* the bytes of it samples may still take */
  const mp4_track_t *t;
  mp4_sample_cb_t    cb;
  void              *opaque;
  int                count;     /* samples passed on so far */
  int                end;       /* nothing more is read of this segment */
} mp4_read_t;

/* a run of samples (trun) */
typedef struct mp4_run {
  uint32_t       flags;
  int            v1;            /* its composition offsets have a sign */
  uint32_t       samples;       /* no more than it has entries for */
  int32_t        offset;        /* where its data start, from the base (flag 0x000001) */
  uint32_t       first;         /* the flags of its first sample (flag 0x000004) */
  const uint8_t *p;             /* its entries for the samples ... */
  size_t         each;          /* ... and the bytes of each entry */
} mp4_run_t;

#define MP4_NOWHERE UINT64_MAX  /* the start of data whose place is not known */

static int
mp4_run ( const uint8_t *b, size_t n, mp4_run_t *r )
{
  size_t o = 8;
  uint32_t f;

  if (n < 8)
    return 0;
  memset(r, 0, sizeof(*r));
  r->flags = f = rd32(b) & 0xffffff;
  r->v1 = b[0] == 1;
  r->samples = rd32(b + 4);
  if (f & 0x000001) { if (o + 4 > n) return 0; r->offset = (int32_t)rd32(b + o); o += 4; }
  if (f & 0x000004) { if (o + 4 > n) return 0; r->first = rd32(b + o); o += 4; }
  r->p = b + o;
  /* (four bytes each for the duration, the size, the flags and the
   * composition offset, as far as it has them) */
  for (f = (f >> 8) & 0x0f; f != 0; f &= f - 1)
    r->each += 4;
  if (r->each != 0 && r->samples > (n - o) / r->each)
    r->samples = (uint32_t)((n - o) / r->each);
  return 1;
}

/* the bytes of all samples of a run (size: of each, if the run does not say) */
static uint64_t
mp4_run_size ( const mp4_run_t *r, uint32_t size )
{
  const size_t at = r->flags & 0x000100 ? 4 : 0;        /* behind the duration */
  uint64_t sum = 0;
  uint32_t i;

  if (!(r->flags & 0x000200))
    return (uint64_t)r->samples * size;
  for (i = 0; i < r->samples; i++)
    sum += rd32(r->p + i * r->each + at);
  return sum;
}

/* what a fragment says for all of its runs */
typedef struct mp4_frag {
  uint64_t base;                /* where the offsets of its runs count from */
  uint32_t duration;
  uint32_t size;
  int      sized;               /* whether size is known */
  uint32_t flags;
} mp4_frag_t;

/* the head of a fragment (tfhd); moof: where the box around it starts, end:
 * where the data of the fragment before it ended. Returns 1 when it
 * belongs to the track that is read, 0 when it belongs to another one, -1
 * when it is broken */
static int
mp4_tfhd ( const mp4_read_t *rd, const uint8_t *traf, size_t tl, uint64_t moof, uint64_t end, mp4_frag_t *f )
{
  const mp4_track_t *t = rd->t;
  const uint8_t *b;
  size_t bl;
  size_t o = 8;
  uint32_t flags;
  uint32_t entry = t->def_entry;
  int mine = t->alone;

  f->base = end;
  f->duration = t->def_duration;
  f->size = t->def_size;
  f->flags = t->def_flags;
  if (mp4_find(traf, tl, FOURCC('t', 'f', 'h', 'd'), &b, &bl) && bl >= 8) {
    flags = rd32(b) & 0xffffff;
    mine = mine || rd32(b + 4) == t->id;
    if (!mine)
      f->size = 0;              /* (the default of another track is not kept) */
    f->sized = mine;
    if (flags & 0x020000)
      f->base = moof;
    if (flags & 0x000001) { if (o + 8 > bl) return -1; f->base = rd64(b + o); o += 8; }
    if (flags & 0x000002) { if (o + 4 > bl) return -1; entry = rd32(b + o); o += 4; }
    if (flags & 0x000008) { if (o + 4 > bl) return -1; f->duration = rd32(b + o); o += 4; }
    if (flags & 0x000010) { if (o + 4 > bl) return -1; f->size = rd32(b + o); f->sized = 1; o += 4; }
    if (flags & 0x000020) { if (o + 4 > bl) return -1; f->flags = rd32(b + o); }
  } else {
    f->sized = mine;
  }
  /* (a fragment of another sample entry than the one that was read has other
   * parameters or is encrypted, so it is of no use here) */
  return mine && (t->entry == 0 || entry == 0 || entry == t->entry);
}

/* the samples of a run of the track, which start at *next in the segment and
 * are decoded from *dts on. Both are moved on to what follows the run.
 * Returns 0 when nothing more of the fragment can be read */
static int
mp4_samples ( mp4_read_t *rd, const mp4_run_t *r, const mp4_frag_t *f, uint64_t *next, uint64_t *dts )
{
  mp4_sample_t s;
  const uint8_t *p;
  uint32_t duration;
  uint32_t flags;
  uint32_t i;

  /* (samples without a size, neither their own nor a default one, hold
   * nothing of the segment, and there may be any number of them) */
  if (!(r->flags & 0x000200) && f->size == 0)
    return 1;
  for (i = 0; i < r->samples; i++) {
    p = r->p + i * r->each;
    duration = f->duration;
    flags = i == 0 && (r->flags & 0x000004) ? r->first : f->flags;
    s.size = f->size;
    s.cto = 0;
    if (r->flags & 0x000100) { duration = rd32(p); p += 4; }
    if (r->flags & 0x000200) { s.size = rd32(p); p += 4; }
    if (r->flags & 0x000400) { flags = rd32(p); p += 4; }
    if (r->flags & 0x000800)
      s.cto = r->v1 ? (int64_t)(int32_t)rd32(p) : (int64_t)rd32(p);
    if (*next > rd->n || s.size > rd->n - *next)
      return 0;                 /* beyond the segment */
    if (s.size > rd->room) {
      rd->end = 1;              /* (its bytes were in another sample before) */
      return 0;
    }
    rd->room -= s.size;
    s.dts = *dts;
    s.data = rd->seg + *next;
    /* (sample_is_non_sync_sample, and what it depends on) */
    s.sync = !(flags & 0x00010000) && ((flags >> 24) & 3) != 1;
    *next += s.size;
    *dts += duration;
    if (s.size == 0)
      continue;
    rd->count++;
    if (rd->cb(rd->opaque, &s)) {
      rd->end = 1;
      return 0;
    }
  }
  return 1;
}

/* a fragment (moof; its box starts at the offset at of the segment): the runs
 * of the track that is read. If a track does not say where its data are, they
 * follow those of the track before it */
static void
mp4_moof ( mp4_read_t *rd, uint64_t at, const uint8_t *moof, size_t ml )
{
  const uint8_t *q = moof;
  const uint8_t *p;
  const uint8_t *traf;
  const uint8_t *b;
  size_t tl;
  size_t bl;
  size_t l;
  uint32_t type;
  uint64_t end = at;
  uint64_t dts;
  mp4_frag_t f;
  mp4_run_t r;
  int mine;

  while (!rd->end && (l = mp4_box(q, ml - (size_t)(q - moof), &type, &traf, &tl)) != 0) {
    q += l;
    if (type != FOURCC('t', 'r', 'a', 'f'))
      continue;
    if ((mine = mp4_tfhd(rd, traf, tl, at, end, &f)) < 0)
      return;
    dts = 0;
    if (mine && mp4_find(traf, tl, FOURCC('t', 'f', 'd', 't'), &b, &bl) && bl >= 8)
      dts = b[0] == 1 && bl >= 12 ? rd64(b + 4) : rd32(b + 4);
    /* every run of the fragment: one without a data offset begins where the
     * one before it ended, the first at the base */
    end = f.base;
    p = traf;
    while (!rd->end && (l = mp4_box(p, tl - (size_t)(p - traf), &type, &b, &bl)) != 0) {
      p += l;
      if (type != FOURCC('t', 'r', 'u', 'n'))
        continue;
      if (!mp4_run(b, bl, &r))
        return;
      if (r.flags & 0x000001)
        end = f.base == MP4_NOWHERE ? MP4_NOWHERE : f.base + (uint64_t)(int64_t)r.offset;
      if (end == MP4_NOWHERE)
        continue;
      if (!mine)
        end = f.sized || (r.flags & 0x000200) ? end + mp4_run_size(&r, f.size) : MP4_NOWHERE;
      else if (!mp4_samples(rd, &r, &f, &end, &dts))
        return;
    }
  }
}

int
mp4_fragments ( const uint8_t *d, size_t n, const mp4_track_t *t, mp4_sample_cb_t cb, void *opaque )
{
  mp4_read_t rd = { d, n, n, t, cb, opaque, 0, 0 };
  const uint8_t *p = d;
  const uint8_t *b;
  size_t bl;
  size_t l;
  uint32_t type;

  while (!rd.end && (l = mp4_box(p, n - (size_t)(p - d), &type, &b, &bl)) != 0) {
    if (type == FOURCC('m', 'o', 'o', 'f'))
      mp4_moof(&rd, (uint64_t)(p - d), b, bl);
    p += l;
  }
  return rd.count;
}

static int
mp4_first ( void *opaque, const mp4_sample_t *s )
{
  *(uint64_t *)opaque = s->dts;
  return 1;
}

int
mp4_start ( const uint8_t *d, size_t n, const mp4_track_t *t, int64_t *at )
{
  uint64_t dts = 0;

  if (t->timescale == 0 || mp4_fragments(d, n, t, mp4_first, &dts) == 0)
    return 0;
  *at = (int64_t)(dts - (uint64_t)t->shift);
  return 1;
}
