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

#include "rtp_av.h"
#include "opus_aac.h"
#include "rav_clock.h"
#include "tsmux.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RAV_OPUS_SURE   25        /* Opus packets in a row that keep to the rules */
#define RAV_H264_SURE   50        /* H.264 packets in a row, and an SPS that reads */
#define RAV_GIVE_UP     250       /* packets of a port that do not get there: it is something else */
#define RAV_SHOW_WAIT   12        /* seconds of the first stream: the other ports of the group show what they
                                   * are (a video may have an SPS only every 10 s) */
#define RAV_SYNC_WAIT   8         /* seconds of the first stream: a sender report of each */
#define RAV_SILENT      1         /* seconds of another stream: the one with the PCR has ended */
#define RAV_SOURCE_GONE 5         /* 1/5 s of another source: the one before has ended */
#define RAV_SOURCE_SURE 10        /* packets of a source, before a new one may take over at once */
#define RAV_ANEW_CALM   250       /* packets of the group since a stream last started anew: it is steady again */
#define RAV_REORDER     4         /* access units of H.264 decoded before one shown earlier, at most */
#define RAV_AU_MAX      (4 << 20) /* bytes of an access unit */

#define RAV_SID         1
#define RAV_ONID        0xff00    /* of the range for private temporary use (TS 101 162) */
#define RAV_PID_PMT     0x0100
#define RAV_PID_VIDEO   0x0101
#define RAV_PID_AUDIO   0x0102    /* and on */
#define RAV_PTS_START   900000    /* the first time of the TS: 10 s */
#define RAV_PCR_AHEAD   63000     /* the PCR this much (0.7 s) before what the PES packets show */
#define RAV_PCR_LEAST   18000     /* ... and at least this much (0.2 s) before those of every other stream */
#define RAV_PCR_MOST    (RAV_PCR_AHEAD + RAV_APART * 90000)   /* the PCR is never more than this before them */
#define RAV_PCR_SLACK   9000      /* a stream within this (0.1 s) of RAV_PCR_LEAST still needs the PCR where it is */
#define RAV_PCR_CALM    (60 * 90000)  /* no stream needed it for a minute: the PCR goes back to RAV_PCR_AHEAD ... */
#define RAV_PCR_EASE    200       /* ... by 1/200 of the time that passes (it runs 0.5 % fast meanwhile) */
#define RAV_PSI_EVERY   9000      /* PAT and PMT every 100 ms ... */
#define RAV_SDT_EVERY   90000     /* ... the SDT every second (of the PCR) */

static uint32_t
rav_be32 ( const uint8_t *p )
{
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* **************************************************************************
 * Opus, H.264
 * *************************************************************************/

/* the length of a frame as RFC 6716 3.2.1 codes it: its bytes (1 or 2)
 * used, 0 when it does not fit */
static size_t
rav_opus_len ( const uint8_t *p, size_t n, size_t *len )
{
  if (n < 1)
    return 0;
  if (p[0] < 252) {
    *len = p[0];
    return 1;
  }
  if (n < 2)
    return 0;
  *len = (size_t)p[1] * 4 + p[0];
  return 2;
}

int
rav_opus_samples ( const uint8_t *p, size_t n, int *stereo )
{
  /* the samples (48 kHz) of a frame by the configuration (Table 2) */
  static const int dur[32] = {
    480, 960, 1920, 2880, 480, 960, 1920, 2880, 480, 960, 1920, 2880,   /* SILK */
    480, 960, 480, 960,                                                 /* Hybrid */
    120, 240, 480, 960, 120, 240, 480, 960, 120, 240, 480, 960, 120, 240, 480, 960  /* CELT */
  };
  int frame;
  size_t off = 1;
  size_t l;
  size_t k;
  size_t total;
  size_t padding = 0;
  int count;
  int i;

  if (n < 1)
    return 0;
  frame = dur[p[0] >> 3];
  *stereo = (p[0] >> 2) & 1;
  switch (p[0] & 3) {
  case 0:                       /* one frame */
    return n - 1 <= 1275 ? frame : 0;
  case 1:                       /* two of the same size */
    return (n - 1) % 2 == 0 && (n - 1) / 2 <= 1275 ? 2 * frame : 0;
  case 2:                       /* two, the first one's length given */
    k = rav_opus_len(p + 1, n - 1, &l);
    if (k == 0 || l > 1275 || 1 + k + l > n || n - 1 - k - l > 1275)
      return 0;
    return 2 * frame;
  default:                      /* any number: the frame count byte */
    if (n < 2)
      return 0;
    count = p[1] & 0x3f;
    off = 2;
    if (count == 0 || count * frame > 5760)
      return 0;                 /* none, or more than 120 ms */
    if (p[1] & 0x40) {          /* padding: its length, 255 meaning 254 and more */
      do {
        if (off >= n)
          return 0;
        padding += p[off] == 255 ? 254 : p[off];
      } while (p[off++] == 255);
    }
    if (off + padding > n)
      return 0;
    total = n - off - padding;
    if (p[1] & 0x80) {          /* VBR: the lengths of all but the last */
      for (i = 0; i < count - 1; i++) {
        k = rav_opus_len(p + off, total, &l);
        if (k == 0 || l > 1275 || k + l > total)
          return 0;
        off += k;
        total -= k + l;
      }
      return total <= 1275 ? count * frame : 0;
    }
    return total % (size_t)count == 0 && total / (size_t)count <= 1275 ? count * frame : 0;
  }
}

/* the bits of a NAL unit without its emulation prevention bytes */
typedef struct rav_bits {
  uint8_t b[256];
  size_t  n;              /* bytes */
  size_t  pos;            /* bits read */
  int     over;           /* read past the end */
} rav_bits_t;

static int
rav_bit ( rav_bits_t *r )
{
  int v;

  if (r->pos >= r->n * 8) {
    r->over = 1;
    return 0;
  }
  v = (r->b[r->pos >> 3] >> (7 - (r->pos & 7))) & 1;
  r->pos++;
  return v;
}

static uint32_t
rav_bits ( rav_bits_t *r, int n )
{
  uint32_t v = 0;

  while (n-- > 0)
    v = (v << 1) | (uint32_t)rav_bit(r);
  return v;
}

static uint32_t
rav_ue ( rav_bits_t *r )
{
  int z = 0;

  while (rav_bit(r) == 0 && !r->over)
    if (++z > 31) {
      r->over = 1;
      return 0;
    }
  return (z == 0 ? 0 : ((1u << z) - 1) + rav_bits(r, z));
}

static int32_t
rav_se ( rav_bits_t *r )
{
  const uint32_t k = rav_ue(r);

  return (k & 1) ? (int32_t)((k + 1) / 2) : -(int32_t)(k / 2);
}

int
rav_h264_sps ( const uint8_t *nal, size_t n, rav_sps_t *s )
{
  rav_bits_t r;
  size_t i;
  uint32_t profile, level, chroma = 1, poc, mbw, mbh, crop[4] = { 0, 0, 0, 0 };
  uint64_t cut_w, cut_h;
  int32_t delta;
  int frame_mbs_only, k, j, last, next, lists;

  if (n < 4 || (nal[0] & 0x1f) != 7)
    return 0;
  memset(&r, 0, sizeof(r));
  for (i = 1; i < n && r.n < sizeof(r.b); i++) {
    if (i + 2 < n && nal[i] == 0 && nal[i + 1] == 0 && nal[i + 2] == 3) {
      r.b[r.n++] = 0;
      if (r.n < sizeof(r.b))
        r.b[r.n++] = 0;
      i += 2;
      continue;
    }
    r.b[r.n++] = nal[i];
  }
  profile = rav_bits(&r, 8);
  rav_bits(&r, 8);              /* the constraint flags */
  level = rav_bits(&r, 8);
  rav_ue(&r);                   /* seq_parameter_set_id */
  switch (profile) {
  case 100: case 110: case 122: case 244: case 44: case 83: case 86:
  case 118: case 128: case 138: case 139: case 134: case 135:
    chroma = rav_ue(&r);
    if (chroma == 3)
      rav_bit(&r);
    rav_ue(&r);                 /* the bit depths */
    rav_ue(&r);
    rav_bit(&r);
    if (rav_bit(&r)) {          /* scaling matrices */
      lists = chroma != 3 ? 8 : 12;
      for (k = 0; k < lists; k++)
        if (rav_bit(&r))
          for (j = 0, last = next = 8; j < (k < 6 ? 16 : 64); j++) {
            if (next) {
              delta = rav_se(&r);
              if (delta < -128 || delta > 127)
                return 0;       /* delta_scale has no other values */
              next = (last + delta + 256) % 256;
            }
            last = next ? next : last;
          }
    }
    break;
  case 66: case 77: case 88:
    break;
  default:
    return 0;
  }
  rav_ue(&r);                   /* log2_max_frame_num */
  poc = rav_ue(&r);
  if (poc == 0) {
    rav_ue(&r);
  } else if (poc == 1) {
    rav_bit(&r);
    rav_se(&r);
    rav_se(&r);
    for (k = (int)rav_ue(&r); k > 0 && !r.over; k--)
      rav_se(&r);
  }
  rav_ue(&r);                   /* max_num_ref_frames */
  rav_bit(&r);
  mbw = rav_ue(&r) + 1;
  mbh = rav_ue(&r) + 1;
  frame_mbs_only = rav_bit(&r);
  if (!frame_mbs_only)
    rav_bit(&r);
  rav_bit(&r);
  if (rav_bit(&r)) {            /* cropping */
    crop[0] = rav_ue(&r);
    crop[1] = rav_ue(&r);
    crop[2] = rav_ue(&r);
    crop[3] = rav_ue(&r);
  }
  if (r.over || chroma > 3 || level < 9 || level > 62 || mbw > 512 || mbh > 512)
    return 0;
  s->profile = (int)profile;
  s->level = (int)level;
  /* the cropping is in units of 2 luma samples (4:2:0; 1 in 4:4:4 and
   * monochrome), vertically twice that for fields */
  k = chroma == 0 || chroma == 3 ? 1 : 2;
  cut_w = (uint64_t)k * ((uint64_t)crop[0] + crop[1]);
  cut_h = (uint64_t)(chroma == 1 ? 2 : 1) * (2 - frame_mbs_only) * ((uint64_t)crop[2] + crop[3]);
  /* Cropping cannot take away the whole picture. */
  if (cut_w >= mbw * 16 || cut_h >= (uint64_t)(2 - frame_mbs_only) * mbh * 16)
    return 0;
  s->width = (int)(mbw * 16 - cut_w);
  s->height = (int)((2 - frame_mbs_only) * mbh * 16 - cut_h);
  return s->width >= 16 && s->height >= 16;
}

/* the payload is one of RFC 6184 in the non-interleaved mode: a single NAL
 * unit, a STAP-A, an FU-A; an SPS in it to *sps */
static int
rav_h264_ok ( const uint8_t *p, size_t n, const uint8_t **sps, size_t *sps_len )
{
  const int t = p[0] & 0x1f;
  size_t off;
  size_t l;
  int count = 0;

  if (n < 1 || (p[0] & 0x80))
    return 0;
  if (t >= 1 && t <= 23) {
    if (t == 7) {
      *sps = p;
      *sps_len = n;
    }
    return 1;
  }
  if (t == 24) {
    for (off = 1; off + 2 <= n; off += l, count++) {
      l = (size_t)((p[off] << 8) | p[off + 1]);
      off += 2;
      if (l == 0 || off + l > n || (p[off] & 0x80) || (p[off] & 0x1f) == 0 || (p[off] & 0x1f) > 23)
        return 0;
      if ((p[off] & 0x1f) == 7) {
        *sps = p + off;
        *sps_len = l;
      }
    }
    return off == n && count > 0;
  }
  if (t == 28)
    return n >= 3 && (p[1] & 0xc0) != 0xc0 && !(p[1] & 0x20) &&
           (p[1] & 0x1f) >= 1 && (p[1] & 0x1f) <= 23;
  return 0;
}

rav_kind_t
rav_detect_feed ( rav_detect_t *dt, const rtp_packet_t *r )
{
  const uint8_t *sps = NULL;
  size_t sps_len = 0;
  int stereo = 0;
  int samples = 0;
  int same;

  dt->packets++;
  if (dt->kind != RAV_NONE)
    return dt->kind;
  same = dt->have && r->ssrc == dt->ssrc && r->pt == dt->pt && r->seq == (uint16_t)(dt->seq + 1);
  if (r->pt < 96) {             /* a static payload type names something else */
    dt->opus_good = dt->h264_good = 0;
  } else {
    /* Opus: a packet of RFC 6716, the next one as much later as it lasts */
    samples = rav_opus_samples(r->pl, r->pll, &stereo);
    if (samples == 0) {
      dt->opus_good = 0;
    } else if (same && dt->opus_samples) {
      if (r->ts - dt->ts == (uint32_t)dt->opus_samples) {
        dt->opus_good++;
        dt->stereo |= stereo;
      } else {
        dt->opus_good = 0;
      }
    }
    /* H.264: the payload formats of RFC 6184, a time stamp that stays in an
     * access unit and changes after its last packet (the marker) */
    if (!rav_h264_ok(r->pl, r->pll, &sps, &sps_len)) {
      dt->h264_good = 0;
    } else {
      if (same) {
        if (dt->marker ? r->ts != dt->ts : r->ts == dt->ts)
          dt->h264_good++;
        else
          dt->h264_good = 0;
      }
      if (sps && rav_h264_sps(sps, sps_len, &dt->sps))
        dt->sps_read = 1;
    }
  }
  dt->have = 1;
  dt->pt = r->pt;
  dt->marker = r->marker;
  dt->seq = r->seq;
  dt->ts = r->ts;
  dt->ssrc = r->ssrc;
  dt->opus_samples = samples;
  if (dt->opus_good >= RAV_OPUS_SURE)
    dt->kind = RAV_OPUS;
  else if (dt->h264_good >= RAV_H264_SURE && dt->sps_read)
    dt->kind = RAV_H264;
  return dt->kind;
}

static const char *
rav_profile ( int p )
{
  switch (p) {
  case 66:  return "Baseline";
  case 77:  return "Main";
  case 88:  return "Extended";
  case 100: return "High";
  case 110: return "High 10";
  case 122: return "High 4:2:2";
  case 244: return "High 4:4:4";
  default:  return NULL;
  }
}

void
rav_detect_text ( char *buf, size_t len, const rav_detect_t *dt, const uint16_t *ports, int n )
{
  size_t o = 0;
  int audio = 0;
  int i;

  buf[0] = '\0';
  for (i = 0; i < n && o < len; i++) {
    const char *sep = o ? ", " : "";
    if (dt[i].kind == RAV_H264) {
      const char *p = rav_profile(dt[i].sps.profile);
      if (p)
        o += (size_t)snprintf(buf + o, len - o, "%sH.264 %s@%d.%d %dx%d (port %u)", sep, p,
                              dt[i].sps.level / 10, dt[i].sps.level % 10,
                              dt[i].sps.width, dt[i].sps.height, ports[i]);
      else
        o += (size_t)snprintf(buf + o, len - o, "%sH.264 profile %d %dx%d (port %u)", sep,
                              dt[i].sps.profile, dt[i].sps.width, dt[i].sps.height, ports[i]);
    } else if (dt[i].kind == RAV_OPUS) {
      o += (size_t)snprintf(buf + o, len - o, "%sOpus %s (port %u)", sep,
                            dt[i].stereo ? "stereo" : "mono", ports[i]);
      audio = 1;
    }
  }
  if (audio && o < len)
    snprintf(buf + o, len - o, "; the audio as AAC");
}

/* **************************************************************************
 * The TS of a group
 * *************************************************************************/

typedef struct rav_track {
  rav_t       *rv;
  uint16_t     port;
  rav_detect_t dt;
  rav_kind_t   kind;          /* RAV_NONE: not certain (yet) */
  int          in_pmt;
  uint16_t     pid;
  ts_pes_t     pes;
  int          off;           /* left out of the TS */

  /* its source: the one it has; one that may take over from it (the first
   * packet since the last one of it); the one it had before */
  uint8_t      pt;
  unsigned     source_n;      /* packets of it */
  int          other_set;
  uint8_t      other_pt;
  uint32_t     other_ssrc;
  uint32_t     other_ts;
  int          left_set;
  uint32_t     left_ssrc;

  rtp_seq_t    seq;
  rav_clock_t  ck;
  int64_t      sure_ext;      /* when it was certain */
  uint64_t     heard;         /* its last packet, by the count of the group's ... */
  uint64_t     anew;          /* ... and where its time stamps started anew, */
  int64_t      anew_ext;      /* ... its time there */
  unsigned     anew_run;      /* how often they started anew in close succession */
  int          told_apart;    /* since then: its reports do not fit the others' */
  int          beside_set;    /* since the stream with the PCR was last heard: */
  int64_t      beside_at;     /* ... its last time, and how much of it came */
  int64_t      beside;

  /* H.264: the access unit being put together, in Annex B */
  uint8_t     *au;
  size_t       au_len;
  size_t       au_cap;
  int          au_open;
  int64_t      au_ext;
  int          au_idr;
  int          au_drop;
  int          fu_open;       /* a NAL unit of FU-A fragments is open: from fu_start */
  size_t       fu_start;
  int64_t      pbuf[RAV_REORDER + 1];   /* the last PTS, smallest first: the DTS */
  int          pbuf_set;
  int64_t      last_dts;
  int          have_dts;

  /* Opus */
  opus_aac_t  *aac;
  int          channels;
} rav_track_t;

struct rav {
  uint16_t     tsid;
  char         name[128];
  rav_out_t    out;
  rav_log_t    log;
  void        *opaque;
  rav_track_t  tr[RAV_PORTS];
  int          ntr;
  rav_track_t *pcr;           /* the stream the TS is timed by (its PCR): set at the start */
  int          started;
  uint64_t     packets;       /* of its streams */
  int          wanted;        /* the sounds someone takes: a bit each by its PID */
  uint8_t      pmt_version;
  int          pmt_due;
  uint8_t      cc_pat, cc_pmt, cc_sdt;
  int          have_psi;
  int64_t      last_psi;
  int64_t      last_sdt;
  int          have_pcr;
  int64_t      last_pcr;
  int64_t      pcr_dts;       /* the latest DTS of the stream with the PCR */
  int64_t      pcr_ahead;     /* how far the PCR is before that DTS: RAV_PCR_AHEAD, or more for a stream
                               * that arrives later than the one with the PCR */
  int64_t      pcr_tight;     /* that DTS when another stream last needed the PCR as far back as it is */
  int64_t      pcr_rest;      /* on the way back: time that passed and is not counted yet */
  uint64_t     lost;
  uint64_t     errors;
  uint8_t      sec[TS_SECTION_MAX];
};

static void
rav_logf ( rav_t *rv, int level, const char *fmt, ... ) __attribute__((format(printf, 3, 4)));

static void
rav_logf ( rav_t *rv, int level, const char *fmt, ... )
{
  char msg[256];
  va_list ap;

  if (rv->log == NULL)
    return;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);
  rv->log(rv->opaque, level, msg);
}

static void
rav_ts_out ( void *opaque, const uint8_t *ts, size_t len )
{
  rav_t *rv = opaque;

  rv->out(rv->opaque, ts, len);
}

rav_t *
rav_create ( uint16_t tsid, const char *name, rav_out_t out, rav_log_t log, void *opaque )
{
  rav_t *rv = calloc(1, sizeof(*rv));

  if (rv == NULL)
    return NULL;
  rv->tsid = tsid;
  snprintf(rv->name, sizeof(rv->name), "%s", name ? name : "");
  rv->out = out;
  rv->log = log;
  rv->opaque = opaque;
  rv->wanted = -1;
  rv->pcr_ahead = RAV_PCR_AHEAD;
  return rv;
}

void
rav_destroy ( rav_t *rv )
{
  int i;

  if (rv == NULL)
    return;
  for (i = 0; i < rv->ntr; i++) {
    free(rv->tr[i].au);
    opus_aac_destroy(rv->tr[i].aac);
  }
  free(rv);
}

void
rav_get_stats ( const rav_t *rv, rav_stats_t *st )
{
  int i;

  st->lost = rv->lost;
  st->errors = rv->errors;
  for (i = 0; i < rv->ntr; i++)
    if (rv->tr[i].aac)
      st->errors += opus_aac_errors(rv->tr[i].aac);
}

static void
rav_track_setup ( rav_t *rv, rav_track_t *t )
{
  t->kind = t->dt.kind;
  t->pt = t->dt.pt;
  if (t->kind == RAV_H264) {
    t->ck.rtp.rate = 90000;
    t->pes.stream_id = 0xe0;
    rav_logf(rv, 6, "port %u: H.264 %dx%d", t->port, t->dt.sps.width, t->dt.sps.height);
  } else {
    t->ck.rtp.rate = 48000;
    t->pes.stream_id = 0xc0;
    t->channels = t->dt.stereo ? 2 : 1;
    rav_logf(rv, 6, "port %u: Opus, %s", t->port, t->dt.stereo ? "stereo" : "mono");
  }
}

static void rav_aac_out ( void *opaque, const uint8_t *adts, size_t len, int64_t t48 );

/* a stream into the PMT: one video, RAV_AUDIO_MAX sounds; 0: it is left out */
static int
rav_track_on ( rav_t *rv, rav_track_t *t )
{
  uint16_t pid = t->kind == RAV_H264 ? RAV_PID_VIDEO : RAV_PID_AUDIO;
  int same = 0;
  int i;

  for (i = 0; i < rv->ntr; i++)
    if (rv->tr[i].in_pmt && rv->tr[i].kind == t->kind) {
      same++;
      pid = (uint16_t)(rv->tr[i].pid >= pid ? rv->tr[i].pid + 1 : pid);
    }
  t->off = 1;
  if (same >= (t->kind == RAV_H264 ? 1 : RAV_AUDIO_MAX)) {
    rav_logf(rv, 5, "port %u: left out, the TS has %d of its kind", t->port, same);
    return 0;
  }
  if (t->kind == RAV_OPUS && (t->aac = opus_aac_create(t->channels, rav_aac_out, t)) == NULL) {
    rav_logf(rv, 3, "port %u: no Opus decoder or AAC encoder in libavcodec", t->port);
    return 0;
  }
  t->off = 0;
  t->pid = t->pes.pid = pid;
  t->in_pmt = 1;
  rv->pmt_due = 1;
  return 1;
}

/* a stream was moved in the TS by so many ticks, or goes on there after a
 * break */
static void
rav_moved ( rav_t *rv, rav_track_t *t, int64_t ticks )
{
  if (t == rv->pcr)
    t->pes.discontinuity = 1;
  t->pbuf_set = 0;
  t->au_ext += ticks;
}

/* a stream beside another one by their sender reports: 1 when it is */
static int
rav_sync_to ( rav_t *rv, rav_track_t *t, const rav_track_t *base )
{
  const int64_t was = t->ck.rtp.ext_max;
  double apart;

  switch (rav_clock_sync(&t->ck, &base->ck, &apart)) {
  case RAV_SYNC_DONE:
    rav_moved(rv, t, t->ck.rtp.ext_max - was);
    t->told_apart = 0;
    rav_logf(rv, 6, "port %u: timed by its sender report", t->port);
    return 1;
  case RAV_SYNC_APART:
    if (!t->told_apart)
      rav_logf(rv, 5, "port %u: the clock of its sender reports is %.0f s off that of port %u: timed by when it came",
               t->port, apart, base->port);
    t->told_apart = 1;
    return 0;
  default:
    return 0;
  }
}

/* the streams not known to be where they belong, put there when the sender
 * reports tell: each beside the stream with the PCR; that one, when it
 * started anew, beside another that went on - with none for a second, it
 * stays and the others go by it. (A stream not heard since this one started
 * anew may have started anew as well: nothing can be told from it yet) */
static void
rav_sync ( rav_t *rv )
{
  rav_track_t *const p = rv->pcr;
  int others = 0;
  int i;

  if (p == NULL || (!p->ck.placed && !p->ck.sr.set))
    return;
  for (i = 0; i < rv->ntr && !p->ck.placed; i++) {
    const rav_track_t *o = &rv->tr[i];
    if (o != p && o->ck.placed && o->heard > p->anew) {
      others++;
      rav_sync_to(rv, p, o);
    }
  }
  if (!p->ck.placed) {
    if (others || p->ck.rtp.ext_max - p->anew_ext < (int64_t)RAV_SILENT * p->ck.rtp.rate)
      return;
    for (i = 0; i < rv->ntr; i++)
      rv->tr[i].ck.placed = &rv->tr[i] == p;
  }
  for (i = 0; i < rv->ntr; i++) {
    rav_track_t *t = &rv->tr[i];
    if (t->ck.anchored && !t->ck.placed && p->heard > t->anew)
      rav_sync_to(rv, t, p);
  }
}

/* the place of a stream in the TS, at a packet of it: where the stream with
 * the PCR is now (rav_sync() does better) */
static void
rav_anchor ( rav_t *rv, rav_track_t *t )
{
  rav_clock_anchor(&t->ck, rav_clock_now(&rv->pcr->ck));
  rav_sync(rv);
  if (!t->ck.placed && !t->told_apart)
    rav_logf(rv, 6, "port %u: no sender report of it yet, timed by when it came", t->port);
}

/* the TS starts: the stream it is timed by (the first Opus one, else the
 * video) and the others known by now, each placed at its next packet */
static void
rav_start ( rav_t *rv )
{
  rav_track_t *t;
  int n = 0;
  int i;
  int k;

  rv->started = 1;
  for (k = RAV_OPUS; k >= RAV_H264 && rv->pcr == NULL; k--)
    for (i = 0; i < rv->ntr && rv->pcr == NULL; i++) {
      t = &rv->tr[i];
      if (t->kind == (rav_kind_t)k && rav_track_on(rv, t))
        rv->pcr = t;
    }
  if (rv->pcr == NULL)
    return;                     /* nothing can run */
  rav_clock_anchor(&rv->pcr->ck, RAV_PTS_START);
  rv->pcr->ck.placed = 1;
  for (i = 0; i < rv->ntr; i++) {
    t = &rv->tr[i];
    if (t->kind != RAV_NONE && !t->in_pmt && !t->off)
      rav_track_on(rv, t);
    n += t->in_pmt;
  }
  rav_logf(rv, 6, "%d stream%s, the PCR with port %u", n, n == 1 ? "" : "s", rv->pcr->port);
}

/* a packet of a stream that has no place yet: one known at the start gets
 * it; one certain since joins when it and the stream with the PCR had a
 * sender report, or it waited long enough */
static void
rav_join ( rav_t *rv, rav_track_t *t )
{
  if (!t->in_pmt) {
    if (!(t->ck.sr.set && rv->pcr->ck.sr.set) &&
        t->ck.rtp.ext_max - t->sure_ext < (int64_t)RAV_SYNC_WAIT * t->ck.rtp.rate)
      return;
    if (!rav_track_on(rv, t))
      return;
    rav_logf(rv, 6, "port %u joins", t->port);
  }
  rav_anchor(rv, t);
}

/* the TS starts when the ports have shown what they are and - with more
 * than one stream - each had a sender report, or the first one waited long
 * enough */
static void
rav_try_start ( rav_t *rv )
{
  double waited = 0;
  double w;
  int pending = 0;
  int sure = 0;
  int sr = 1;
  int i;

  if (rv->started)
    return;
  for (i = 0; i < rv->ntr; i++) {
    const rav_track_t *t = &rv->tr[i];
    if (t->kind == RAV_NONE) {
      /* not yet: one that keeps to RFC 6184 waits for its SPS */
      pending |= t->dt.packets < RAV_GIVE_UP || t->dt.h264_good >= RAV_H264_SURE;
    } else {
      sure++;
      sr &= t->ck.sr.set;
      w = (double)(t->ck.rtp.ext_max - t->sure_ext) / t->ck.rtp.rate;
      if (w > waited)
        waited = w;
    }
  }
  if (sure == 0 || (pending && waited < RAV_SHOW_WAIT) || (sure > 1 && !sr && waited < RAV_SYNC_WAIT))
    return;
  rav_start(rv);
}

static void
rav_psi ( rav_t *rv )
{
  ts_es_t es[RAV_PORTS];
  size_t n;
  int c = 0;
  int i;
  /* by the times of the stream with the PCR, not by the PCR: that one stands
   * still while it is held back for a late stream */
  const int64_t now = rv->pcr_dts;

  /* (also when the time went back) */
  if (rv->have_psi && !rv->pmt_due && now >= rv->last_psi && now - rv->last_psi < RAV_PSI_EVERY)
    return;
  if (rv->pmt_due && rv->have_psi)
    rv->pmt_version = (uint8_t)((rv->pmt_version + 1) & 0x1f);
  /* the stream of the PCR first: ts_pmt() takes the PCR from it */
  if (rv->pcr->in_pmt) {
    es[c].pid = rv->pcr->pid;
    es[c].type = rv->pcr->kind == RAV_H264 ? 0x1b : 0x0f;
    es[c].lang[0] = '\0';
    c++;
  }
  for (i = 0; i < rv->ntr; i++) {
    const rav_track_t *t = &rv->tr[i];
    if (!t->in_pmt || t == rv->pcr)
      continue;
    es[c].pid = t->pid;
    es[c].type = t->kind == RAV_H264 ? 0x1b : 0x0f;
    es[c].lang[0] = '\0';
    c++;
  }
  n = ts_pat(rv->sec, rv->tsid, RAV_SID, RAV_PID_PMT);
  ts_section_out(rv->sec, n, TS_PID_PAT, &rv->cc_pat, rav_ts_out, rv);
  n = ts_pmt(rv->sec, RAV_SID, es, c, rv->pmt_version);
  ts_section_out(rv->sec, n, RAV_PID_PMT, &rv->cc_pmt, rav_ts_out, rv);
  if (!rv->have_psi || now < rv->last_sdt || now - rv->last_sdt >= RAV_SDT_EVERY) {
    uint8_t type = 0x0a;        /* advanced codec digital radio sound */
    for (i = 0; i < rv->ntr; i++)
      if (rv->tr[i].in_pmt && rv->tr[i].kind == RAV_H264)
        type = rv->tr[i].dt.sps.height > 576 ? 0x19 : 0x16;   /* AVC HD / SD */
    n = ts_sdt(rv->sec, rv->tsid, RAV_ONID, RAV_SID, type, "", rv->name, 0, 0);
    ts_section_out(rv->sec, n, TS_PID_SDT, &rv->cc_sdt, rav_ts_out, rv);
    rv->last_sdt = now;
  }
  rv->have_psi = 1;
  rv->pmt_due = 0;
  rv->last_psi = now;
}

/* a PES packet of a stream: the PCR with it when it is the stream the TS is
 * timed by (a while before its time: never back) */
static void
rav_pes ( rav_t *rv, rav_track_t *t, const uint8_t *d, size_t n, int64_t pts, int64_t dts, int ra )
{
  int64_t pcr = 0;
  int64_t lead;
  int64_t passed;
  const int with_pcr = t == rv->pcr;

  if (with_pcr) {
    /* No stream has needed the PCR this far back for a while: it returns to
     * its usual place in small steps, so that it never jumps. */
    if (rv->have_pcr && rv->pcr_ahead > RAV_PCR_AHEAD && dts - rv->pcr_tight >= RAV_PCR_CALM) {
      passed = dts - rv->pcr_dts;
      if (passed > 90000)
        passed = 90000;
      if (passed > 0) {
        passed += rv->pcr_rest;
        rv->pcr_ahead -= passed / RAV_PCR_EASE;
        rv->pcr_rest = passed % RAV_PCR_EASE;
      }
      if (rv->pcr_ahead < RAV_PCR_AHEAD)
        rv->pcr_ahead = RAV_PCR_AHEAD;
    }
    rv->pcr_dts = dts;
    pcr = dts - rv->pcr_ahead;
    if (rv->have_pcr && pcr < rv->last_pcr)
      pcr = rv->last_pcr;
    rv->last_pcr = pcr;
    rv->have_pcr = 1;
  } else if (rv->have_pcr) {
    /* A stream that arrives later than the one with the PCR would have its
     * packets behind the PCR. The PCR is held back by as much as the stream
     * is late, and stays there as long as the stream needs it. */
    lead = dts - (rv->pcr_dts - rv->pcr_ahead);
    if (lead < RAV_PCR_LEAST + RAV_PCR_SLACK)
      rv->pcr_tight = rv->pcr_dts;
    if (lead < RAV_PCR_LEAST && rv->pcr_ahead < RAV_PCR_MOST) {
      rv->pcr_ahead += RAV_PCR_LEAST - lead;
      if (rv->pcr_ahead > RAV_PCR_MOST)
        rv->pcr_ahead = RAV_PCR_MOST;
    }
  }
  if (!rv->have_pcr)
    return;                     /* nothing before the first PCR */
  rav_psi(rv);
  ts_pes_out(&t->pes, d, n, (uint64_t)pts, (uint64_t)dts, with_pcr, (uint64_t)pcr, ra, rav_ts_out, rv);
}

static void
rav_aac_out ( void *opaque, const uint8_t *adts, size_t len, int64_t t48 )
{
  rav_track_t *t = opaque;
  const int64_t pts = rav_clock_pts(&t->ck, t48);

  rav_pes(t->rv, t, adts, len, pts, pts, 0);
}

/* the DTS of an access unit: the smallest of the last PTS (as libavformat
 * does for streams that carry none) - so they never go back and never come
 * after the PTS when the reordering is no deeper than RAV_REORDER. A picture
 * that is late all the same (the stream was put earlier in the TS) is shown
 * as soon as it is decoded */
static int64_t
rav_dts ( rav_track_t *t, int64_t *shown )
{
  const int64_t pts = *shown;
  int64_t dts;
  int64_t x;
  int i;

  if (!t->pbuf_set) {
    for (i = 0; i <= RAV_REORDER; i++)
      t->pbuf[i] = pts - (RAV_REORDER + 1 - i) * 3600;
    t->pbuf_set = 1;
  }
  t->pbuf[0] = pts;
  for (i = 0; i < RAV_REORDER && t->pbuf[i] > t->pbuf[i + 1]; i++) {
    x = t->pbuf[i];
    t->pbuf[i] = t->pbuf[i + 1];
    t->pbuf[i + 1] = x;
  }
  dts = t->pbuf[0];
  if (t->have_dts && dts <= t->last_dts)
    dts = t->last_dts + 1;
  if (dts > pts)
    *shown = dts;
  t->last_dts = dts;
  t->have_dts = 1;
  return dts;
}

static void
rav_au_end ( rav_t *rv, rav_track_t *t )
{
  int64_t pts;
  int64_t dts;

  if (!t->au_open)
    return;
  t->au_open = 0;
  if (t->fu_open) {             /* its last fragment did not come */
    t->au_len = t->fu_start;
    t->fu_open = 0;
    rv->errors++;
  }
  if (t->au_drop || t->au_len == 0)
    return;
  pts = rav_clock_pts(&t->ck, t->au_ext);
  dts = rav_dts(t, &pts);
  rav_pes(rv, t, t->au, t->au_len, pts, dts, t->au_idr);
}

/* bytes onto the access unit */
static int
rav_au_add ( rav_track_t *t, const uint8_t *d, size_t n, int start_code )
{
  static const uint8_t sc[4] = { 0, 0, 0, 1 };
  const size_t need = t->au_len + n + (start_code ? 4 : 0);
  uint8_t *p;
  size_t cap;

  if (need > RAV_AU_MAX) {
    t->au_drop = 1;
    return 0;
  }
  if (need > t->au_cap) {
    cap = t->au_cap ? t->au_cap : 65536;
    while (cap < need)
      cap *= 2;
    p = realloc(t->au, cap);
    if (p == NULL) {
      t->au_drop = 1;
      return 0;
    }
    t->au = p;
    t->au_cap = cap;
  }
  if (start_code) {
    memcpy(t->au + t->au_len, sc, 4);
    t->au_len += 4;
  }
  memcpy(t->au + t->au_len, d, n);
  t->au_len += n;
  return 1;
}

static void
rav_h264 ( rav_t *rv, rav_track_t *t, const rtp_packet_t *r, int64_t ext, int lost )
{
  const uint8_t *p = r->pl;
  const size_t n = r->pll;
  const int type = p[0] & 0x1f;
  uint8_t hdr;
  size_t off;
  size_t l;

  if (lost && t->fu_open) {     /* a fragment of the open NAL unit is gone */
    t->au_len = t->fu_start;
    t->fu_open = 0;
    rv->errors++;
  }
  if (t->au_open && ext != t->au_ext)
    rav_au_end(rv, t);
  if (!t->au_open) {
    t->au_open = 1;
    t->au_ext = ext;
    t->au_len = 0;
    t->au_idr = 0;
    t->au_drop = 0;
  }
  if (type >= 1 && type <= 23) {
    t->au_idr |= type == 5;
    rav_au_add(t, p, n, 1);
  } else if (type == 24) {
    for (off = 1; off + 2 <= n; off += l) {
      l = (size_t)((p[off] << 8) | p[off + 1]);
      off += 2;
      if (l == 0 || off + l > n)
        break;
      t->au_idr |= (p[off] & 0x1f) == 5;
      rav_au_add(t, p + off, l, 1);
    }
  } else if (type == 28 && n >= 2) {
    if (p[1] & 0x80) {          /* the start of a NAL unit */
      if (t->fu_open) {
        t->au_len = t->fu_start;
        rv->errors++;
      }
      t->fu_start = t->au_len;
      t->fu_open = 1;
      hdr = (uint8_t)((p[0] & 0xe0) | (p[1] & 0x1f));
      t->au_idr |= (p[1] & 0x1f) == 5;
      if (!rav_au_add(t, &hdr, 1, 1) || !rav_au_add(t, p + 2, n - 2, 0))
        t->fu_open = 0;
    } else if (t->fu_open) {
      if (!rav_au_add(t, p + 2, n - 2, 0))
        t->fu_open = 0;
    } else if (p[1] & 0x40) {
      rv->errors++;             /* the end of a NAL unit whose start did not come */
    }
    if ((p[1] & 0x40) && t->fu_open)
      t->fu_open = 0;
  }
  if (r->marker)
    rav_au_end(rv, t);
}

/* the time stamps of a stream started anew: it goes on where it was, or
 * where the others are by now, until a sender report tells better */
static void
rav_anew ( rav_t *rv, rav_track_t *t )
{
  int64_t at;
  int i;

  /* A stream whose time stamps jump with every packet would write a log line
   * for each one: restarts in close succession are logged once. */
  if (t->anew_run == 0 || rv->packets - t->anew >= RAV_ANEW_CALM)
    t->anew_run = 1;
  else if (t->anew_run < 3)
    t->anew_run++;
  t->anew = rv->packets;
  t->told_apart = 0;
  t->au_open = t->fu_open = 0;
  t->anew_ext = t->ck.rtp.ext_max;
  if (!t->ck.anchored)
    return;
  t->ck.placed = 0;
  at = rav_clock_now(&t->ck);
  for (i = 0; i < rv->ntr; i++) {
    const rav_track_t *o = &rv->tr[i];
    if (o != t && o->ck.anchored && rav_clock_now(&o->ck) > at)
      at = rav_clock_now(&o->ck);
  }
  rav_clock_move(&t->ck, at - rav_clock_now(&t->ck));
  rav_moved(rv, t, 0);
  t->anew_ext = t->ck.rtp.ext_max;
  if (t->anew_run == 1)
    rav_logf(rv, 6, "port %u: its time stamps start anew", t->port);
  else if (t->anew_run == 2)
    rav_logf(rv, 5, "port %u: its time stamps keep starting anew, not logged again until the stream is steady",
             t->port);
}

/* is a packet one of the stream's source? A new source takes over at once (a
 * video may begin with the only picture decoding can start at for a while);
 * the source left before, or another payload type, only when the present one
 * is silent - two that send side by side would take the stream from each
 * other with every packet. 0: the packet is not for the stream; 1: it is; 2:
 * the first of another source */
static int
rav_source ( rav_track_t *t, const rtp_packet_t *r )
{
  const uint32_t rate = t->ck.rtp.rate;
  const uint8_t *sps = NULL;
  size_t l = 0;
  int stereo;

  if (!t->ck.rtp.set)
    return 1;
  if (r->ssrc == t->ck.ssrc && r->pt == t->pt) {
    t->other_set = 0;
    t->source_n++;
    return 1;
  }
  if (t->kind == RAV_H264 ? !rav_h264_ok(r->pl, r->pll, &sps, &l) : !rav_opus_samples(r->pl, r->pll, &stereo))
    return 0;
  if (r->pt != t->pt || t->source_n < RAV_SOURCE_SURE || (t->left_set && r->ssrc == t->left_ssrc)) {
    if (!t->other_set || r->ssrc != t->other_ssrc || r->pt != t->other_pt || r->ts - t->other_ts > rate) {
      t->other_set = 1;
      t->other_ssrc = r->ssrc;
      t->other_pt = r->pt;
      t->other_ts = r->ts;
    }
    if (r->ts - t->other_ts < rate / RAV_SOURCE_GONE)
      return 0;
  }
  t->left_set = r->ssrc != t->ck.ssrc;
  t->left_ssrc = t->ck.ssrc;
  t->pt = r->pt;
  t->source_n = 1;
  t->other_set = 0;
  return 2;
}

/* a stream was heard: the PCR comes to it when so much came of it while
 * nothing came of the one that has it (a gap in both is none of its time) */
static void
rav_heard ( rav_t *rv, rav_track_t *t )
{
  const int64_t now = rav_clock_now(&t->ck);
  int i;

  if (t == rv->pcr) {
    for (i = 0; i < rv->ntr; i++)
      rv->tr[i].beside_set = 0;
    return;
  }
  if (!t->beside_set)
    t->beside = 0;
  else if (now > t->beside_at && now - t->beside_at < RAV_SILENT * 90000 / 2)
    t->beside += now - t->beside_at;
  t->beside_set = 1;
  t->beside_at = now;
  if (t->beside > RAV_SILENT * 90000) {
    rav_logf(rv, 5, "port %u: nothing comes of it any more, the PCR goes to port %u", rv->pcr->port, t->port);
    rv->pcr = t;
    rv->pmt_due = 1;
  }
}

/* RTCP: the sender reports (RFC 3550 6.4.1) of a compound packet */
static void
rav_rtcp ( rav_t *rv, uint16_t port, const uint8_t *d, size_t n )
{
  rav_track_t *t = NULL;
  size_t off = 0;
  size_t l;
  int i;

  for (i = 0; i < rv->ntr && t == NULL; i++)
    if (rv->tr[i].port == (uint16_t)(port - 1))
      t = &rv->tr[i];
  if (t == NULL)
    return;
  while (off + 4 <= n && (d[off] >> 6) == 2) {
    l = 4 * ((size_t)((d[off + 2] << 8) | d[off + 3]) + 1);
    if (off + l > n)
      break;
    if (d[off + 1] == 200 && l >= 28)
      rav_clock_report(&t->ck, rav_be32(d + off + 4), rav_be32(d + off + 8), rav_be32(d + off + 12),
                       rav_be32(d + off + 16));
    off += l;
  }
  rav_sync(rv);
}

void
rav_out_pids ( rav_t *rv, const uint16_t *pids, int n )
{
  int i;
  int k;

  rv->wanted = n < 0 ? -1 : 0;
  for (i = 0; i < n; i++)
    for (k = 0; k < RAV_AUDIO_MAX; k++)
      if (pids[i] == RAV_PID_AUDIO + k)
        rv->wanted |= 1 << k;
}

void
rav_datagram ( rav_t *rv, uint16_t port, const uint8_t *d, size_t n )
{
  rav_track_t *t = NULL;
  rtp_packet_t r;
  rtp_seq_kind_t seq;
  unsigned lost;
  int source;
  int samples;
  int stereo;
  int i;

  if (n >= 8 && (d[0] >> 6) == 2 && d[1] >= 200 && d[1] <= 204) {
    rav_rtcp(rv, port, d, n);
    rav_try_start(rv);
    return;
  }
  if (!rtp_parse(d, n, &r))
    return;
  for (i = 0; i < rv->ntr && t == NULL; i++)
    if (rv->tr[i].port == port)
      t = &rv->tr[i];
  if (t == NULL) {
    if (rv->ntr == RAV_PORTS)
      return;
    t = &rv->tr[rv->ntr++];
    t->rv = rv;
    t->port = port;
  }
  if (t->kind == RAV_NONE) {
    if (rav_detect_feed(&t->dt, &r) == RAV_NONE)
      return;
    rav_track_setup(rv, t);
  }
  if (t->off || (source = rav_source(t, &r)) == 0)
    return;
  if (source == 2)
    t->seq.set = 0;
  if ((seq = rtp_seq_feed(&t->seq, r.seq, &lost)) == RTP_SEQ_DROP)
    return;
  rv->lost += lost;
  if (!t->ck.rtp.set) {
    rav_clock_feed(&t->ck, r.ssrc, r.ts, 0);
    t->sure_ext = t->ck.rtp.ext;
  } else if (rav_clock_feed(&t->ck, r.ssrc, r.ts,
                            seq == RTP_SEQ_ANEW && (int32_t)(r.ts - t->ck.rtp.last) <= 0)) {
    rav_anew(rv, t);
  }
  t->heard = ++rv->packets;
  rav_try_start(rv);
  if (rv->pcr == NULL)
    return;
  if (!t->ck.anchored)
    rav_join(rv, t);
  if (!t->ck.anchored)
    return;
  if (!t->ck.placed || !rv->pcr->ck.placed)
    rav_sync(rv);
  rav_heard(rv, t);
  if (t->kind == RAV_H264) {
    rav_h264(rv, t, &r, t->ck.rtp.ext, lost || seq == RTP_SEQ_ANEW || source == 2);
  } else if (t == rv->pcr || (rv->wanted >> (t->pid - RAV_PID_AUDIO) & 1)) {
    samples = rav_opus_samples(r.pl, r.pll, &stereo);
    if (samples == 0)
      rv->errors++;
    else
      opus_aac_packet(t->aac, r.pl, r.pll, t->ck.rtp.ext, samples);
  }
}
