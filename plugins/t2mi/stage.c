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
 * What one PID of a TS input can carry of another stream, two stages:
 *
 * t2mi: the BBFrames of the PLPs of a DVB-T2 multiplex, out of the T2-MI
 * packets (TS 102 773) in the PID - the feed of T2 transmitters. Each frame
 * is of the stream of its PLP (of a signal with one PLP: the single stream):
 * "bbf-ts" behind it gives the TS of a PLP. Address: "pid=<n>".
 *
 * pid-ts: a TS piped in the PID as it is (below). A field "biss=<key>" of
 * its address descrambles the PID with a static key (BISS-1, CAID 0x2600,
 * no ECM) before it is unpacked: the key the operator of the feed holds -
 * 12 hex digits of the session word, or the 16 of the whole control word.
 * It is never found by the probe (no key at a blind probe); the host opens
 * the stage with it for a service it knows the key of.
 */

#include <string.h>
#include <stdlib.h>
#include <dvbcsa/dvbcsa.h>

#include "stage_util.h"
#include "t2mi.h"

/* **************************************************************************
 * The stage at a PID
 * *************************************************************************/

typedef struct t2mi_stage {
  int            pid;
  t2mi_t         tm;
  decap_out_cb_t out;
  void          *opaque;
  uint64_t       frames;        /* given */
} t2mi_stage_t;

static int
t2mi_stage_in_pids ( const char *address, uint16_t *pids, int max )
{
  return decap_pid_in_pids(decap_addr_field(address, "pid"), pids, max);
}

/* The frames of a T2 signal with one PLP are a single stream, as those of a
 * transponder with one input stream are; of one with several each frame is
 * of the stream of its PLP. Each frame says which it is: the SIS/MIS bit of
 * its MATYPE-1 tells of the whole T2 system (EN 302 755 5.1.7) whether it has
 * one PLP or more, as it does for a DVB-S2 transponder */
static void
t2mi_stage_frame ( void *opaque, int plp, const uint8_t *frame, size_t len, int gap )
{
  t2mi_stage_t *t = opaque;
  decap_unit_t u = { .data = frame, .len = len, .stream = -1,
                     .flags = gap ? DECAP_UNIT_GAP : 0 };

  if (len >= BBFRAME_HEADER && !(frame[0] & 0x20)) {
    u.stream = plp;
    u.flags |= DECAP_UNIT_PLP;
  }
  t->frames++;
  t->out(t->opaque, &u);
}

static void *
t2mi_stage_open ( const decap_host_t *h, const char *address, decap_out_cb_t out, void *opaque )
{
  const long pid = decap_addr_field(address, "pid");
  t2mi_stage_t *t;

  (void)h;
  if (pid < 0 || pid > 0x1fff)
    return NULL;
  t = calloc(1, sizeof(*t));
  if (t == NULL)
    return NULL;
  t->pid = (int)pid;
  t->out = out;
  t->opaque = opaque;
  t2mi_init_t2mi(&t->tm, t2mi_stage_frame, t);
  return t;
}

/* the packets of the PID that are good: not scrambled, and without the
 * transport error indicator - the demodulator says its bytes are wrong. One
 * left out is one lost: the continuity counter of the next tells it, and
 * what was begun goes (a T2-MI packet, its CRC would fail; a piped TS
 * packet, it has no check of its own) */
static int
t2mi_good ( const uint8_t *p, int pid )
{
  return p[0] == 0x47 && (((p[1] & 0x1f) << 8) | p[2]) == pid && !(p[1] & 0x80) && !(p[3] & 0xc0);
}

static void
t2mi_stage_feed ( void *inst, const decap_unit_t *u )
{
  t2mi_stage_t *t = inst;
  const uint8_t *p = u->data;
  size_t len = u->len;

  for ( ; len >= 188; p += 188, len -= 188)
    if (t2mi_good(p, t->pid))
      t2mi_packet(&t->tm, p);
}

static void
t2mi_stage_close ( void *inst )
{
  t2mi_stage_t *t = inst;

  free(t);
}

/* T2-MI packets in (whole ones: of the stream taken with a good CRC, and
 * those with a wrong CRC), BBFrames out; the T2-MI packets missing by their
 * count, those with a wrong CRC; the times the start of a packet was found
 * again (a packet of the PID that was lost or left out - TEI - is one
 * missing, and ends the T2-MI packet it was of) */
static int
t2mi_stage_stats ( void *inst, decap_stats_t *st )
{
  const t2mi_stage_t *t = inst;

  st->in = t->tm.tm_packets + t->tm.tm_crc_errors;
  st->out = t->frames;
  st->lost = t->tm.tm_lost;
  st->errors = t->tm.tm_crc_errors;
  st->resyncs = t->tm.tm_resyncs;
  return 0;
}

/* **************************************************************************
 * The probe: the PIDs of the TS with T2-MI
 * *************************************************************************/

#define T2MI_PROBE_PIDS    8    /* PIDs looked at at a time */
#define T2MI_PROBE_PACKETS 256  /* packets of a PID without two T2-MI packets: it has none
                                   (a packet with a BBFrame takes up to 45 of them) */
#define T2MI_PROBE_GOOD    2    /* T2-MI packets with a good CRC tell */
#define T2MI_PROBE_STARTS  3    /* payload unit starts without one: the first packet was none
                                   (a packet is whole at the start of the next) */
#define T2MI_PROBE_TRIES   3    /* ... so often, and the PID has none */

typedef struct t2mi_cand {
  int      pid;
  int      told;
  unsigned starts;              /* payload unit starts */
  t2mi_t   tm;
} t2mi_cand_t;

typedef struct t2mi_probe {
  decap_found_cb_t found;
  void            *opaque;
  uint8_t          state[8192]; /* of a PID: 0 not looked at, 1..N its candidate, 255 none */
  uint8_t          tries[8192]; /* of a PID: candidates that came to nothing */
  t2mi_cand_t     *cand[T2MI_PROBE_PIDS];
} t2mi_probe_t;

static void *
t2mi_probe_open ( const decap_host_t *h, decap_found_cb_t found, void *opaque )
{
  t2mi_probe_t *p = calloc(1, sizeof(*p));

  (void)h;
  if (p == NULL)
    return NULL;
  p->found = found;
  p->opaque = opaque;
  return p;
}

/* (the frames go nowhere: the probe counts T2-MI packets and reads the L1) */
static void
t2mi_probe_frame ( void *opaque, int plp, const uint8_t *frame, size_t len, int gap )
{
  (void)opaque;
  (void)plp;
  (void)frame;
  (void)len;
  (void)gap;
}

static void
t2mi_probe_tell ( const t2mi_probe_t *p, const t2mi_cand_t *c, int with_info )
{
  decap_found_t f = { .flags = 0 };
  char address[16];
  char label[24];
  char info[24];

  snprintf(address, sizeof(address), "pid=%d", c->pid);
  snprintf(label, sizeof(label), "T2MI %d", c->pid);
  /* what the T2 signal is: how many PLPs its L1 tells, once that came */
  snprintf(info, sizeof(info), "%d PLP%s", c->tm.tm_num_plp, c->tm.tm_num_plp == 1 ? "" : "s");
  f.address = address;
  f.label = label;
  f.info = with_info && c->tm.tm_num_plp ? info : NULL;
  p->found(p->opaque, &f);
}

/* what starts in a packet with a payload unit start may be a T2-MI packet:
 * a packet type there is, the reserved bits of its header zero, a payload
 * long enough for its type (a BBFrame: its 3 bytes and a BBHeader; L1
 * signalling: its L1-pre at least). A PES packet starts so where its
 * start code is read as a pointer field (00 00 01, a stream id with a low
 * nibble of 0, a short length): it is left out by its start code. A
 * section may pass (a PMT: table id 2): it is a candidate that gives no
 * T2-MI packet with a good CRC */
static int
t2mi_probe_start ( const uint8_t *ts )
{
  static const uint8_t types[] = { 0x00, 0x01, 0x02, 0x10, 0x11, 0x12, 0x20, 0x21,
                                   0x30, 0x31, 0x32, 0x33 };
  size_t off = 4;
  size_t i;
  size_t pl;
  const uint8_t *h;

  if (ts[3] & 0x20)
    off += 1 + (size_t)ts[4];
  if (off + 3 > 188 || (ts[off] == 0x00 && ts[off + 1] == 0x00 && ts[off + 2] == 0x01))
    return 0;
  off += 1 + (size_t)ts[off];           /* the pointer field */
  if (off + T2MI_HEADER > 188)
    return 0;                           /* its header is in the next packet: another time */
  h = ts + off;
  for (i = 0; i < sizeof(types) && types[i] != h[0]; i++)
    ;
  pl = ((((size_t)h[4] << 8) | h[5]) + 7) / 8;
  return i < sizeof(types) && (h[2] & 0x0f) == 0 && (h[3] & 0xf8) == 0 && pl > 0 &&
         (h[0] != 0x00 || pl >= 3 + BBFRAME_HEADER) &&
         ((h[0] != 0x10 && h[0] != 0x11) || pl >= 2 + 21);
}

/* a place for a PID not looked at yet, if there is one */
static t2mi_cand_t *
t2mi_probe_new ( t2mi_probe_t *p, int pid )
{
  t2mi_cand_t *c;
  int i;

  for (i = 0; i < T2MI_PROBE_PIDS && p->cand[i]; i++)
    ;
  if (i == T2MI_PROBE_PIDS)
    return NULL;                /* later, when one of them is decided */
  c = calloc(1, sizeof(*c));
  if (c == NULL)
    return NULL;
  c->pid = pid;
  t2mi_init_t2mi(&c->tm, t2mi_probe_frame, c);
  p->cand[i] = c;
  p->state[pid] = (uint8_t)(i + 1);
  return c;
}

static void
t2mi_probe_packet ( t2mi_probe_t *p, const uint8_t *ts )
{
  const int pid = ((ts[1] & 0x1f) << 8) | ts[2];
  t2mi_cand_t *c = NULL;

  if (ts[0] != 0x47 || pid == 0x1fff || (ts[1] & 0x80) || (ts[3] & 0xc0) || p->state[pid] == 255)
    return;
  if (p->state[pid])
    c = p->cand[p->state[pid] - 1];
  else if ((ts[1] & 0x40) && (ts[3] & 0x10) && t2mi_probe_start(ts))
    c = t2mi_probe_new(p, pid);
  if (c == NULL)
    return;
  /* told, and the number of PLPs known: nothing more to learn of it (the
   * stage opened for it parses the PID itself) */
  if (c->told && c->tm.tm_num_plp)
    return;
  c->starts += (ts[1] & 0x40) != 0;
  t2mi_packet(&c->tm, ts);
  if (!c->told && c->tm.tm_packets >= T2MI_PROBE_GOOD) {
    c->told = 1;
    t2mi_probe_tell(p, c, 0);
  }
  /* no T2-MI packet with a good CRC: the first did not come after some
   * starts - perhaps a bad one, it may be tried again -, or none in its
   * first packets; the place is for another PID */
  if (!c->told && ((c->starts > T2MI_PROBE_STARTS && c->tm.tm_packets == 0) ||
                   c->tm.tm_in >= T2MI_PROBE_PACKETS)) {
    p->cand[p->state[pid] - 1] = NULL;
    p->state[pid] = c->tm.tm_in < T2MI_PROBE_PACKETS && ++p->tries[pid] < T2MI_PROBE_TRIES ? 0 : 255;
    free(c);
  }
}

static void
t2mi_probe_feed ( void *probe, const decap_unit_t *u )
{
  t2mi_probe_t *p = probe;
  const uint8_t *d = u->data;
  size_t len = u->len;

  for ( ; len >= 188; d += 188, len -= 188)
    t2mi_probe_packet(p, d);
}

static void
t2mi_probe_close ( void *probe )
{
  t2mi_probe_t *p = probe;
  int i;

  for (i = 0; i < T2MI_PROBE_PIDS; i++) {
    if (p->cand[i] == NULL)
      continue;
    if (p->cand[i]->told)
      t2mi_probe_tell(p, p->cand[i], 1);
    free(p->cand[i]);
  }
  free(p);
}

/* T2-MI in a PMT (EN 300 468, TS 102 773): a stream of private data (type
 * 0x06) with the T2MI descriptor (the extension descriptor 0x7f, extension
 * tag 0x11) or - before there was one - with the data broadcast id 0x0123
 * (descriptor 0x66) */
static int
t2mi_stage_pmt_stream ( uint16_t pid, uint8_t stream_type, const uint8_t *desc, size_t desc_len,
                        char *address, size_t len )
{
  size_t i;
  int found = 0;

  if (stream_type != 0x06 || pid >= 0x1fff)
    return 0;
  for (i = 0; i + 2 <= desc_len && i + 2 + desc[i + 1] <= desc_len; i += 2 + desc[i + 1]) {
    const uint8_t *d = desc + i + 2;
    const size_t dl = desc[i + 1];

    if (desc[i] == 0x7f && dl >= 1 && d[0] == 0x11)
      found = 1;
    if (desc[i] == 0x66 && dl >= 2 && ((d[0] << 8) | d[1]) == 0x0123)
      found = 1;
  }
  if (!found)
    return 0;
  snprintf(address, len, "pid=%d", pid);
  return 1;
}

static const decap_stage_t decap_stage_t2mi = {
  DECAP_STAGE_HEAD("t2mi", "T2-MI", DECAP_TS, DECAP_GS),
  .probe_open  = t2mi_probe_open,
  .probe_feed  = t2mi_probe_feed,
  .probe_close = t2mi_probe_close,
  .open        = t2mi_stage_open,
  .feed        = t2mi_stage_feed,
  .close       = t2mi_stage_close,
  .in_pids     = t2mi_stage_in_pids,
  .pmt_stream  = t2mi_stage_pmt_stream,
  .stats       = t2mi_stage_stats,
};

/* **************************************************************************
 * pid-ts: a TS piped in a PID
 * *************************************************************************/

/*
 * The payload of the packets of one PID is another transport stream, its
 * packets one after the other (data piping, EN 301 192): nothing marks
 * where one begins, the sync bytes 188 bytes apart tell. Address: "pid=<n>".
 * No carrier with it was at hand when this was written: it is tested with
 * streams made for it.
 */

typedef struct pid_ts {
  int                   pid;
  t2mi_t                tm;
  decap_out_cb_t        out;
  void                 *opaque;
  struct dvbcsa_key_s  *csa;    /* NULL: the PID is in the clear */
  uint64_t              packets;       /* given */
  uint64_t              scrambled;     /* packets descrambled */
} pid_ts_t;

/* The control word of a BISS session: the 6 bytes of the word with a check
 * byte after each three (BISS-1), or the 8 bytes of the word whole. 1 and
 * the key is set in *csa, 0 the text is none of these. The key is never
 * logged. */
static int
pid_ts_biss ( const char *text, struct dvbcsa_key_s *csa )
{
  dvbcsa_cw_t cw;
  size_t n = strlen(text), i;

  if (n != 12 && n != 16)
    return 0;
  for (i = 0; i < n; i++)
    if (!((text[i] >= '0' && text[i] <= '9') ||
          (text[i] >= 'a' && text[i] <= 'f') ||
          (text[i] >= 'A' && text[i] <= 'F')))
      return 0;
  if (n == 12) {
    uint8_t b[6];
    for (i = 0; i < 6; i++)
      b[i] = (uint8_t)strtoul((char[3]){ text[2*i], text[2*i+1], 0 }, NULL, 16);
    cw[0] = b[0]; cw[1] = b[1]; cw[2] = b[2]; cw[3] = (uint8_t)(b[0] + b[1] + b[2]);
    cw[4] = b[3]; cw[5] = b[4]; cw[6] = b[5]; cw[7] = (uint8_t)(b[3] + b[4] + b[5]);
  } else {
    for (i = 0; i < 8; i++)
      cw[i] = (uint8_t)strtoul((char[3]){ text[2*i], text[2*i+1], 0 }, NULL, 16);
  }
  dvbcsa_key_set(cw, csa);
  return 1;
}

static void
pid_ts_packet ( void *opaque, const uint8_t *ts )
{
  pid_ts_t *t = opaque;
  const decap_unit_t u = { .data = ts, .len = 188, .stream = 0, .flags = 0 };

  t->packets++;
  t->out(t->opaque, &u);
}

static void *
pid_ts_open ( const decap_host_t *h, const char *address, decap_out_cb_t out, void *opaque )
{
  const long pid = decap_addr_field(address, "pid");
  pid_ts_t *t;

  (void)h;
  if (pid < 0 || pid > 0x1fff)
    return NULL;
  t = calloc(1, sizeof(*t));
  if (t == NULL)
    return NULL;
  t->pid = (int)pid;
  t->out = out;
  t->opaque = opaque;
  {
    char key[20];
    if (decap_addr_text(address, "biss", key, sizeof(key))) {
      t->csa = dvbcsa_key_alloc();
      if (t->csa == NULL || !pid_ts_biss(key, t->csa)) {
        if (t->csa)
          dvbcsa_key_free(t->csa);
        free(t);
        return NULL;
      }
    }
  }
  t2mi_init_piping(&t->tm, pid_ts_packet, t);
  return t;
}

static void
pid_ts_feed ( void *inst, const decap_unit_t *u )
{
  pid_ts_t *t = inst;
  const uint8_t *p = u->data;
  size_t len = u->len;
  uint8_t buf[188];

  for ( ; len >= 188; p += 188, len -= 188) {
    /* a scrambled packet of the PID: descramble it (BISS, with the key)
     * and clear its scrambling bits, then it is as a clear one */
    if (t->csa && p[0] == 0x47 && (((p[1] & 0x1f) << 8) | p[2]) == t->pid &&
        !(p[1] & 0x80) && (p[3] & 0xc0)) {
      size_t off = 4 + ((p[3] & 0x20) ? (size_t)1 + p[4] : 0);
      memcpy(buf, p, 188);
      if (off < 188)
        dvbcsa_decrypt(t->csa, buf + off, (unsigned)(188 - off));
      buf[3] &= 0x3f;
      t->scrambled++;
      if (t2mi_good(buf, t->pid))
        t2mi_packet(&t->tm, buf);
    } else if (t2mi_good(p, t->pid)) {
      t2mi_packet(&t->tm, p);
    }
  }
}

/* a stream of a PMT that is a TS piped in its PID: the data broadcast id
 * of data piping (0x0001, EN 301 192) says so, whatever the stream type. A
 * scrambled one is looked at through its service (the host's second look),
 * a clear one the probe finds as it is anyway */
static int
pid_ts_pmt_stream ( uint16_t pid, uint8_t stream_type, const uint8_t *desc, size_t desc_len,
                    char *address, size_t len )
{
  size_t i;

  (void)stream_type;
  if (pid >= 0x1fff)
    return 0;
  for (i = 0; i + 2 <= desc_len && i + 2 + desc[i + 1] <= desc_len; i += 2 + desc[i + 1])
    if (desc[i] == 0x66 && desc[i + 1] >= 2 && ((desc[i + 2] << 8) | desc[i + 3]) == 0x0001) {
      snprintf(address, len, "pid=%d", pid);
      return 1;
    }
  return 0;
}

static void
pid_ts_close ( void *inst )
{
  pid_ts_t *t = inst;

  if (t->csa)
    dvbcsa_key_free(t->csa);
  free(t);
}

/* packets of the PID in (not scrambled, without TEI), those of the TS in
 * them out; the packets of the PID missing by its continuity counter (one
 * left out for TEI among them); the times the sync bytes of the TS were
 * found again. Nothing checks the packets of a pipe: no errors */
static int
pid_ts_stats ( void *inst, decap_stats_t *st )
{
  const pid_ts_t *t = inst;

  st->in = t->tm.tm_in;
  st->out = t->packets;
  st->lost = t->tm.tm_lost;
  st->errors = 0;
  st->resyncs = t->tm.tm_resyncs;
  return 0;
}

/*
 * The probe looks at the payload of every PID: packets in a row, by their
 * sync bytes. A few in a row tell nothing - the datagrams of a TS in IP,
 * in the MPE sections of a PID, bring seven at a time - so it takes more
 * of them than any such carrier has in one piece.
 */
#define PID_TS_RUN 256
/* packets of a PID without two sync bytes 188 bytes apart in its payload:
 * it has no TS, and is looked at no more */
#define PID_TS_NONE 64

typedef struct pipe_pid {
  uint8_t  buf[2 * 188];
  size_t   len;
  int      sync;
  int      cc;                  /* the last continuity counter, -1 none */
  unsigned run;                 /* packets in a row */
  int      told;
  unsigned seen;                /* packets of the PID with a payload */
  uint64_t packets;
} pipe_pid_t;

/* of a PID that has no TS: no state, the place says so */
static pipe_pid_t pipe_pid_none;

typedef struct pid_ts_probe {
  decap_found_cb_t found;
  void            *opaque;
  pipe_pid_t      *pid[8192];   /* NULL: not seen yet */
} pid_ts_probe_t;

static void *
pid_ts_probe_open ( const decap_host_t *h, decap_found_cb_t found, void *opaque )
{
  pid_ts_probe_t *p = calloc(1, sizeof(*p));

  (void)h;
  if (p == NULL)
    return NULL;
  p->found = found;
  p->opaque = opaque;
  return p;
}

static void
pid_ts_probe_tell ( const pid_ts_probe_t *p, int pid )
{
  decap_found_t f = { .flags = 0 };
  char address[16];
  char label[16];

  snprintf(address, sizeof(address), "pid=%d", pid);
  snprintf(label, sizeof(label), "PID %d", pid);
  f.address = address;
  f.label = label;
  f.info = NULL;
  p->found(p->opaque, &f);
}

/* the payload of a packet of the PID: the packets in it, counted */
static void
pipe_pid_payload ( pipe_pid_t *pp, const uint8_t *d, size_t len )
{
  uint8_t *b = pp->buf;
  size_t i = 0;

  memcpy(b + pp->len, d, len);
  pp->len += len;
  for (;;) {
    if (!pp->sync) {
      while (i + 188 < pp->len && (b[i] != 0x47 || b[i + 188] != 0x47))
        i++;
      if (i + 188 >= pp->len)
        break;
      pp->sync = 1;
      pp->run = 0;
    }
    if (pp->len - i < 188)
      break;
    if (b[i] != 0x47) {
      pp->sync = 0;
      continue;
    }
    pp->run++;
    pp->packets++;
    i += 188;
  }
  pp->len -= i;
  memmove(b, b + i, pp->len);
}

static void
pid_ts_probe_packet ( pid_ts_probe_t *p, const uint8_t *ts )
{
  const int pid = ((ts[1] & 0x1f) << 8) | ts[2];
  const int cc = ts[3] & 0x0f;
  pipe_pid_t *pp;
  size_t off = 4;

  if (ts[0] != 0x47 || pid == 0x1fff || (ts[1] & 0x80) || (ts[3] & 0xc0) || !(ts[3] & 0x10))
    return;
  pp = p->pid[pid];
  if (pp == &pipe_pid_none)
    return;
  if (pp == NULL) {
    pp = p->pid[pid] = calloc(1, sizeof(*pp));
    if (pp == NULL)
      return;
    pp->cc = -1;
  }
  /* told: nothing more to learn of it (the stage opened for it parses the
   * PID itself); never in sync: no TS in it */
  if (pp->told)
    return;
  if (++pp->seen > PID_TS_NONE && pp->packets == 0) {
    free(pp);
    p->pid[pid] = &pipe_pid_none;
    return;
  }
  if (pp->cc >= 0 && cc == pp->cc)
    return;                     /* the packet again */
  if (pp->cc >= 0 && cc != ((pp->cc + 1) & 0x0f)) {
    pp->len = 0;                /* packets lost: on at the next sync */
    pp->sync = 0;
    pp->run = 0;
  }
  pp->cc = cc;
  if (ts[3] & 0x20)
    off += 1 + (size_t)ts[4];
  if (off >= 188)
    return;
  pipe_pid_payload(pp, ts + off, 188 - off);
  if (!pp->told && pp->run >= PID_TS_RUN) {
    pp->told = 1;
    pid_ts_probe_tell(p, pid);
  }
}

static void
pid_ts_probe_feed ( void *probe, const decap_unit_t *u )
{
  pid_ts_probe_t *p = probe;
  const uint8_t *d = u->data;
  size_t len = u->len;

  for ( ; len >= 188; d += 188, len -= 188)
    pid_ts_probe_packet(p, d);
}

static void
pid_ts_probe_close ( void *probe )
{
  pid_ts_probe_t *p = probe;
  int i;

  for (i = 0; i < 8192; i++)
    if (p->pid[i] != &pipe_pid_none)
      free(p->pid[i]);
  free(p);
}

static const decap_stage_t decap_stage_pid_ts = {
  DECAP_STAGE_HEAD("pid-ts", "TS in a PID", DECAP_TS, DECAP_TS),
  .probe_open  = pid_ts_probe_open,
  .probe_feed  = pid_ts_probe_feed,
  .probe_close = pid_ts_probe_close,
  .open        = pid_ts_open,
  .feed        = pid_ts_feed,
  .close       = pid_ts_close,
  .in_pids     = t2mi_stage_in_pids,
  .pmt_stream  = pid_ts_pmt_stream,
  .stats       = pid_ts_stats,
  .options     = "biss",
};

/* the stages of this plugin: what the library exports */
static const decap_stage_t *const t2mi_stages[] = { &decap_stage_t2mi, &decap_stage_pid_ts, NULL };

const decap_stage_t *const *
tvh_decap_stages ( int host_abi )
{
  return host_abi == TVH_DECAP_ABI ? t2mi_stages : NULL;
}
