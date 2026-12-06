/*
 *  Tvheadend - MPEG audio and AAC in RTP as a transport stream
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

#include "rtp_mpa.h"
#include "crc32.h"

#include <stdlib.h>
#include <string.h>

#define RTP_MPA_PID_SDT   0x0011
#define RTP_MPA_PID_PMT   0x0100
#define RTP_MPA_PID_AUDIO 0x0101    /* the PCR is in it */
#define RTP_MPA_PID_RDS   0x0102
#define RTP_MPA_SID       1
#define RTP_MPA_ONID      0xff00    /* of the range for private temporary use (TS 101 162) */
#define RTP_MPA_NAME_MAX  64        /* bytes of the name of the service (as sap cuts one), not
                                       counting a byte before it that says it is UTF-8 */
#define RTP_MPA_FRAME_MAX 2048      /* an audio frame has 1729 bytes at most */

/* the PTS is this much after the PCR: a packet brings the frames of a time
 * (ten of 36 ms on 1W 11049V) at once, and comes when its sender has them */
#define RTP_MPA_PCR_AHEAD 45000
/* the tables, every quarter of a second of the stream */
#define RTP_MPA_PSI_STEP  22500
/* a step of the time stamp from packet to packet back, or on by more than
 * this many seconds: the sender started again with its SSRC, or a stretch
 * of audio is missing - a discontinuity of the time base */
#define RTP_MPA_TS_JUMP   5
/* the header extension some senders of AAC put before it (see the header) */
#define RTP_MPA_EXT_ID    0x5685
#define RTP_MPA_EXT_SERIAL 1
/* a UECP frame as it is sent: 255 bytes of message at most, each of its
 * bytes may be two */
#define RTP_MPA_UECP_MAX  530

struct rtp_mpa {
  rtp_mpa_cb_t cb;
  void        *opaque;
  uint16_t     tsid;
  char         name[1 + RTP_MPA_NAME_MAX + 1];
  uint8_t      pat[188];        /* the packets of the tables */
  uint8_t      pmt[188];
  uint8_t      sdt[188];
  uint8_t      cc_pat;          /* the continuity counters */
  uint8_t      cc_pmt;
  uint8_t      cc_sdt;
  uint8_t      cc_audio;
  uint8_t      cc_rds;
  uint8_t      stype;           /* the audio as the PMT names it: 0x03 MPEG-1, 0x04
                                   MPEG-2 (the lower sampling frequencies), 0x0f AAC
                                   in ADTS, 0x11 AAC in LATM; 0 no frame yet */
  uint32_t     clock;           /* of the time stamps: 90 kHz, or of AAC its sampling
                                   frequency */
  uint32_t     loas_rate;       /* AAC in LATM: the sampling frequency its last
                                   configuration told, 0 none yet */
  int          aac_have;        /* a packet of AAC came: */
  uint16_t     aac_seq;         /* ... its sequence number and time stamp */
  uint32_t     aac_ts;
  uint32_t     aac_rate;        /* ... its sampling frequency and the samples in it */
  uint32_t     aac_samples;
  uint32_t     aac_clock;       /* the clock two packets in a row told, 0 not yet */
  int          rds;             /* the packets bring serial data: the PMT has a
                                   stream for RDS */
  uint8_t      pmt_version;
  int          have_ts;         /* a frame began: */
  uint32_t     rtp_ts;          /* ... the RTP time stamp of the last one */
  uint64_t     ticks;           /* ... that one without the wrap of its 32 bits */
  uint64_t     pts;             /* ... and in 90 kHz */
  uint64_t     psi_pts;         /* the PTS the tables went out at last */
  uint32_t     ssrc;            /* the sender (another one has time stamps of its own) */
  int          discontinuity;   /* tell it with the next PCR */
  size_t       flen;            /* a frame that comes in fragments: its length, 0 none */
  size_t       have;            /* ... what is there of it */
  uint8_t      frame[RTP_MPA_FRAME_MAX];
  int          ser_have;        /* serial data came: */
  uint8_t      ser_count;       /* ... the number of the last piece */
  size_t       uecp_len;        /* a UECP frame that began (from its 0xfe), 0 none */
  uint8_t      uecp[RTP_MPA_UECP_MAX];
  rtp_mpa_stats_t st;
};

/* the header of an MPEG audio frame (4 bytes) */
static int
rtp_mpa_frame ( const uint8_t *h )
{
  return h[0] == 0xff && (h[1] & 0xe0) == 0xe0 &&
         ((h[1] >> 3) & 3) != 1 &&      /* the version: 1 is reserved */
         ((h[1] >> 1) & 3) != 0 &&      /* the layer */
         (h[2] >> 4) != 15 &&           /* the bit rate */
         ((h[2] >> 2) & 3) != 3;        /* the sampling frequency */
}

/* the length of the frame of a header, 0: not told (the free format) */
static size_t
rtp_mpa_frame_len ( const uint8_t *h )
{
  static const uint16_t kbit[2][3][15] = {
    { { 0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448 },
      { 0, 32, 48, 56,  64,  80,  96, 112, 128, 160, 192, 224, 256, 320, 384 },
      { 0, 32, 40, 48,  56,  64,  80,  96, 112, 128, 160, 192, 224, 256, 320 } },
    { { 0, 32, 48, 56,  64,  80,  96, 112, 128, 144, 160, 176, 192, 224, 256 },
      { 0,  8, 16, 24,  32,  40,  48,  56,  64,  80,  96, 112, 128, 144, 160 },
      { 0,  8, 16, 24,  32,  40,  48,  56,  64,  80,  96, 112, 128, 144, 160 } }
  };
  static const uint32_t hz[3] = { 44100, 48000, 32000 };
  /* the version: 3 MPEG-1, 2 MPEG-2 (half the sampling frequencies), 0
   * MPEG-2.5 (a quarter) */
  static const uint8_t half[4] = { 2, 0, 1, 0 };
  const int ver = (h[1] >> 3) & 3;
  const int lsf = ver != 3;
  const int layer = 4 - ((h[1] >> 1) & 3);
  const uint32_t rate = hz[(h[2] >> 2) & 3] >> half[ver];
  const uint32_t bits = 1000 * (uint32_t)kbit[lsf][layer - 1][h[2] >> 4];
  const uint32_t pad = (h[2] >> 1) & 1;

  if (bits == 0)
    return 0;
  if (layer == 1)
    return (12 * bits / rate + pad) * 4;
  if (layer == 3 && lsf)
    return 72 * bits / rate + pad;
  return 144 * bits / rate + pad;
}

/* the RTP header of a packet of version 2: its CSRCs, the extension (*ext,
 * NULL none: from its id on, *extlen bytes), the padding at the end. *off
 * and *end: the payload. 0: it is none */
static int
rtp_mpa_header ( const uint8_t *d, size_t n, size_t *off, size_t *end,
                 const uint8_t **ext, size_t *extlen )
{
  size_t h;
  size_t x;

  *ext = NULL;
  *extlen = 0;
  *end = n;
  if (n < 12 || (d[0] >> 6) != 2)
    return 0;
  h = 12 + 4 * (size_t)(d[0] & 0x0f);
  if (d[0] & 0x10) {
    if (h + 4 > n)
      return 0;
    x = 4 + 4 * (((size_t)d[h + 2] << 8) | d[h + 3]);
    if (x > n - h)
      return 0;
    *ext = d + h;
    *extlen = x;
    h += x;
  }
  if (d[0] & 0x20) {
    if (d[n - 1] == 0 || d[n - 1] > n)
      return 0;
    *end = n - d[n - 1];
  }
  if (h >= *end)
    return 0;
  *off = h;
  return 1;
}

int
rtp_mpa_payload ( const uint8_t *d, size_t n, size_t *off, size_t *len, int *frag )
{
  const uint8_t *ext;
  size_t extlen;
  size_t h;
  size_t end;

  if (n < 12 + 4 + 4 || (d[1] & 0x7f) != RTP_MPA_PT ||
      !rtp_mpa_header(d, n, &h, &end, &ext, &extlen))
    return 0;
  /* the header of RFC 2250: 16 bits that are zero, the fragment offset */
  if (h + 4 >= end || d[h] || d[h + 1])
    return 0;
  *frag = (d[h + 2] << 8) | d[h + 3];
  h += 4;
  if (*frag == 0 && (end - h < 4 || !rtp_mpa_frame(d + h)))
    return 0;
  *off = h;
  *len = end - h;
  return 1;
}

int
rtp_adts_payload ( const uint8_t *d, size_t n, size_t *off, size_t *len,
                   uint32_t *rate, uint32_t *samples )
{
  static const uint32_t hz[13] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000,
                                   22050, 16000, 12000, 11025, 8000, 7350 };
  const uint8_t *ext;
  const uint8_t *a;
  size_t extlen;
  size_t h;
  size_t end;
  size_t p;
  size_t flen;

  if (n < 12 + 7 || !rtp_mpa_header(d, n, &h, &end, &ext, &extlen))
    return 0;
  /* the payload type of MPEG audio: some senders have the header of RFC
   * 2250 before ADTS frames (7E 12554V), at fragment offset 0 - a frame
   * in parts is none */
  if ((d[1] & 0x7f) == RTP_MPA_PT) {
    if (end - h < 4 + 7 || d[h] || d[h + 1] || d[h + 2] || d[h + 3])
      return 0;
    h += 4;
  } else if ((d[1] & 0x7f) < 96) {
    return 0;
  }
  /* ADTS frames one after the other, to the last byte: the sync word and
   * the layer (always 0), a sampling frequency, the length of the frame */
  *rate = 0;
  *samples = 0;
  for (p = h; p < end; p += flen) {
    a = d + p;
    if (end - p < 7 || a[0] != 0xff || (a[1] & 0xf6) != 0xf0 || ((a[2] >> 2) & 15) > 12)
      return 0;
    flen = ((size_t)(a[3] & 3) << 11) | ((size_t)a[4] << 3) | (a[5] >> 5);
    if (flen < 7 || flen > end - p)
      return 0;
    if (*rate && *rate != hz[(a[2] >> 2) & 15])
      return 0;
    *rate = hz[(a[2] >> 2) & 15];
    *samples += 1024 * (1 + (uint32_t)(a[6] & 3));
  }
  *off = h;
  *len = end - h;
  return 1;
}

int
rtp_loas_payload ( const uint8_t *d, size_t n, size_t *off, size_t *len,
                   uint32_t *rate, uint32_t *samples )
{
  static const uint32_t hz[13] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000,
                                   22050, 16000, 12000, 11025, 8000, 7350 };
  const uint8_t *ext;
  const uint8_t *a;
  size_t extlen;
  size_t h;
  size_t end;
  size_t p;
  size_t flen;
  unsigned sf;

  if (n < 12 + 4 || (d[1] & 0x7f) < 96 || !rtp_mpa_header(d, n, &h, &end, &ext, &extlen))
    return 0;
  /* frames of an audio sync stream one after the other, to the last byte:
   * the sync word (11 bits, 0x2b7), 13 bits of the length of what follows */
  *rate = 0;
  *samples = 0;
  for (p = h; p < end; p += flen) {
    a = d + p;
    if (end - p < 4 || a[0] != 0x56 || (a[1] & 0xe0) != 0xe0)
      return 0;
    flen = 3 + (((size_t)(a[1] & 0x1f) << 8) | a[2]);
    if (flen < 4 || flen > end - p)
      return 0;
    *samples += 1024;
    if (a[3] & 0x80)
      continue;                 /* the configuration of the frame before */
    /* a configuration: version 0, all streams framed the same, one frame
     * of one program in one layer; of the audio the object type (AAC-LC),
     * the sampling frequency, frames of 1024 samples */
    if (flen < 7 || (a[3] & 0x7f) != 0x20 || a[4] != 0x00 || (a[5] >> 3) != 2)
      return 0;
    sf = ((a[5] & 7) << 1) | (a[6] >> 7);
    if (sf > 12 || (a[6] & 0x04))
      return 0;
    if (*rate && *rate != hz[sf])
      return 0;
    *rate = hz[sf];
  }
  *off = h;
  *len = end - h;
  return 1;
}

uint32_t
rtp_aac_clock ( uint32_t rate, uint32_t samples, uint32_t step )
{
  if (step == samples)
    return rate;
  if ((uint64_t)samples * 90000 == (uint64_t)step * rate)
    return 90000;
  return 0;
}

/* a section without its CRC-32 (n bytes) as the TS packet p */
static void
rtp_mpa_section ( uint8_t *p, int pid, uint8_t *s, size_t n )
{
  uint32_t crc;

  s[1] = (s[1] & 0xf0) | (((n + 4 - 3) >> 8) & 0x0f);
  s[2] = (n + 4 - 3) & 0xff;
  crc = decap_crc32_mpeg(0xffffffff, s, n);
  memset(p, 0xff, 188);
  p[0] = 0x47;
  p[1] = 0x40 | (pid >> 8);
  p[2] = pid & 0xff;
  p[3] = 0x10;
  p[4] = 0;                     /* the section begins here */
  memcpy(p + 5, s, n);
  p[5 + n] = crc >> 24;
  p[6 + n] = crc >> 16;
  p[7 + n] = crc >> 8;
  p[8 + n] = crc;
}

static void
rtp_mpa_build_pmt ( rtp_mpa_t *rm )
{
  uint8_t s[32];
  size_t n = 0;

  s[n++] = 0x02;
  s[n++] = 0xb0;
  s[n++] = 0;
  s[n++] = RTP_MPA_SID >> 8;
  s[n++] = RTP_MPA_SID & 0xff;
  s[n++] = 0xc1 | ((rm->pmt_version & 0x1f) << 1);
  s[n++] = 0;
  s[n++] = 0;
  s[n++] = 0xe0 | (RTP_MPA_PID_AUDIO >> 8);     /* the PCR */
  s[n++] = RTP_MPA_PID_AUDIO & 0xff;
  s[n++] = 0xf0;
  s[n++] = 0;
  s[n++] = rm->stype;                           /* ISO 11172-3 or 13818-3 audio, AAC
                                                   in ADTS (13818-7) or in LATM (14496-3) */
  s[n++] = 0xe0 | (RTP_MPA_PID_AUDIO >> 8);
  s[n++] = RTP_MPA_PID_AUDIO & 0xff;
  s[n++] = 0xf0;
  s[n++] = 0;
  if (rm->rds) {
    s[n++] = 0x89;                              /* RDS as UECP frames */
    s[n++] = 0xe0 | (RTP_MPA_PID_RDS >> 8);
    s[n++] = RTP_MPA_PID_RDS & 0xff;
    s[n++] = 0xf0;
    s[n++] = 3;
    s[n++] = 0x6b;                              /* the ancillary data descriptor: */
    s[n++] = 1;
    s[n++] = 0x40;                              /* ... RDS via UECP */
  }
  rtp_mpa_section(rm->pmt, RTP_MPA_PID_PMT, s, n);
}

static void
rtp_mpa_build_tables ( rtp_mpa_t *rm )
{
  uint8_t s[32 + 1 + RTP_MPA_NAME_MAX];
  const size_t l = strlen(rm->name);
  size_t n = 0;

  s[n++] = 0x00;
  s[n++] = 0xb0;
  s[n++] = 0;
  s[n++] = rm->tsid >> 8;
  s[n++] = rm->tsid & 0xff;
  s[n++] = 0xc1;
  s[n++] = 0;
  s[n++] = 0;
  s[n++] = RTP_MPA_SID >> 8;
  s[n++] = RTP_MPA_SID & 0xff;
  s[n++] = 0xe0 | (RTP_MPA_PID_PMT >> 8);
  s[n++] = RTP_MPA_PID_PMT & 0xff;
  rtp_mpa_section(rm->pat, 0, s, n);

  /* the SDT of this TS: a radio service that runs, with its name */
  n = 0;
  s[n++] = 0x42;
  s[n++] = 0xf0;
  s[n++] = 0;
  s[n++] = rm->tsid >> 8;
  s[n++] = rm->tsid & 0xff;
  s[n++] = 0xc1;
  s[n++] = 0;
  s[n++] = 0;
  s[n++] = RTP_MPA_ONID >> 8;
  s[n++] = RTP_MPA_ONID & 0xff;
  s[n++] = 0xff;
  s[n++] = RTP_MPA_SID >> 8;
  s[n++] = RTP_MPA_SID & 0xff;
  s[n++] = 0xfc;                                /* no EIT */
  s[n++] = 0x80;                                /* running, not scrambled */
  s[n++] = 5 + l;
  s[n++] = 0x48;                                /* the service descriptor */
  s[n++] = 3 + l;
  s[n++] = 0x02;                                /* digital radio sound service */
  s[n++] = 0;                                   /* no provider */
  s[n++] = l;
  memcpy(s + n, rm->name, l);
  n += l;
  rtp_mpa_section(rm->sdt, RTP_MPA_PID_SDT, s, n);
}

rtp_mpa_t *
rtp_mpa_create ( uint16_t tsid, const char *name, rtp_mpa_cb_t cb, void *opaque )
{
  rtp_mpa_t *rm = calloc(1, sizeof(*rm));
  /* (the byte that says the name is UTF-8 comes before its text, and a text
   * that is longer than a name may be is cut at a whole character) */
  const size_t m = name[0] == 0x15;
  size_t l = strlen(name + m);

  if (rm == NULL)
    return NULL;
  rm->cb = cb;
  rm->opaque = opaque;
  rm->tsid = tsid;
  if (l > RTP_MPA_NAME_MAX) {
    l = RTP_MPA_NAME_MAX;
    while (m && l > 0 && ((unsigned char)name[m + l] & 0xc0) == 0x80)
      l--;
  }
  memcpy(rm->name, name, m + l);
  rm->name[m + l] = '\0';
  rtp_mpa_build_tables(rm);
  return rm;
}

void
rtp_mpa_destroy ( rtp_mpa_t *rm )
{
  free(rm);
}

static void
rtp_mpa_table ( rtp_mpa_t *rm, uint8_t *p, uint8_t *cc )
{
  p[3] = 0x10 | (*cc & 0x0f);
  (*cc)++;
  rm->cb(rm->opaque, p, 188);
}

void
rtp_mpa_get_stats ( const rtp_mpa_t *rm, rtp_mpa_stats_t *st )
{
  *st = rm->st;
}

/* the header of the PES packet of alen bytes of data of the stream id, with
 * the PTS, to hdr */
#define RTP_MPA_PES_HEADER 14
static void
rtp_mpa_pes_header ( const rtp_mpa_t *rm, uint8_t *hdr, int id, size_t alen )
{
  const uint64_t pts = rm->pts & 0x1ffffffffULL;

  hdr[0] = 0;
  hdr[1] = 0;
  hdr[2] = 1;
  hdr[3] = id;
  hdr[4] = (RTP_MPA_PES_HEADER - 6 + alen) >> 8;
  hdr[5] = (RTP_MPA_PES_HEADER - 6 + alen) & 0xff;
  hdr[6] = 0x84;                        /* a frame begins the data */
  hdr[7] = 0x80;
  hdr[8] = 5;
  hdr[9]  = 0x21 | ((pts >> 29) & 0x0e);
  hdr[10] = pts >> 22;
  hdr[11] = 0x01 | ((pts >> 14) & 0xfe);
  hdr[12] = pts >> 7;
  hdr[13] = 0x01 | ((pts << 1) & 0xfe);
}

/* the adaptation field of a TS packet (af bytes with the one of its length)
 * to p: with the PCR (8 bytes at least then), the rest is stuffing */
static void
rtp_mpa_adaptation ( rtp_mpa_t *rm, uint8_t *p, size_t af, int with_pcr )
{
  const uint64_t pcr = (rm->pts - RTP_MPA_PCR_AHEAD) & 0x1ffffffffULL;
  size_t o = 2;

  p[0] = af - 1;
  if (af == 1)
    return;
  p[1] = 0x00;
  if (with_pcr) {
    p[1] = 0x50 | (rm->discontinuity ? 0x80 : 0x00);
    rm->discontinuity = 0;
    p[o++] = pcr >> 25;
    p[o++] = pcr >> 17;
    p[o++] = pcr >> 9;
    p[o++] = pcr >> 1;
    p[o++] = ((pcr & 1) << 7) | 0x7e;
    p[o++] = 0;
  }
  memset(p + o, 0xff, af - o);
}

/* whole audio frames as a PES packet in the audio PID: it has their PTS,
 * its first TS packet the PCR. Or (rds) UECP frames in the PID for RDS, with
 * the PTS of the audio they came with */
static void
rtp_mpa_pes ( rtp_mpa_t *rm, const uint8_t *a, size_t alen, int rds )
{
  const int pid = rds ? RTP_MPA_PID_RDS : RTP_MPA_PID_AUDIO;
  uint8_t *cc = rds ? &rm->cc_rds : &rm->cc_audio;
  uint8_t hdr[RTP_MPA_PES_HEADER];
  uint8_t p[188];
  size_t hpos = 0;
  size_t left = RTP_MPA_PES_HEADER + alen;
  size_t n;
  size_t k;
  size_t af;
  int first = 1;

  rtp_mpa_pes_header(rm, hdr, rds ? 0xbd : 0xc0, alen);
  while (left > 0) {
    /* the adaptation field: the PCR, and what the last packet has too much */
    af = first && !rds ? 8 : 0;
    n = left < 184 - af ? left : 184 - af;
    af = 184 - n;
    p[0] = 0x47;
    p[1] = (first ? 0x40 : 0x00) | (pid >> 8);
    p[2] = pid & 0xff;
    p[3] = (af ? 0x30 : 0x10) | ((*cc)++ & 0x0f);
    if (af)
      rtp_mpa_adaptation(rm, p + 4, af, first && !rds);
    /* of the PES header first */
    k = RTP_MPA_PES_HEADER - hpos < n ? RTP_MPA_PES_HEADER - hpos : n;
    memcpy(p + 4 + af, hdr + hpos, k);
    hpos += k;
    memcpy(p + 4 + af + k, a, n - k);
    a += n - k;
    left -= n;
    first = 0;
    rm->cb(rm->opaque, p, 188);
  }
}

/* a later part of the frame that began (the same time stamp, the offset
 * where the last one ended), else that frame is lost; the frame goes out
 * when it is whole */
static void
rtp_mpa_fragment ( rtp_mpa_t *rm, const uint8_t *a, size_t len, size_t frag, uint32_t ts )
{
  if (rm->flen == 0 || ts != rm->rtp_ts || frag != rm->have || len > rm->flen - rm->have) {
    rm->flen = 0;
    return;
  }
  memcpy(rm->frame + rm->have, a, len);
  rm->have += len;
  if (rm->have < rm->flen)
    return;
  rm->flen = 0;
  rtp_mpa_pes(rm, rm->frame, rm->have, 0);
}

/* the CRC of a UECP frame (CCITT, x^16 + x^12 + x^5 + 1, from 0xffff,
 * inverted) */
static uint16_t
rtp_mpa_uecp_crc ( const uint8_t *d, size_t n )
{
  uint16_t c = 0xffff;
  size_t i;

  for (i = 0; i < n; i++) {
    c = (uint16_t)((c >> 8) | (c << 8));
    c ^= d[i];
    c ^= (c & 0xff) >> 4;
    c ^= (uint16_t)(c << 12);
    c ^= (uint16_t)((c & 0xff) << 5);
  }
  return c ^ 0xffff;
}

/* a UECP frame as it was sent (0xfe ... 0xff): one that is whole (its
 * length, its CRC) and for every encoder (site and encoder address 0) is a
 * PES packet of the stream for RDS. A frame for one site is for the encoder
 * of one transmitter, and which one this audio goes to nothing tells */
static void
rtp_mpa_uecp_frame ( rtp_mpa_t *rm, const uint8_t *f, size_t n )
{
  uint8_t u[RTP_MPA_UECP_MAX];
  size_t l = 0;
  size_t i;

  for (i = 1; i + 1 < n; i++) {
    if (f[i] == 0xfd) {
      if (++i + 1 >= n || f[i] > 2) {
        rm->st.rds_broken++;
        return;
      }
      u[l++] = 0xfd + f[i];
    } else {
      u[l++] = f[i];
    }
  }
  /* the address, the sequence counter, the length of the message, the CRC */
  if (l < 6 || u[3] != l - 6 || rtp_mpa_uecp_crc(u, l - 2) != ((u[l - 2] << 8) | u[l - 1])) {
    rm->st.rds_broken++;
    return;
  }
  if (u[0] || u[1]) {
    rm->st.rds_other++;
    return;
  }
  rm->st.rds_frames++;
  rtp_mpa_pes(rm, f, n, 1);
}

/* bytes of the serial line: the UECP frames in them */
static void
rtp_mpa_serial ( rtp_mpa_t *rm, const uint8_t *d, size_t n )
{
  size_t i;

  for (i = 0; i < n; i++) {
    if (d[i] == 0xfe) {
      rm->uecp[0] = 0xfe;
      rm->uecp_len = 1;
    } else if (rm->uecp_len) {
      if (rm->uecp_len == RTP_MPA_UECP_MAX) {
        rm->uecp_len = 0;
        rm->st.rds_broken++;
        continue;
      }
      rm->uecp[rm->uecp_len++] = d[i];
      if (d[i] == 0xff) {
        rtp_mpa_uecp_frame(rm, rm->uecp, rm->uecp_len);
        rm->uecp_len = 0;
      }
    }
  }
}

/* the header extension of a packet: a number of elements (32 bits), each a
 * type, a length and as many bytes. The serial data (*data, *len) is in the
 * element of type 1: the number of the piece (a piece is sent in every
 * packet until the next one is there), 16 bits of its length, 16 bits, the
 * bytes. 1: the extension has such an element */
static int
rtp_mpa_ext_serial ( const uint8_t *x, size_t n, uint8_t *count, const uint8_t **data,
                     size_t *len )
{
  uint32_t elems;
  size_t p = 8;
  size_t l;

  if (n < 8 || ((x[0] << 8) | x[1]) != RTP_MPA_EXT_ID)
    return 0;
  elems = ((uint32_t)x[4] << 24) | ((uint32_t)x[5] << 16) | ((uint32_t)x[6] << 8) | x[7];
  for (; elems > 0 && p + 2 <= n; elems--, p += 2 + l) {
    l = x[p + 1];
    if (l > n - p - 2)
      return 0;
    if (x[p] != RTP_MPA_EXT_SERIAL)
      continue;
    if (l < 5 || (((size_t)x[p + 3] << 8) | x[p + 4]) > l - 5)
      return 0;
    *count = x[p + 2];
    *data = x + p + 7;
    *len = ((size_t)x[p + 3] << 8) | x[p + 4];
    return 1;
  }
  return 0;
}

void
rtp_mpa_packet ( rtp_mpa_t *rm, const uint8_t *d, size_t n )
{
  const uint8_t *ext = NULL;
  const uint8_t *ser = NULL;
  size_t extlen = 0;
  size_t serlen = 0;
  size_t off;
  size_t xoff;
  size_t len;
  size_t end;
  size_t flen = 0;
  uint32_t ts;
  uint32_t ssrc;
  uint32_t clock = 90000;
  uint32_t rate = 0;
  uint32_t samples;
  uint32_t c;
  uint16_t seq;
  int32_t step;
  int frag = 0;
  int rds;
  uint8_t stype;
  uint8_t count = 0;

  if (rtp_mpa_payload(d, n, &off, &len, &frag)) {
    stype = 0;                  /* of a frame that begins: below */
  } else if (rtp_adts_payload(d, n, &off, &len, &rate, &samples)) {
    stype = 0x0f;
  } else if (rtp_loas_payload(d, n, &off, &len, &rate, &samples)) {
    stype = 0x11;
    if (rate)
      rm->loas_rate = rate;
    rate = rm->loas_rate;
  } else {
    return;
  }
  ts   = ((uint32_t)d[4] << 24) | ((uint32_t)d[5] << 16) | ((uint32_t)d[6] << 8) | d[7];
  ssrc = ((uint32_t)d[8] << 24) | ((uint32_t)d[9] << 16) | ((uint32_t)d[10] << 8) | d[11];
  if (rm->have_ts && ssrc != rm->ssrc) {
    rm->discontinuity = 1;
    rm->flen = 0;
  }
  rm->ssrc = ssrc;
  if (frag) {
    rtp_mpa_fragment(rm, d + off, len, frag, ts);
    return;
  }
  if (stype) {
    /* AAC: the clock of the time stamps is what two packets in a row tell,
     * by the samples of the first and the sampling frequency (in LATM that
     * is in a configuration, which not every frame has). Nothing goes out
     * before it is known */
    seq = (d[2] << 8) | d[3];
    if (rate != rm->aac_rate)
      rm->aac_clock = 0;
    if (rate && rm->aac_have && seq == (uint16_t)(rm->aac_seq + 1) && rate == rm->aac_rate &&
        (c = rtp_aac_clock(rate, rm->aac_samples, ts - rm->aac_ts)) != 0)
      rm->aac_clock = c;
    rm->aac_have = 1;
    rm->aac_seq = seq;
    rm->aac_ts = ts;
    rm->aac_rate = rate;
    rm->aac_samples = samples;
    if (!rm->aac_clock)
      return;
    clock = rm->aac_clock;
    /* (its extension; the audio stays where the payload said: after the
     * header of RFC 2250, if it has one) */
    rtp_mpa_header(d, n, &xoff, &end, &ext, &extlen);
  }

  /* another clock (the sampling frequency of AAC changed, or the kind of
   * audio): its time stamps are a time line of their own */
  if (rm->clock && clock != rm->clock) {
    rm->have_ts = 0;
    rm->discontinuity = 1;
  }
  /* the time stamp wraps after 13 hours (90 kHz), the PTS after 26 */
  if (rm->have_ts) {
    step = (int32_t)(ts - rm->rtp_ts);
    if (step < 0 || (uint32_t)step > RTP_MPA_TS_JUMP * clock)
      rm->discontinuity = 1;
    rm->ticks += step;
  } else {
    rm->ticks = ts;
  }
  rm->pts = clock == 90000 ? rm->ticks : rm->ticks * 90000 / clock;
  rm->rtp_ts = ts;
  if (stype == 0)
    stype = ((d[off + 1] >> 3) & 3) != 3 ? 0x04 : 0x03;
  rds = (ext && rtp_mpa_ext_serial(ext, extlen, &count, &ser, &serlen)) || rm->rds;
  if (stype != rm->stype || clock != rm->clock || rds != rm->rds) {
    if (rm->stype)
      rm->pmt_version++;
    rm->stype = stype;
    rm->clock = clock;
    rm->rds = rds;
    rtp_mpa_build_pmt(rm);
    rm->have_ts = 0;            /* the tables now */
  }
  if (!rm->have_ts || rm->pts - rm->psi_pts >= RTP_MPA_PSI_STEP) {
    rtp_mpa_table(rm, rm->pat, &rm->cc_pat);
    rtp_mpa_table(rm, rm->pmt, &rm->cc_pmt);
    rtp_mpa_table(rm, rm->sdt, &rm->cc_sdt);
    rm->psi_pts = rm->pts;
  }
  rm->have_ts = 1;
  /* whole frames, or the first part of one that is larger than a packet
   * (of a frame in the free format the length is not known: its later parts
   * are left out) */
  if (stype < 0x0f)
    flen = rtp_mpa_frame_len(d + off);
  rm->flen = 0;
  if (flen > len && flen <= RTP_MPA_FRAME_MAX) {
    memcpy(rm->frame, d + off, len);
    rm->have = len;
    rm->flen = flen;
    return;
  }
  rtp_mpa_pes(rm, d + off, len, 0);

  /* a new piece of the serial data; after one that did not come, a frame
   * that began is not whole */
  if (ser && (!rm->ser_have || count != rm->ser_count)) {
    if (rm->ser_have && count != (uint8_t)(rm->ser_count + 1))
      rm->uecp_len = 0;
    rm->ser_have = 1;
    rm->ser_count = count;
    rtp_mpa_serial(rm, ser, serlen);
  }
}
