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

#include "flute.h"
#include "crc32.h"
#include "nipxml.h"

#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#define FLUTE_SESSIONS    64
#define FLUTE_OBJECTS     256             /* files of a session collected at once */
#define FLUTE_FDTS        4               /* instances of a table collected at once */
#define FLUTE_READ        32              /* instances remembered as read */
#define FLUTE_FDT_BYTES   (4u << 20)      /* an instance at most */
#define FLUTE_FILE_BYTES  (64u << 20)     /* a file at most, also unpacked */
#define FLUTE_TEXT        1024            /* a location, a type */

#define EXT_FTI   64
#define EXT_FDT   192
#define EXT_CENC  193

/* a file, or an instance of the table, while its symbols come */
typedef struct flute_obj {
  struct flute_obj *next;
  uint32_t  toi;          /* a file: its TOI; an instance: its number */
  char     *location;
  char     *type;
  char     *md5;
  void     *tag;
  int       gzip;
  int       pieces;       /* handed on symbol by symbol: nothing of it is held */
  uint64_t  length;
  uint32_t  esl;          /* bytes a symbol; 0: not told yet (its packets tell) */
  uint32_t  sbl;          /* symbols a source block at most */
  int       fixed;        /* its length is that of the table (else that of its packets) */
  uint64_t  max;          /* else what it may be at most (want(), 0: any) */
  /* how it is cut into source blocks (RFC 5052, 9.1): the first of them
   * have one symbol more than the others */
  uint32_t  nblk;
  uint32_t  blk_large;    /* symbols of a larger block */
  uint32_t  blk_small;
  uint32_t  nlarge;       /* how many blocks are the larger ones */
  uint32_t  nsym;
  uint32_t  have;
  uint8_t  *data;
  uint8_t  *got;          /* a bit a symbol */
  uint64_t  stamp;        /* when it was begun: the oldest goes first */
} flute_obj_t;

typedef struct flute_session {
  int          used;
  uint32_t     group;
  uint16_t     port;
  uint32_t     tsi;
  uint64_t     stamp;     /* its last packet */
  flute_obj_t *files;
  int          nfiles;
  flute_obj_t *fdts;
  int          nfdts;
  /* the instances read: their numbers and a sum of what they were */
  uint32_t     read[FLUTE_READ];
  uint32_t     read_sum[FLUTE_READ];
  int          nread;
  int          readpos;
} flute_session_t;

struct flute {
  flute_ops_t     ops;
  void           *opaque;
  size_t          max_bytes;
  size_t          bytes;
  uint64_t        clock;  /* counts packets and beginnings: an order, no time */
  flute_stats_t   st;
  flute_session_t s[FLUTE_SESSIONS];
};

static void
flute_obj_free ( flute_t *fl, flute_obj_t *o )
{
  if (o->data)
    fl->bytes -= o->length;
  free(o->data);
  free(o->got);
  free(o->location);
  free(o->type);
  free(o->md5);
  free(o);
}

/* out of its list, not freed */
static void
flute_obj_unlink ( flute_obj_t **list, int *n, flute_obj_t *o )
{
  flute_obj_t **pp;

  for (pp = list; *pp; pp = &(*pp)->next)
    if (*pp == o) {
      *pp = o->next;
      (*n)--;
      break;
    }
}

/* out of its list, and freed */
static void
flute_obj_drop ( flute_t *fl, flute_obj_t **list, int *n, flute_obj_t *o )
{
  flute_obj_unlink(list, n, o);
  flute_obj_free(fl, o);
}

static void
flute_session_clear ( flute_t *fl, flute_session_t *s )
{
  flute_obj_t *o;

  while ((o = s->files) != NULL) {
    s->files = o->next;
    flute_obj_free(fl, o);
  }
  while ((o = s->fdts) != NULL) {
    s->fdts = o->next;
    flute_obj_free(fl, o);
  }
  memset(s, 0, sizeof(*s));
}

/* room for n more bytes: the files begun longest ago are given up for it -
 * those that hold bytes (one that does not yet, as the one that is being
 * shaped for these bytes, frees nothing) */
static int
flute_room ( flute_t *fl, size_t n )
{
  flute_session_t *s;
  flute_session_t *os;
  flute_obj_t *o;
  flute_obj_t *oldest;
  int i;

  if (n > fl->max_bytes)
    return 0;
  while (fl->bytes + n > fl->max_bytes) {
    oldest = NULL;
    os = NULL;
    for (i = 0; i < FLUTE_SESSIONS; i++) {
      s = &fl->s[i];
      for (o = s->files; s->used && o; o = o->next)
        if (o->data != NULL && (oldest == NULL || o->stamp < oldest->stamp)) {
          oldest = o;
          os = s;
        }
    }
    if (oldest == NULL)
      return 0;
    fl->st.incomplete++;
    flute_obj_drop(fl, &os->files, &os->nfiles, oldest);
  }
  return 1;
}

/* the object has its length and what its symbols are: it is cut into
 * source blocks, and has room for what it holds here (pieces: none - its
 * symbols are handed on). 0: no room, or no memory */
static int
flute_obj_shape ( flute_t *fl, flute_obj_t *o, uint64_t length, uint32_t esl, uint32_t sbl )
{
  if (esl == 0 || length == 0 || length > FLUTE_FILE_BYTES)
    return 0;
  o->length = length;
  o->esl = esl;
  o->sbl = sbl ? sbl : 0xffffffffu;
  o->nsym = (uint32_t)((length + esl - 1) / esl);
  o->nblk = (uint32_t)(((uint64_t)o->nsym + o->sbl - 1) / o->sbl);
  o->blk_large = (o->nsym + o->nblk - 1) / o->nblk;
  o->blk_small = o->nsym / o->nblk;
  o->nlarge = o->nsym % o->nblk;
  if (o->pieces)
    return 1;
  if (!flute_room(fl, length))
    return 0;
  o->data = malloc(length);
  o->got = calloc((o->nsym + 7) / 8, 1);
  if (o->data == NULL || o->got == NULL) {
    free(o->data);
    free(o->got);
    o->data = o->got = NULL;
    return 0;
  }
  fl->bytes += length;
  return 1;
}

/* a new object. esl 0: what its symbols are is not known yet - its packets
 * tell (EXT_FTI), and it takes its shape then. pieces: a file whose symbols
 * are handed on - no room is taken for it */
static flute_obj_t *
flute_obj_new ( flute_t *fl, uint32_t toi, uint64_t length, uint32_t esl, uint32_t sbl, int pieces )
{
  flute_obj_t *o;

  if ((o = calloc(1, sizeof(*o))) == NULL)
    return NULL;
  o->toi = toi;
  o->pieces = pieces;
  o->length = length;
  o->stamp = ++fl->clock;
  if (esl != 0 && !flute_obj_shape(fl, o, length, esl, sbl)) {
    free(o);
    return NULL;
  }
  return o;
}

/* where a symbol is in its object; 0 when it does not fit */
static int
flute_obj_place ( const flute_obj_t *o, uint32_t sbn, uint32_t esi, size_t n, uint64_t *idx, uint64_t *off )
{
  if (sbn >= o->nblk)
    return 0;
  if (sbn < o->nlarge || o->nlarge == 0) {
    if (esi >= o->blk_large)
      return 0;
    *idx = (uint64_t)sbn * o->blk_large + esi;
  } else {
    if (esi >= o->blk_small)
      return 0;
    *idx = (uint64_t)o->nlarge * o->blk_large + (uint64_t)(sbn - o->nlarge) * o->blk_small + esi;
  }
  if (*idx >= o->nsym)
    return 0;
  *off = *idx * o->esl;
  /* a symbol is whole, but for the last one of the object */
  return !(n > o->esl || *off + n > o->length || (n < o->esl && *off + n != o->length));
}

/* a symbol of an object; 1 when the object is whole with it, -1 when it
 * does not fit */
static int
flute_obj_symbol ( flute_obj_t *o, uint32_t sbn, uint32_t esi, const uint8_t *d, size_t n )
{
  uint64_t idx;
  uint64_t off;

  if (!flute_obj_place(o, sbn, esi, n, &idx, &off))
    return -1;
  if (o->got[idx / 8] & (1 << (idx % 8)))
    return 0;
  memcpy(o->data + off, d, n);
  o->got[idx / 8] |= (uint8_t)(1 << (idx % 8));
  return ++o->have == o->nsym;
}

/* gzip, zlib or deflate undone into a new buffer (*out, to be freed); 0 on
 * an error or when it grows beyond the bound */
static int
flute_inflate ( const uint8_t *in, size_t n, int raw, uint8_t **out, size_t *outlen )
{
  z_stream z;
  size_t cap = n * 4 + 4096;
  uint8_t *buf;
  uint8_t *nb;
  int r;

  memset(&z, 0, sizeof(z));
  if (inflateInit2(&z, raw ? -15 : 15 + 32) != Z_OK)
    return 0;
  if (cap > FLUTE_FILE_BYTES)
    cap = FLUTE_FILE_BYTES;
  if ((buf = malloc(cap)) == NULL) {
    inflateEnd(&z);
    return 0;
  }
  z.next_in = (Bytef *)in;
  z.avail_in = (uInt)n;
  for (;;) {
    z.next_out = buf + z.total_out;
    z.avail_out = (uInt)(cap - z.total_out);
    r = inflate(&z, Z_NO_FLUSH);
    if (r == Z_STREAM_END)
      break;
    if (r != Z_OK || (z.avail_out != 0 && z.avail_in == 0) || cap >= FLUTE_FILE_BYTES) {
      inflateEnd(&z);
      free(buf);
      return 0;
    }
    if (z.avail_out == 0) {
      cap = cap * 2 > FLUTE_FILE_BYTES ? FLUTE_FILE_BYTES : cap * 2;
      if ((nb = realloc(buf, cap)) == NULL) {
        inflateEnd(&z);
        free(buf);
        return 0;
      }
      buf = nb;
    }
  }
  *out = buf;
  *outlen = z.total_out;
  inflateEnd(&z);
  return 1;
}

int
flute_unpack ( const uint8_t *in, size_t n, uint8_t **out, size_t *outlen )
{
  return flute_inflate(in, n, 0, out, outlen);
}

/* a file being collected as the caller is told of it */
static void
flute_describe ( const flute_session_t *s, const flute_obj_t *o, flute_file_t *f )
{
  memset(f, 0, sizeof(*f));
  f->group = s->group;
  f->port = s->port;
  f->tsi = s->tsi;
  f->toi = o->toi;
  f->location = o->location;
  f->type = o->type;
  f->md5 = o->md5 ? o->md5 : "";
  f->length = o->length;
  f->symbol = o->esl;
  f->symbols = o->nsym;
  f->came = o->have;
  f->packed = o->gzip;
  f->tag = o->tag;
}

static uint64_t
flute_num ( xml_span_t tag, const char *name, uint64_t dflt )
{
  char b[32];

  return xml_attr(tag, name, b, sizeof(b)) ? strtoull(b, NULL, 10) : dflt;
}

/* an instance of the table is whole: its files, each asked for */
static void
flute_fdt ( flute_t *fl, flute_session_t *s, const char *txt, size_t n )
{
  xml_span_t doc = { txt, txt + n };
  xml_span_t all = doc;
  xml_span_t tag;
  xml_span_t body;
  xml_span_t ftag;
  xml_span_t fbody;
  flute_obj_t *o;
  flute_file_t f;
  char loc[FLUTE_TEXT];
  char type[128];
  char enc[32];
  char md5[48];
  int take;
  int fixed;
  uint64_t dflt_esl = 0;
  uint64_t dflt_sbl = 0;
  uint64_t dflt_fec = 0;
  uint64_t toi;
  uint64_t len;
  uint64_t esl;

  if (xml_next(&all, "FDT-Instance", &tag, &body)) {
    dflt_esl = flute_num(tag, "FEC-OTI-Encoding-Symbol-Length", 0);
    dflt_sbl = flute_num(tag, "FEC-OTI-Maximum-Source-Block-Length", 0);
    dflt_fec = flute_num(tag, "FEC-OTI-FEC-Encoding-ID", 0);
  } else {
    body = doc;
  }
  while (xml_next(&body, "File", &ftag, &fbody)) {
    toi = flute_num(ftag, "TOI", 0);
    xml_attr(ftag, "Content-Encoding", enc, sizeof(enc));
    /* the bytes sent: said, or those of the file when it is sent as it is.
     * Of a packed file without that its packets tell (0 here: the length
     * of the file unpacked is not what is sent), and what its symbols are
     * with it */
    len = flute_num(ftag, "Transfer-Length", enc[0] ? 0 : flute_num(ftag, "Content-Length", 0));
    fixed = len != 0;
    /* (a table may leave what the symbols are to the packets of the file) */
    esl = fixed ? flute_num(ftag, "FEC-OTI-Encoding-Symbol-Length", dflt_esl) : 0;
    if (toi == 0 || toi > 0xffffffffu || len > FLUTE_FILE_BYTES ||
        esl > 0xffff || flute_num(ftag, "FEC-OTI-FEC-Encoding-ID", dflt_fec) != 0 ||
        !xml_attr(ftag, "Content-Location", loc, sizeof(loc)))
      continue;
    for (o = s->files; o; o = o->next)
      if (o->toi == toi)
        break;
    if (o != NULL)
      continue;                 /* being collected */
    xml_attr(ftag, "Content-Type", type, sizeof(type));
    xml_attr(ftag, "Content-MD5", md5, sizeof(md5));
    memset(&f, 0, sizeof(f));
    f.group = s->group;
    f.port = s->port;
    f.tsi = s->tsi;
    f.toi = (uint32_t)toi;
    f.location = loc;
    f.type = type;
    f.md5 = md5;
    f.length = len;
    f.symbol = (uint32_t)esl;
    f.packed = !strcmp(enc, "gzip");
    take = fl->ops.want(fl->opaque, &f);
    if (take == FLUTE_NO || (take == FLUTE_PIECES && fl->ops.piece == NULL))
      continue;
    /* (as many as a session may have: one of them whose symbols were lost
     * stays until it is given up - the one begun longest ago goes, one
     * taken in pieces last, which a slow carousel sends) */
    if (s->nfiles >= FLUTE_OBJECTS) {
      flute_obj_t *old = NULL;
      for (o = s->files; o; o = o->next)
        if (old == NULL || (old->pieces && !o->pieces) ||
            (old->pieces == o->pieces && o->stamp < old->stamp))
          old = o;
      fl->st.incomplete++;
      flute_obj_drop(fl, &s->files, &s->nfiles, old);
    }
    o = flute_obj_new(fl, (uint32_t)toi, len, (uint32_t)esl,
                      (uint32_t)flute_num(ftag, "FEC-OTI-Maximum-Source-Block-Length", dflt_sbl),
                      take == FLUTE_PIECES);
    if (o == NULL) {
      fl->st.incomplete++;
      continue;
    }
    o->location = strdup(loc);
    o->type = strdup(type);
    o->md5 = strdup(md5);
    o->tag = f.tag;
    o->gzip = f.packed;
    o->fixed = fixed;
    o->max = f.max;
    if (o->location == NULL || o->type == NULL || o->md5 == NULL) {
      flute_obj_free(fl, o);
      continue;
    }
    o->next = s->files;
    s->files = o;
    s->nfiles++;
  }
}

static void
flute_file_done ( flute_t *fl, flute_session_t *s, flute_obj_t *o )
{
  flute_file_t f;
  uint8_t *un = NULL;
  size_t unlen = 0;

  flute_describe(s, o, &f);
  fl->st.files++;
  /* (out of the list while the caller has it: what it does then may give
   * up files of the session - flute_forget() - and must not find this one) */
  flute_obj_unlink(&s->files, &s->nfiles, o);
  if (o->gzip && flute_inflate(o->data, o->length, 0, &un, &unlen)) {
    fl->ops.file(fl->opaque, &f, un, unlen);
    free(un);
  } else {
    fl->ops.file(fl->opaque, &f, o->data, o->length);
  }
  flute_obj_free(fl, o);
}

static flute_session_t *
flute_session ( flute_t *fl, uint32_t group, uint16_t port, uint32_t tsi )
{
  flute_session_t *s;
  flute_session_t *free_s = NULL;
  flute_session_t *old = NULL;
  int i;

  for (i = 0; i < FLUTE_SESSIONS; i++) {
    s = &fl->s[i];
    if (!s->used) {
      if (free_s == NULL)
        free_s = s;
      continue;
    }
    if (s->group == group && s->port == port && s->tsi == tsi)
      return s;
    if (old == NULL || s->stamp < old->stamp)
      old = s;
  }
  /* (more sessions than there is room for: the one silent longest goes) */
  if (free_s == NULL) {
    flute_session_clear(fl, old);
    free_s = old;
  }
  free_s->used = 1;
  free_s->group = group;
  free_s->port = port;
  free_s->tsi = tsi;
  return free_s;
}

/* the header of a packet: its length, the session and object numbers, the
 * code point; 0 when it is none */
static size_t
flute_header ( const uint8_t *d, size_t n, uint32_t *tsi, uint32_t *toi, int *cp )
{
  size_t c;
  size_t tsil;
  size_t toil;
  size_t hl;
  size_t q;
  size_t i;
  uint64_t v;

  if (n < 8 || (d[0] >> 4) != 1)
    return 0;
  c = (d[0] >> 2) & 3;
  tsil = 4 * (size_t)(d[1] >> 7) + 2 * (size_t)((d[1] >> 4) & 1);
  toil = 4 * (size_t)((d[1] >> 5) & 3) + 2 * (size_t)((d[1] >> 4) & 1);
  hl = (size_t)d[2] * 4;
  q = 4 + 4 * (c + 1);
  if (toil > 8 || hl < q + tsil + toil || hl > n)
    return 0;
  for (v = 0, i = 0; i < tsil; i++)
    v = (v << 8) | d[q + i];
  *tsi = (uint32_t)v;
  q += tsil;
  for (v = 0, i = 0; i < toil; i++)
    v = (v << 8) | d[q + i];
  if (v > 0xffffffffu)
    return 0;
  *toi = (uint32_t)v;
  *cp = d[3];
  return hl;
}

int
flute_is_packet ( const uint8_t *d, size_t n )
{
  uint32_t tsi;
  uint32_t toi;
  int cp;
  const size_t hl = flute_header(d, n, &tsi, &toi, &cp);

  /* (the code point is the FEC encoding: 0, the only one taken here) */
  return hl != 0 && cp == 0 && n >= hl + 4;
}

/* a sum of what an instance of the table lists: from its first file on, not
 * of its head - a sender writes a new time of expiry into a table it sends
 * again (an instance that is packed is summed as it is) */
static uint32_t
flute_fdt_sum ( const flute_obj_t *o )
{
  xml_span_t doc = { (const char *)o->data, (const char *)o->data + o->length };
  xml_span_t tag;
  xml_span_t body;
  const uint8_t *p = o->data;

  if (!o->gzip && xml_next(&doc, "File", &tag, &body))
    p = (const uint8_t *)tag.p;
  return decap_crc32_mpeg(0xffffffffu, p, (size_t)(o->data + o->length - p));
}

int
flute_packet ( flute_t *fl, uint32_t group, uint16_t port, const uint8_t *d, size_t n )
{
  flute_session_t *s;
  flute_obj_t *o;
  uint32_t tsi;
  uint32_t toi;
  uint32_t sbn;
  uint32_t esi;
  uint32_t inst = 0;
  uint64_t fti_len = 0;
  uint32_t fti_esl = 0;
  uint32_t fti_sbl = 0;
  uint32_t sum;
  int renumbered = 0;
  int have_inst = 0;
  int cenc = 0;
  int cp;
  int r;
  int i;
  size_t q;
  size_t hel;
  uint8_t *un;
  size_t unlen;
  const size_t hl = flute_header(d, n, &tsi, &toi, &cp);

  if (hl == 0)
    return 0;
  if (cp != 0 || n < hl + 4) {
    fl->st.broken++;
    return 0;
  }
  fl->st.packets++;
  /* the header extensions */
  q = 4 + 4 * (((d[0] >> 2) & 3) + 1) + 4 * (size_t)(d[1] >> 7) + 2 * (size_t)((d[1] >> 4) & 1) +
      4 * (size_t)((d[1] >> 5) & 3) + 2 * (size_t)((d[1] >> 4) & 1);
  while (q + 4 <= hl) {
    if (d[q] < 128) {
      hel = (size_t)d[q + 1] * 4;
      if (hel == 0 || q + hel > hl)
        break;
      if (d[q] == EXT_FTI && hel >= 16) {
        fti_len = ((uint64_t)d[q + 2] << 40) | ((uint64_t)d[q + 3] << 32) | ((uint64_t)d[q + 4] << 24) |
                  ((uint64_t)d[q + 5] << 16) | ((uint64_t)d[q + 6] << 8) | d[q + 7];
        fti_esl = ((uint32_t)d[q + 10] << 8) | d[q + 11];
        fti_sbl = ((uint32_t)d[q + 12] << 24) | ((uint32_t)d[q + 13] << 16) |
                  ((uint32_t)d[q + 14] << 8) | d[q + 15];
      }
    } else {
      hel = 4;
      if (d[q] == EXT_FDT) {
        inst = (((uint32_t)d[q + 1] & 0x0f) << 16) | ((uint32_t)d[q + 2] << 8) | d[q + 3];
        have_inst = 1;
      } else if (d[q] == EXT_CENC) {
        cenc = d[q + 1];
      }
    }
    q += hel;
  }
  sbn = ((uint32_t)d[hl] << 8) | d[hl + 1];
  esi = ((uint32_t)d[hl + 2] << 8) | d[hl + 3];
  s = flute_session(fl, group, port, tsi);
  s->stamp = ++fl->clock;

  if (toi != 0) {
    for (o = s->files; o; o = o->next)
      if (o->toi == toi)
        break;
    if (o == NULL)
      return 1;                 /* not wanted, or not listed yet */
    if (o->esl == 0) {
      /* what its symbols are comes with its packets */
      if (fti_esl == 0 || fti_len == 0)
        return 1;
      /* (and its length, where the table did not say it: one larger than the
       * caller takes is given up before it takes room - not counted, as one
       * want() refused for the length of its table) */
      if (!o->fixed && o->max != 0 && fti_len > o->max) {
        flute_obj_drop(fl, &s->files, &s->nfiles, o);
        return 1;
      }
      if (!flute_obj_shape(fl, o, o->fixed ? o->length : fti_len, fti_esl, fti_sbl)) {
        fl->st.incomplete++;
        flute_obj_drop(fl, &s->files, &s->nfiles, o);
        return 1;
      }
    }
    if (o->pieces) {
      flute_file_t f;
      uint64_t idx;
      uint64_t off;
      if (!flute_obj_place(o, sbn, esi, n - hl - 4, &idx, &off)) {
        fl->st.broken++;
        return 1;
      }
      flute_describe(s, o, &f);
      /* (out of the list while the caller has it, as a whole file) */
      flute_obj_unlink(&s->files, &s->nfiles, o);
      if (fl->ops.piece(fl->opaque, &f, off, d + hl + 4, n - hl - 4)) {
        fl->st.files++;
        flute_obj_free(fl, o);
      } else {
        o->next = s->files;
        s->files = o;
        s->nfiles++;
      }
      return 1;
    }
    r = flute_obj_symbol(o, sbn, esi, d + hl + 4, n - hl - 4);
    if (r < 0)
      fl->st.broken++;
    else if (r > 0)
      flute_file_done(fl, s, o);
    return 1;
  }

  /* an instance of the table */
  if (!have_inst)
    return 1;
  for (o = s->fdts; o; o = o->next)
    if (o->toi == inst)
      break;
  if (o == NULL) {
    if (fti_len == 0 || fti_len > FLUTE_FDT_BYTES || fti_esl == 0)
      return 1;
    if (s->nfdts >= FLUTE_FDTS) {
      /* (the one begun longest ago: its symbols were lost) */
      flute_obj_t *old = s->fdts;
      for (o = s->fdts; o; o = o->next)
        if (o->stamp < old->stamp)
          old = o;
      flute_obj_drop(fl, &s->fdts, &s->nfdts, old);
    }
    if ((o = flute_obj_new(fl, inst, fti_len, fti_esl, fti_sbl, 0)) == NULL)
      return 1;
    o->gzip = cenc;
    o->next = s->fdts;
    s->fdts = o;
    s->nfdts++;
  }
  r = flute_obj_symbol(o, sbn, esi, d + hl + 4, n - hl - 4);
  if (r < 0)
    fl->st.broken++;
  if (r <= 0)
    return 1;
  /* whole. It is sent many times: one read before - this number, this
   * content - is nothing new. The same number with another content is a
   * new table (the sender started anew) */
  sum = flute_fdt_sum(o);
  for (i = 0; i < s->nread; i++)
    if (s->read[i] == inst) {
      if (s->read_sum[i] == sum) {
        flute_obj_drop(fl, &s->fdts, &s->nfdts, o);
        return 1;
      }
      renumbered = 1;
    }
  if (renumbered)
    fl->st.renumbered++;
  s->read[s->readpos] = inst;
  s->read_sum[s->readpos] = sum;
  s->readpos = (s->readpos + 1) % FLUTE_READ;
  if (s->nread < FLUTE_READ)
    s->nread++;
  un = NULL;
  unlen = 0;
  /* (content encoding of the instance: 1 zlib, 2 deflate, 3 gzip) */
  if (o->gzip && flute_inflate(o->data, o->length, o->gzip == 2, &un, &unlen)) {
    flute_fdt(fl, s, (const char *)un, unlen);
    free(un);
  } else if (!o->gzip) {
    flute_fdt(fl, s, (const char *)o->data, o->length);
  }
  /* (the instance is still in the list: flute_fdt() does not touch it) */
  flute_obj_drop(fl, &s->fdts, &s->nfdts, o);
  return 1;
}

flute_t *
flute_create ( const flute_ops_t *ops, void *opaque, size_t max_bytes )
{
  flute_t *fl = calloc(1, sizeof(*fl));

  if (fl == NULL)
    return NULL;
  fl->ops = *ops;
  fl->opaque = opaque;
  fl->max_bytes = max_bytes;
  return fl;
}

void
flute_destroy ( flute_t *fl )
{
  int i;

  if (fl == NULL)
    return;
  for (i = 0; i < FLUTE_SESSIONS; i++)
    if (fl->s[i].used)
      flute_session_clear(fl, &fl->s[i]);
  free(fl);
}

void
flute_forget ( flute_t *fl, int (*which) (void *opaque, const flute_file_t *f), void *opaque )
{
  flute_session_t *s;
  flute_obj_t **pp;
  flute_obj_t *o;
  flute_file_t f;
  int i;

  for (i = 0; i < FLUTE_SESSIONS; i++) {
    s = &fl->s[i];
    if (!s->used)
      continue;
    for (pp = &s->files; (o = *pp) != NULL; ) {
      flute_describe(s, o, &f);
      if (!which(opaque, &f)) {
        pp = &o->next;
        continue;
      }
      *pp = o->next;
      s->nfiles--;
      flute_obj_free(fl, o);
    }
  }
}

void
flute_ask_again ( flute_t *fl )
{
  int i;

  for (i = 0; i < FLUTE_SESSIONS; i++)
    fl->s[i].nread = fl->s[i].readpos = 0;
}

void
flute_get_stats ( const flute_t *fl, flute_stats_t *st )
{
  *st = fl->st;
}
