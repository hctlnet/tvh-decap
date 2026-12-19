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

#include "tsmux.h"
#include "crc32.h"

#include <string.h>

void
ts_section_out ( const uint8_t *sec, size_t n, int pid, uint8_t *cc, ts_out_t out, void *opaque )
{
  uint8_t pkt[188];
  size_t off = 0;
  size_t room;
  size_t l;
  int first = 1;

  while (off < n) {
    pkt[0] = 0x47;
    pkt[1] = (uint8_t)((first ? 0x40 : 0) | ((pid >> 8) & 0x1f));
    pkt[2] = (uint8_t)pid;
    pkt[3] = (uint8_t)(0x10 | (*cc & 0x0f));
    *cc = (uint8_t)((*cc + 1) & 0x0f);
    room = 184;
    l = 4;
    if (first) {
      pkt[l++] = 0;             /* pointer field */
      room--;
      first = 0;
    }
    if (n - off < room)
      room = n - off;
    memcpy(pkt + l, sec + off, room);
    off += room;
    l += room;
    memset(pkt + l, 0xff, 188 - l);
    out(opaque, pkt, 188);
  }
}

/* the head of a long section (table id, its extension, version 0, one
 * section) into sec; the length is set by ts_section_end() */
static size_t
ts_section_head ( uint8_t *sec, uint8_t tid, uint16_t ext )
{
  sec[0] = tid;
  sec[1] = 0xb0;
  sec[2] = 0;
  sec[3] = (uint8_t)(ext >> 8);
  sec[4] = (uint8_t)ext;
  sec[5] = 0xc1;                /* version 0, current */
  sec[6] = 0;
  sec[7] = 0;
  return 8;
}

static size_t
ts_section_end ( uint8_t *sec, size_t n, int private_bit )
{
  const size_t len = n + 4 - 3;
  uint32_t crc;

  sec[1] = (uint8_t)(0xb0 | (private_bit ? 0x40 : 0) | ((len >> 8) & 0x0f));
  sec[2] = (uint8_t)len;
  crc = decap_crc32_mpeg(0xffffffffu, sec, n);
  sec[n] = (uint8_t)(crc >> 24);
  sec[n + 1] = (uint8_t)(crc >> 16);
  sec[n + 2] = (uint8_t)(crc >> 8);
  sec[n + 3] = (uint8_t)crc;
  return n + 4;
}

size_t
ts_pat ( uint8_t *sec, uint16_t tsid, uint16_t program, uint16_t pmt_pid )
{
  size_t n = ts_section_head(sec, 0x00, tsid);

  sec[n++] = (uint8_t)(program >> 8);
  sec[n++] = (uint8_t)program;
  sec[n++] = (uint8_t)(0xe0 | (pmt_pid >> 8));
  sec[n++] = (uint8_t)pmt_pid;
  return ts_section_end(sec, n, 0);
}

size_t
ts_pmt ( uint8_t *sec, uint16_t program, const ts_es_t *es, int count, uint8_t version )
{
  size_t n = ts_section_head(sec, 0x02, program);
  const uint16_t pcr = count > 0 ? es[0].pid : 0x1fff;
  int i;

  sec[5] = (uint8_t)(0xc1 | ((version & 0x1f) << 1));

  sec[n++] = (uint8_t)(0xe0 | (pcr >> 8));
  sec[n++] = (uint8_t)pcr;
  sec[n++] = 0xf0;
  sec[n++] = 0;                 /* no programme descriptors */
  for (i = 0; i < count; i++) {
    const int lang = es[i].lang[0] != '\0';
    sec[n++] = es[i].type;
    sec[n++] = (uint8_t)(0xe0 | (es[i].pid >> 8));
    sec[n++] = (uint8_t)es[i].pid;
    sec[n++] = 0xf0;
    sec[n++] = lang ? 6 : 0;
    if (lang) {
      sec[n++] = 0x0a;          /* ISO 639 language descriptor */
      sec[n++] = 4;
      memcpy(sec + n, es[i].lang, 3);
      n += 3;
      sec[n++] = 0;
    }
  }
  return ts_section_end(sec, n, 0);
}

/* a text of a descriptor: UTF-8 (the table 0x15 of EN 300 468), cut to max
 * bytes at a character; returns its length with the byte that says so */
static size_t
ts_text ( uint8_t *d, const char *s, size_t max )
{
  size_t n = strlen(s);

  if (n > max)
    n = max;
  while (n > 0 && n < strlen(s) && ((unsigned char)s[n] & 0xc0) == 0x80)
    n--;
  if (n == 0)
    return 0;
  d[0] = 0x15;
  memcpy(d + 1, s, n);
  return n + 1;
}

size_t
ts_sdt ( uint8_t *sec, uint16_t tsid, uint16_t onid, uint16_t sid, uint8_t type,
         const char *provider, const char *name, uint8_t version, int eit )
{
  size_t n = ts_section_head(sec, 0x42, tsid);
  size_t loop;
  size_t d;
  size_t l;

  sec[5] = (uint8_t)(0xc1 | ((version & 0x1f) << 1));
  sec[n++] = (uint8_t)(onid >> 8);
  sec[n++] = (uint8_t)onid;
  sec[n++] = 0xff;
  sec[n++] = (uint8_t)(sid >> 8);
  sec[n++] = (uint8_t)sid;
  sec[n++] = (uint8_t)(0xfc | (eit ? 2 : 0));   /* EIT schedule, no present/following */
  loop = n;
  n += 2;
  d = n;
  sec[n++] = 0x48;              /* service descriptor */
  n++;
  sec[n++] = type;
  l = ts_text(sec + n + 1, provider, 60);
  sec[n] = (uint8_t)l;
  n += 1 + l;
  l = ts_text(sec + n + 1, name, 120);
  sec[n] = (uint8_t)l;
  n += 1 + l;
  sec[d + 1] = (uint8_t)(n - d - 2);
  sec[loop] = (uint8_t)(0x80 | (((n - loop - 2) >> 8) & 0x0f));   /* running, free */
  sec[loop + 1] = (uint8_t)(n - loop - 2);
  return ts_section_end(sec, n, 1);
}

int
ts_first_pts ( const uint8_t *ts, size_t len, uint64_t *pts )
{
  const uint8_t *p;
  size_t i;
  size_t o;

  for (i = 0; i + 188 <= len; i += 188) {
    p = ts + i;
    if (p[0] != 0x47 || !(p[1] & 0x40) || !(p[3] & 0x10))
      continue;
    o = 4;
    if (p[3] & 0x20)
      o += 1 + (size_t)p[4];
    /* a PES packet with a PTS: 00 00 01, the stream, its length, flags */
    if (o + 14 > 188 || p[o] != 0 || p[o + 1] != 0 || p[o + 2] != 1 || !(p[o + 7] & 0x80))
      continue;
    *pts = ((uint64_t)(p[o + 9] & 0x0e) << 29) | ((uint64_t)p[o + 10] << 22) |
           ((uint64_t)(p[o + 11] & 0xfe) << 14) | ((uint64_t)p[o + 12] << 7) | (p[o + 13] >> 1);
    return 1;
  }
  return 0;
}

int
ts_pat_find ( const uint8_t *ts, size_t len, uint16_t *tsid, uint16_t *program, uint16_t *pmt_pid )
{
  size_t i;
  size_t o;
  size_t sl;
  const uint8_t *p;
  const uint8_t *s;

  for (i = 0; i + 188 <= len; i += 188) {
    p = ts + i;
    if (p[0] != 0x47 || (p[1] & 0x1f) != 0 || p[2] != 0 || !(p[1] & 0x40) || !(p[3] & 0x10))
      continue;
    o = 4;
    if (p[3] & 0x20)
      o += 1 + p[4];
    if (o >= 188)
      continue;
    o += 1 + p[o];              /* pointer field */
    if (o + 12 > 188)
      continue;
    s = p + o;
    sl = (size_t)(((s[1] & 0x0f) << 8) | s[2]);
    if (s[0] != 0x00 || sl < 9 + 4 || o + 3 + sl > 188)
      continue;
    *tsid = (uint16_t)((s[3] << 8) | s[4]);
    /* the first programme that is one (0 is the NIT) */
    for (o = 8; o + 4 <= 3 + sl - 4; o += 4) {
      const uint16_t prog = (uint16_t)((s[o] << 8) | s[o + 1]);
      if (prog != 0) {
        *program = prog;
        *pmt_pid = (uint16_t)(((s[o + 2] & 0x1f) << 8) | s[o + 3]);
        return 1;
      }
    }
  }
  return 0;
}

static size_t
ts_stamp ( uint8_t *d, int mark, uint64_t t )
{
  d[0] = (uint8_t)((mark << 4) | (((t >> 30) & 7) << 1) | 1);
  d[1] = (uint8_t)(t >> 22);
  d[2] = (uint8_t)(((t >> 15) << 1) | 1);
  d[3] = (uint8_t)(t >> 7);
  d[4] = (uint8_t)((t << 1) | 1);
  return 5;
}

void
ts_pes_out ( ts_pes_t *p, const uint8_t *au, size_t n, uint64_t pts, uint64_t dts,
             int with_pcr, uint64_t pcr, int random_access, ts_out_t out, void *opaque )
{
  uint8_t pkt[188];
  uint8_t hdr[19];
  size_t hl = 0;
  size_t off = 0;
  size_t room;
  size_t af;
  size_t l;
  size_t take;
  size_t pes_len;
  int first = 1;
  const int both = dts != pts;

  hdr[hl++] = 0;
  hdr[hl++] = 0;
  hdr[hl++] = 1;
  hdr[hl++] = p->stream_id;
  pes_len = n + 3 + (both ? 10 : 5);
  /* (a video unit may be longer than the field holds: 0, unbounded) */
  if (pes_len > 0xffff || (p->stream_id & 0xf0) == 0xe0)
    pes_len = 0;
  hdr[hl++] = (uint8_t)(pes_len >> 8);
  hdr[hl++] = (uint8_t)pes_len;
  hdr[hl++] = 0x84;             /* data alignment */
  hdr[hl++] = both ? 0xc0 : 0x80;
  hdr[hl++] = both ? 10 : 5;
  hl += ts_stamp(hdr + hl, both ? 3 : 2, pts & 0x1ffffffffULL);
  if (both)
    hl += ts_stamp(hdr + hl, 1, dts & 0x1ffffffffULL);

  while (first || off < n) {
    const size_t head = first ? hl : 0;
    const size_t left = head + (n - off);
    pkt[0] = 0x47;
    pkt[1] = (uint8_t)((first ? 0x40 : 0) | ((p->pid >> 8) & 0x1f));
    pkt[2] = (uint8_t)p->pid;
    /* the adaptation field: a PCR and the flags at the start, stuffing in
     * the last packet */
    af = 0;
    if (first && (with_pcr || random_access || p->discontinuity))
      af = with_pcr ? 8 : 2;
    room = 184 - af;
    if (left < room)
      af = 184 - left;          /* (1: a field of no length at all) */
    pkt[3] = (uint8_t)((af ? 0x30 : 0x10) | (p->cc & 0x0f));
    p->cc = (uint8_t)((p->cc + 1) & 0x0f);
    l = 4;
    if (af) {
      pkt[l++] = (uint8_t)(af - 1);
      if (af > 1) {
        pkt[l++] = (uint8_t)((first && p->discontinuity ? 0x80 : 0) | (first && random_access ? 0x40 : 0) |
                             (first && with_pcr ? 0x10 : 0));
        if (first && with_pcr && af >= 8) {
          const uint64_t base = pcr & 0x1ffffffffULL;
          pkt[l++] = (uint8_t)(base >> 25);
          pkt[l++] = (uint8_t)(base >> 17);
          pkt[l++] = (uint8_t)(base >> 9);
          pkt[l++] = (uint8_t)(base >> 1);
          pkt[l++] = (uint8_t)((base << 7) | 0x7e);
          pkt[l++] = 0;
        }
        while (l < 4 + af)
          pkt[l++] = 0xff;
      }
    }
    if (first) {
      memcpy(pkt + l, hdr, hl);
      l += hl;
      first = 0;
      p->discontinuity = 0;
    }
    take = 188 - l;
    if (take > n - off)
      take = n - off;
    memcpy(pkt + l, au + off, take);
    off += take;
    out(opaque, pkt, 188);
  }
}
