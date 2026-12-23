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
 * The TS of rtp-av (plugins/rtp-av) from a sender made here: H.264 on one
 * port, Opus on others, sender reports beside them - and what happens to
 * it: a source that starts again, an outage, sound that ends, reports that
 * say nothing or something wrong. Every picture and every sound carries the
 * time it was taken at, so the TS shows how far the two are apart. Through
 * all of it the TS has to hold: continuity counters, a PCR that never goes
 * back, its PID in the PMT, the tables ten times a second, DTS that go up.
 * Further cases: pictures that arrive long after their sound and are on time
 * again later, time stamps that jump with every packet, and parameter sets
 * with values out of range.
 *
 * In place of opus_aac.c, which needs libavcodec, there is one here that
 * codes nothing, but holds two frames back as the encoder does.
 */

#include "rtp_av.h"
#include "opus_aac.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failed;

static void
ok ( const char *what, int good, const char *fmt, double v )
{
  printf("%s  rtp-av: %s", good ? "ok  " : "FAIL", what);
  if (!good) {
    printf(": ");
    printf(fmt, v);
    failed = 1;
  }
  printf("\n");
}

static void
put32 ( uint8_t *p, uint32_t v )
{
  p[0] = (uint8_t)(v >> 24);
  p[1] = (uint8_t)(v >> 16);
  p[2] = (uint8_t)(v >> 8);
  p[3] = (uint8_t)v;
}

static uint32_t
get32 ( const uint8_t *p )
{
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* ---- the sound ---------------------------------------------------------- */

static int no_codec;
static uint64_t coded;          /* packets */

struct opus_aac {
  opus_aac_cb_t cb;
  void   *opaque;
  int     running;
  int64_t next;
  int64_t fifo_t;               /* the first sample that waits ... */
  int     fifo;                 /* ... and how many */
  int64_t held_t[2];
  double  held_taken[2];
  int     held;
  uint64_t errors;
};

int opus_aac_available ( void ) { return !no_codec; }
void opus_aac_destroy ( opus_aac_t *oa ) { free(oa); }
uint64_t opus_aac_errors ( const opus_aac_t *oa ) { return oa->errors; }

opus_aac_t *
opus_aac_create ( int channels, opus_aac_cb_t cb, void *opaque )
{
  opus_aac_t *oa = no_codec ? NULL : calloc(1, sizeof(*oa));

  (void)channels;
  if (oa) {
    oa->cb = cb;
    oa->opaque = opaque;
  }
  return oa;
}

void
opus_aac_packet ( opus_aac_t *oa, const uint8_t *d, size_t n, int64_t t48, int samples )
{
  const double taken = n >= 7 ? get32(d + 3) / 1000.0 : 0;      /* of its first sample */
  uint8_t out[200] = { 0xff, 0xf1 };

  coded++;
  if (oa->running && t48 < oa->next)
    return;
  if (!oa->running || t48 - oa->next > 48000) {
    oa->errors += oa->running;
    oa->fifo_t = t48;
    oa->fifo = 0;
    oa->running = 1;
  } else if (t48 > oa->next) {
    oa->errors++;
    oa->fifo += (int)(t48 - oa->next);
  }
  oa->fifo += samples;
  oa->next = t48 + samples;
  for (; oa->fifo >= 1024; oa->fifo -= 1024, oa->fifo_t += 1024) {
    if (oa->held == 2) {
      memcpy(out + 7, "TM", 2);
      put32(out + 9, (uint32_t)llround(oa->held_taken[0] * 1000));
      oa->cb(oa->opaque, out, sizeof(out), oa->held_t[0]);
      oa->held_t[0] = oa->held_t[1];
      oa->held_taken[0] = oa->held_taken[1];
      oa->held = 1;
    }
    oa->held_t[oa->held] = oa->fifo_t;
    oa->held_taken[oa->held++] = taken - (double)(t48 - oa->fifo_t) / 48000;
  }
}

/* ---- the TS: what must always hold, and what came ------------------------ */

static const char *broken;      /* what did not hold, first */
static double broken_at;
static int64_t pcr, pat_at;
static int pcr_any, pmt_pcr_pid, cc[0x2000], gap_ok;
static int pmt_audio, pmt_video, pmt_version;
static struct { int any; int64_t dts; double off, taken; unsigned n; } es[8];   /* video, then the sounds */
static unsigned pats, flags;
static unsigned behind;         /* PES packets whose DTS was before the PCR */
static int64_t ahead;           /* how far the PCR was before the last PES packet of its stream ... */
static int64_t eased;           /* ... and the most this shrank from one packet to the next */
static int64_t pcr_es_dts;      /* the latest DTS of the stream with the PCR ... */
static int64_t pat_es_at;       /* ... what it was at the last PAT ... */
static int64_t pat_far;         /* ... and the most it went on from one PAT to the next */
static double worst;            /* s: how far picture and first sound were apart */

static void
hold ( const char *what, int good )
{
  if (!good && broken == NULL) {
    broken = what;
    broken_at = pcr / 90000.0;
  }
}

static int64_t
stamp ( const uint8_t *p )
{
  return ((int64_t)((p[0] >> 1) & 7) << 30) | ((int64_t)p[1] << 22) | ((int64_t)(p[2] >> 1) << 15) |
         ((int64_t)p[3] << 7) | (p[4] >> 1);
}

static void
ts_in ( void *opaque, const uint8_t *t, size_t len )
{
  const int pid = ((t[1] & 0x1f) << 8) | t[2];
  size_t o = 4;
  size_t i;
  int64_t b, pts, dts;
  int k;

  (void)opaque;
  (void)len;
  hold("the continuity counters", cc[pid] < 0 || (t[3] & 15) == ((cc[pid] + 1) & 15));
  cc[pid] = t[3] & 15;
  if (t[3] & 0x20) {
    if (t[4] >= 7 && (t[5] & 0x10)) {
      b = ((int64_t)get32(t + 6) << 1) | (t[10] >> 7);
      hold("the PCR never goes back", !pcr_any || b >= pcr);
      hold("the PCR does not jump", !pcr_any || gap_ok || b - pcr < 90000 * 3 / 2);
      hold("the PCR is on the PID the PMT names", pid == pmt_pcr_pid);
      pcr = b;
      pcr_any = 1;
      flags += t[5] >> 7;
    }
    o += 1 + (size_t)t[4];
  }
  if (pid == 0) {
    hold("the tables ten times a second", pats == 0 || pcr - pat_at < 90000 / 5 || pcr - pat_at > 90000 / 2);
    pat_at = pcr;
    if (pat_es_at != 0 && pcr_es_dts - pat_es_at > pat_far)
      pat_far = pcr_es_dts - pat_es_at;
    pat_es_at = pcr_es_dts;
    pats++;
  } else if (pid == 0x100) {
    pmt_pcr_pid = ((t[o + 9] & 0x1f) << 8) | t[o + 10];
    pmt_version = (t[o + 6] >> 1) & 31;
    pmt_audio = pmt_video = 0;
    for (i = o + 13; i + 5 <= o + (size_t)(((t[o + 2] & 15) << 8) | t[o + 3]); i += 5) {
      pmt_audio += t[i] == 0x0f;
      pmt_video += t[i] == 0x1b;
    }
  } else if (pid >= 0x101 && pid < 0x109 && (t[1] & 0x40)) {
    k = pid - 0x101;
    pts = stamp(t + o + 9);
    dts = (t[o + 7] & 0x40) ? stamp(t + o + 14) : pts;
    hold("the DTS go up", !es[k].any || dts > es[k].dts);
    hold("no DTS after its PTS", dts <= pts);
    behind += pcr_any && dts < pcr;
    if (pcr_any && pid == pmt_pcr_pid) {
      if (ahead - (dts - pcr) > eased)
        eased = ahead - (dts - pcr);
      ahead = dts - pcr;
      pcr_es_dts = dts;
    }
    es[k].any = 1;
    es[k].dts = dts;
    es[k].n++;
    for (i = o + 9 + t[o + 8]; i + 6 <= 188; i++)
      if (t[i] == 'T' && t[i + 1] == 'M') {
        es[k].taken = get32(t + i + 2) / 1000.0;
        es[k].off = pts / 90000.0 - es[k].taken;
        break;
      }
    if (k < 2 && es[0].any && es[1].any && fabs(es[0].off - es[1].off) > worst)
      worst = fabs(es[0].off - es[1].off);
  }
}

/* ---- the sender ---------------------------------------------------------- */

typedef struct src {
  int      port;
  int      on;
  int      reports;             /* 0: none */
  double   wall;                /* its wall clock beside the others'; -1: it has none */
  double   late;                /* s its packets come after they were taken */
  uint32_t ssrc;
  uint16_t seq;
  uint32_t ts0;                 /* the time stamp at t0 */
  double   t0;
  uint8_t  pt;
} src_t;

static rav_t *rv;
static src_t v, a[6], twin;     /* twin: sends on the port of the first sound */
static int tick, verbose;
static unsigned anews;          /* log lines about time stamps that started anew */

static void
tell ( void *opaque, int level, const char *msg )
{
  (void)opaque;
  anews += strstr(msg, "anew") != NULL;
  if (verbose)
    printf("      %7.2f s, level %d: %s\n", tick * 0.02, level, msg);
}

static void
packet ( src_t *s, int marker, uint32_t ts, const uint8_t *pl, size_t n )
{
  uint8_t b[1500];

  b[0] = 0x80;
  b[1] = (uint8_t)((marker << 7) | s->pt);
  b[2] = (uint8_t)(s->seq >> 8);
  b[3] = (uint8_t)s->seq;
  s->seq++;
  put32(b + 4, ts);
  put32(b + 8, s->ssrc);
  memcpy(b + 12, pl, n);
  if (s->on)
    rav_datagram(rv, (uint16_t)s->port, b, n + 12);
}

static uint32_t
time_stamp ( const src_t *s, uint32_t rate, double taken )
{
  return s->ts0 + (uint32_t)(int32_t)llround((taken - s->t0) * rate);
}

static void
report ( src_t *s, uint32_t rate, double taken )
{
  uint8_t b[28] = { 0x80, 200, 0, 6 };
  const double wall = 3.9e9 + taken + s->wall;

  if (!s->on || !s->reports)
    return;
  put32(b + 4, s->ssrc);
  if (s->wall >= 0) {
    put32(b + 8, (uint32_t)wall);
    put32(b + 12, (uint32_t)((wall - floor(wall)) * 4294967296.0));
  }
  put32(b + 16, time_stamp(s, rate, taken));
  rav_datagram(rv, (uint16_t)(s->port + 1), b, 28);
}

static void
sound ( src_t *s, double now )
{
  uint8_t pl[7] = { 0xfc, 0xff, 0xfe };         /* CELT, 20 ms, stereo */
  const double taken = now - s->late;

  put32(pl + 3, (uint32_t)llround(taken * 1000));
  packet(s, 0, time_stamp(s, 48000, taken), pl, sizeof(pl));
}

/* a picture every 40 ms in 4 packets, every second one to start at; with
 * one B picture: shown 0 2 1 4 3 .. */
static void
picture ( src_t *s, double now, int n )
{
  static const uint8_t sps[] = {                /* 1280x720, High */
    0x67, 0x64, 0x00, 0x1f, 0xac, 0xd9, 0x40, 0x50, 0x05, 0xbb, 0x01, 0x10, 0x00,
    0x00, 0x03, 0x00, 0x10, 0x00, 0x00, 0x03, 0x03, 0x20, 0xf1, 0x83, 0x19, 0x60 };
  const int key = n % 26 == 0;
  const double taken = now - s->late + (key ? 0 : n % 2 ? 0.04 : -0.04);
  const uint32_t ts = time_stamp(s, 90000, taken);
  uint8_t pl[900];
  int i;

  if (key)
    packet(s, 0, ts, sps, sizeof(sps));
  memset(pl, 0x55, sizeof(pl));
  for (i = 0; i < 4; i++) {
    pl[0] = 0x7c;
    pl[1] = (uint8_t)((key ? 5 : 1) | (i == 0 ? 0x80 : 0) | (i == 3 ? 0x40 : 0));
    memcpy(pl + 2, "TM", 2);
    put32(pl + 4, (uint32_t)llround(taken * 1000));
    if (i)
      pl[2] = 0x55;
    packet(s, i == 3, ts, pl, sizeof(pl));
  }
}

/* so many seconds of it; heard 0: none of it arrives */
static void
run ( double seconds, int heard )
{
  rav_t *const r = rv;
  const int end = tick + (int)lround(seconds * 50);
  src_t *all[] = { &v, &a[0], &a[1], &a[2], &a[3], &a[4], &a[5], &twin };
  int was[8];
  int i;

  for (i = 0; i < 8; i++) {
    was[i] = all[i]->on;
    if (!heard && all[i]->on)
      all[i]->on = 0;
  }
  for (; tick < end; tick++) {
    const double now = 10 + tick * 0.02;
    for (i = 0; i < 6; i++)
      if (was[1 + i])
        sound(&a[i], now);
    if (twin.port && twin.on)
      sound(&twin, now);
    if (was[0] && tick % 2 == 0)
      picture(&v, now, tick / 2);
    for (i = 0; i < 7; i++)
      if (tick % 250 == 60 + 23 * i)
        report(all[i], i ? 48000 : 90000, now - all[i]->late);
  }
  for (i = 0; i < 8; i++)
    all[i]->on = was[i];
  rv = r;
}

static void
again ( src_t *s, uint32_t ssrc, uint16_t seq, uint32_t ts )
{
  s->ssrc = ssrc;
  s->seq = seq;
  s->ts0 = ts;
  s->t0 = 10 + tick * 0.02 - s->late;
}

static void
begin ( int sounds, int video )
{
  int i;

  rav_destroy(rv);
  rv = rav_create(1, "test", ts_in, tell, NULL);
  for (i = 0; i < 0x2000; i++)
    cc[i] = -1;
  memset(es, 0, sizeof(es));
  pcr_any = gap_ok = pmt_pcr_pid = pmt_audio = pmt_video = 0;
  pats = flags = behind = anews = 0;
  ahead = eased = 0;
  pcr_es_dts = pat_es_at = pat_far = 0;
  broken = NULL;
  worst = 0;
  tick = 0;
  coded = 0;
  memset(&twin, 0, sizeof(twin));
  /* (the pictures come 0.3 s after the sound taken with them) */
  v = (src_t){ 5000, video, 1, 0, 0.3, 0xbbbb, 200, 1000000, 0, 96 };
  for (i = 0; i < 6; i++)
    a[i] = (src_t){ 5002 + 2 * i, i < sounds, 1, 0, 0, 0xaaa0 + (uint32_t)i, 100, 3000000000u, 0, 111 };
}

/* the TS held, and over the last seconds everything came and was in step */
static void
check ( const char *what, double seconds, double apart )
{
  const unsigned v0 = es[0].n, a0 = es[1].n, p0 = pats;
  double rate;
  char text[160];

  worst = 0;
  run(seconds, 1);
  snprintf(text, sizeof(text), "%s: the TS holds", what);
  if (broken)
    printf("      (%s, at %.2f s)\n", broken, broken_at);
  ok(text, broken == NULL, "not at %.2f s", broken_at);
  rate = (pats - p0) / seconds;
  snprintf(text, sizeof(text), "%s: its tables go on", what);
  ok(text, rate > 7 && rate < 12, "%.1f a second", rate);
  if (v.on) {
    rate = (es[0].n - v0) / seconds;
    snprintf(text, sizeof(text), "%s: the pictures go on", what);
    ok(text, rate > 24.5 && rate < 25.5, "%.1f a second", rate);
  }
  if (a[0].on) {
    rate = (es[1].n - a0) / seconds;
    snprintf(text, sizeof(text), "%s: the sound goes on", what);
    ok(text, rate > 46 && rate < 48, "%.1f frames a second", rate);
  }
  if (v.on && a[0].on) {
    snprintf(text, sizeof(text), "%s: picture and sound within %.0f ms", what, apart * 1000);
    ok(text, worst <= apart, "%.3f s", worst);
  }
}

/* ---- a sequence parameter set, written bit by bit ------------------------ */

static uint8_t sps_b[64];
static size_t sps_n;            /* bits */

static void
sps_bits ( uint32_t v, int n )
{
  while (n-- > 0) {
    if ((v >> n) & 1)
      sps_b[sps_n >> 3] |= (uint8_t)(0x80 >> (sps_n & 7));
    sps_n++;
  }
}

static void
sps_ue ( uint32_t v )
{
  const uint64_t code = (uint64_t)v + 1;
  int len = 0;

  while (code >> (len + 1))
    len++;
  sps_bits(0, len);
  sps_bits(1, 1);
  sps_bits((uint32_t)(code - ((uint64_t)1 << len)), len);
}

/* 1280x720, High profile. delta: the code of the first delta_scale of a
 * scaling list (0: the SPS has no scaling lists); crop: frame_crop_left_offset.
 * Returns what rav_h264_sps() says of it. */
static int
sps_reads ( uint32_t delta, uint32_t crop, rav_sps_t *sps )
{
  int i;

  memset(sps_b, 0, sizeof(sps_b));
  sps_n = 0;
  sps_bits(0x67, 8);
  sps_bits(100, 8);
  sps_bits(0, 8);
  sps_bits(31, 8);
  sps_ue(0);
  sps_ue(1);                    /* 4:2:0 */
  sps_ue(0);
  sps_ue(0);
  sps_bits(0, 1);
  sps_bits(delta != 0, 1);
  if (delta != 0) {
    sps_bits(1, 1);             /* the first list is there: 16 values */
    sps_ue(delta);
    for (i = 1; i < 16; i++)
      sps_ue(0);
    sps_bits(0, 7);             /* the other seven are not */
  }
  sps_ue(0);
  sps_ue(0);
  sps_ue(0);
  sps_ue(1);
  sps_bits(0, 1);
  sps_ue(79);
  sps_ue(44);
  sps_bits(1, 1);
  sps_bits(1, 1);
  sps_bits(crop != 0, 1);
  if (crop != 0) {
    sps_ue(crop);
    sps_ue(0);
    sps_ue(0);
    sps_ue(0);
  }
  sps_bits(0, 1);
  sps_bits(1, 1);
  return rav_h264_sps(sps_b, (sps_n + 7) / 8, sps);
}

int
main ( int argc, char **argv )
{
  const double step = 0.003;    /* times rounded to ms, twice */
  const double came = 0.36;     /* timed by when it came: 0.3 s and a picture */
  static const uint16_t none[] = { 0, 0x100, 0x101 };
  static const uint16_t second[] = { 0, 0x100, 0x101, 0x103 };
  rav_sps_t sps = { 0 };
  uint64_t n;
  int64_t back;
  int i;

  (void)argv;
  verbose = argc > 1;

  begin(1, 1);
  run(20, 1);
  check("as it comes", 10, step);
  ok("as it comes: no discontinuity told", flags == 0, "%.0f", flags);

  begin(1, 1);
  run(20, 1);
  again(&a[0], 0xcccc, 7, 5000);
  run(8, 1);
  check("the sound starts again, its time lower", 30, step);
  ok("the sound starts again: told as a discontinuity", flags >= 1, "%.0f", flags);

  begin(1, 1);
  a[0].ts0 = 5000;
  run(20, 1);
  again(&a[0], 0xcccc, 7, 3000000000u);
  run(8, 1);
  check("the sound starts again, its time higher", 30, step);

  begin(1, 0);
  run(20, 1);
  again(&a[0], 0xcccc, 7, 5000);
  check("sound alone starts again", 30, step);

  begin(1, 1);
  run(20, 1);
  again(&v, 0xdddd, 3, 77);
  run(8, 1);
  check("the video starts again", 30, step);

  begin(1, 1);
  run(20, 1);
  run(5, 0);
  gap_ok = 1;
  run(1, 1);
  gap_ok = 0;
  check("after an outage of 5 s", 20, step);
  ok("after an outage of 5 s: the PCR is where it was", pmt_pcr_pid == 0x102, "PID %.0f", pmt_pcr_pid);

  begin(1, 1);
  run(20, 1);
  run(60, 0);
  run(8, 1);
  check("after an outage of 60 s", 20, step);

  begin(1, 1);
  run(20, 1);
  run(400, 0);
  run(8, 1);
  check("after an outage of 400 s, more than half a round of numbers", 20, step);

  begin(1, 1);
  a[0].seq = v.seq = 30000;
  run(20, 1);
  again(&a[0], a[0].ssrc, 0, 0);
  again(&v, v.ssrc, 0, 0);
  run(8, 1);
  check("both from 0 again under their SSRC", 20, step);

  begin(1, 1);
  run(20, 1);
  a[0].on = 0;
  run(3, 1);
  check("the sound ends", 20, step);
  ok("the sound ends: the PCR is with the video", pmt_pcr_pid == 0x101, "PID %.0f", pmt_pcr_pid);
  a[0].on = 1;
  again(&a[0], 0xcccc, 9, 1234567);
  run(8, 1);
  check("the sound comes back", 20, step);

  begin(1, 1);
  run(20, 1);
  a[0].on = 0;
  run(5, 1);
  a[1] = a[0];
  a[1].port = 5010;
  a[1].on = 1;
  again(&a[1], 0xcccc, 9, 1234567);
  run(12, 1);
  check("the sound goes on on another port", 20, step);
  ok("the sound goes on on another port: the PMT has it", pmt_audio == 2, "%.0f sounds", pmt_audio);

  begin(1, 1);
  v.wall = a[0].wall = -1;
  run(30, 1);
  check("reports without a wall clock", 20, came);

  begin(1, 1);
  v.wall = 3600;
  run(20, 1);
  check("reports of wall clocks an hour apart", 20, came);
  v.wall = 0;
  run(8, 1);
  check("... and the clocks are set", 20, step);

  begin(1, 1);
  v.reports = a[0].reports = 0;
  run(30, 1);
  check("no reports", 20, came);
  v.reports = a[0].reports = 1;
  run(8, 1);
  check("... and then there are some", 20, step);

  begin(1, 1);
  v.reports = a[0].reports = 0;
  run(4, 1);
  again(&v, 0xdddd, 3, 77);
  run(16, 1);
  check("the video starts again before the TS begins", 20, came);

  begin(1, 1);
  a[0].ts0 = 0u - 48000 * 15;
  v.ts0 = 0u - 90000 * 20;
  a[0].seq = 65000;
  v.seq = 64000;
  run(20, 1);
  check("numbers and time stamps past their end", 30, step);

  begin(1, 1);
  run(20, 1);
  twin = a[0];
  again(&twin, 0xeeee, 50, 12345);
  run(1, 1);
  twin.on = 0;
  run(8, 1);
  check("another source beside the sound for a second", 20, step);

  begin(1, 1);
  run(20, 1);
  twin = a[0];
  again(&twin, 0xeeee, 50, 12345);
  run(20, 1);
  check("another source beside the sound to stay", 20, 0.06);

  begin(1, 1);
  run(20, 1);
  twin = a[0];
  twin.pt = 112;
  twin.ssrc = 0xeeee;
  check("another payload type on the port of the sound", 20, step);

  begin(1, 1);
  run(20, 1);
  a[0].pt = 112;
  run(2, 1);
  check("the sound goes on with another payload type", 20, step);

  begin(6, 1);
  run(20, 1);
  check("six sounds", 10, step);
  ok("six sounds: four of them in the TS", pmt_audio == RAV_AUDIO_MAX && pmt_video == 1, "%.0f", pmt_audio);

  begin(2, 1);
  run(20, 1);
  n = coded;
  run(10, 1);
  ok("two sounds are coded", coded - n == 1000, "%.0f packets", (double)(coded - n));
  rav_out_pids(rv, none, 3);
  n = coded;
  run(10, 1);
  ok("nobody takes them: only the one with the PCR", coded - n == 500, "%.0f packets", (double)(coded - n));
  rav_out_pids(rv, second, 4);
  n = coded;
  run(10, 1);
  ok("someone takes the second", coded - n == 1000, "%.0f packets", (double)(coded - n));
  rav_out_pids(rv, NULL, -1);
  check("all of them again", 10, step);

  /* The pictures come later and later: the PCR is moved back for them and
   * stands still meanwhile. The tables keep coming. */
  begin(1, 1);
  run(20, 1);
  pat_far = 0;
  for (i = 0; i < 100; i++) {
    v.late += 0.01;
    run(0.02, 1);
  }
  run(5, 1);
  if (broken)
    printf("      (%s, at %.2f s)\n", broken, broken_at);
  ok("pictures later and later: the tables keep coming while the PCR is moved back",
     broken == NULL && pat_far < 90000 * 3 / 20, "%.2f s without them", pat_far / 90000.0);

  /* The pictures arrive a second after the sound that was taken with them.
   * Once the TS has settled, none of them may be behind the PCR. */
  begin(1, 1);
  v.late = 1;
  run(20, 1);
  behind = 0;
  check("pictures a second after their sound", 20, step);
  ok("pictures a second after their sound: none is behind the PCR", behind == 0, "%.0f of them", behind);
  /* As long as they are late, the PCR stays that far back. */
  back = ahead;
  run(180, 1);
  ok("... and the PCR stays back for them as long as they are late",
     behind == 0 && ahead >= back && back > 90000, "%.3f s before the sound", ahead / 90000.0);
  /* They are on time again: nothing happens for a minute, then the PCR goes
   * back to 0.7 s before the sound, a little with every packet. */
  back = ahead;
  v.late = 0;
  run(50, 1);
  ok("pictures on time again: the PCR stays where it was for a minute", ahead == back,
     "%.3f s before the sound", ahead / 90000.0);
  eased = 0;
  run(200, 1);
  check("pictures on time again", 20, step);
  ok("pictures on time again: the PCR is back at 0.7 s before the sound", ahead == 63000,
     "%.3f s", ahead / 90000.0);
  ok("... and it went there slowly, never more than a millisecond at once", eased > 0 && eased <= 90,
     "%.2f ms", eased / 90.0);
  ok("... with no picture behind it", behind == 0, "%.0f of them", behind);

  /* Every packet of the sound is 20 s after the one before, for 10 s. */
  begin(1, 1);
  run(20, 1);
  anews = 0;
  for (i = 0; i < 500; i++) {
    a[0].ts0 += 48000 * 20;
    run(0.02, 1);
  }
  ok("time stamps that jump with every packet are logged twice, not every time", anews == 2,
     "%.0f lines", anews);
  run(20, 1);
  anews = 0;
  a[0].ts0 += 48000 * 20;
  run(1, 1);
  ok("... and once more when the stream was steady in between", anews == 1, "%.0f lines", anews);

  i = sps_reads(0, 0, &sps);
  ok("a parameter set of 1280x720 reads", i == 1 && sps.width == 1280 && sps.height == 720,
     "width %.0f", sps.width);
  i = sps_reads(2, 4, &sps);
  ok("... also with a scaling list and with cropping", i == 1 && sps.width == 1272 && sps.height == 720,
     "width %.0f", sps.width);
  i = sps_reads(0xfffffffdu, 0, &sps);
  ok("a parameter set whose scaling list has a value out of range is refused", i == 0,
     "it reads, width %.0f", sps.width);
  i = sps_reads(0, 0x7fffffff, &sps);
  ok("a parameter set whose cropping is larger than the picture is refused", i == 0,
     "it reads, width %.0f", sps.width);

  no_codec = 1;
  begin(1, 0);
  run(20, 1);
  again(&a[0], 0xcccc, 7, 5000);
  run(20, 1);
  ok("sound alone and no codec: nothing", pats == 0, "%.0f tables", pats);
  begin(1, 1);
  run(30, 1);
  ok("no codec: the video alone", pmt_video == 1 && pmt_audio == 0 && es[0].n > 400, "%.0f pictures", es[0].n);

  rav_destroy(rv);
  return failed;
}
