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
 * decap-run - run stages over a capture, without tvheadend.
 *
 *   decap-run [--gs | --iq=<rate>:<Hz>] [--side <dir>] <file> <stage> [<address>] ...
 *                                                     the chain; the output of
 *                                                     its last stage to stdout
 *   decap-run [--gs] --probe <file>                   what is in the capture:
 *                                                     the finds of all stages
 *   decap-run --stages                                the stages there are
 *
 * --plugins <dir> before these loads the stages of the shared libraries in a
 * directory. At the end of a chain each of its stages tells on stderr what it
 * counted (stats()), one that demodulates also how it received.
 *
 * With --iq=<rate>:<Hz> the input is a file of I/Q samples as an RTL-SDR
 * gives them (unsigned bytes), taken at that rate around that frequency;
 * --via-ts sends them through the packets of a PID first, the way a host
 * passes them.
 *
 * The input is a TS file. With --gs it is one of the Neumo driver with the
 * BBFrames of a transponder in the packets of PID 0x10e: the frames are the
 * input then, each with its stream (-1: the transponder has a single one).
 */

#include "tvh_decap_host.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_DEPTH    6

/* --info <key>=<value>: what the host knows of the stream (decap_host_t info()) */
#define MAX_INFO     8
static const char *run_info[MAX_INFO];
static int run_ninfo;

static int
host_info ( void *ctx, const char *key, char *buf, size_t len )
{
  const size_t n = strlen(key);
  int i;

  (void)ctx;
  for (i = 0; i < run_ninfo; i++)
    if (!strncmp(run_info[i], key, n) && run_info[i][n] == '=') {
      snprintf(buf, len, "%s", run_info[i] + n + 1);
      return 1;
    }
  return 0;
}

/* what a stage logs: a line to stderr */
static void host_log ( void *ctx, int level, const char *fmt, ... ) __attribute__((format(printf, 3, 4)));

static void
host_log ( void *ctx, int level, const char *fmt, ... )
{
  static const char *const names[] = { "error", "warning", "notice", "info", "debug" };
  va_list ap;

  (void)ctx;
  fprintf(stderr, "log %s: ", level >= 3 && level <= 7 ? names[level - 3] : "?");
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fputc('\n', stderr);
}

static const decap_host_t host = {
  .abi = TVH_DECAP_ABI, .size = sizeof(decap_host_t), .log = host_log, .info = host_info
};

/* **************************************************************************
 * The probe: a tree of what the stages find
 * *************************************************************************/

typedef struct node node_t;

/* a find: a stage open at an address, and what is found in its output */
typedef struct find {
  const decap_stage_t *stage;
  char    *address;
  char    *label;
  char    *info;
  char    *content;             /* DECAP_FOUND_CONTENT: what it carries for the most part */
  void    *inst;
  int      told;                /* DECAP_FOUND_TOLD: not opened */
  int      wrap;                /* DECAP_FOUND_WRAP: a TS that only wraps what is found in it */
  uint64_t units;
  uint64_t bytes;
  node_t  *child;
  struct find *next;
} find_t;

/* what a probe of a node reports with: the node, and which of its stages */
typedef struct probe_ctx {
  node_t *n;
  int     i;
} probe_ctx_t;

/* a stream of one kind: the probes of all stages that take it */
struct node {
  decap_kind_t kind;
  int          depth;
  int          nprobes;
  const decap_stage_t *stage[16];
  void        *probe[16];
  probe_ctx_t  ctx[16];
  find_t      *finds;
};

static node_t *node_create ( decap_kind_t kind, int depth );

static void
node_feed ( node_t *n, const decap_unit_t *u )
{
  find_t *f;
  int i;

  for (i = 0; i < n->nprobes; i++)
    n->stage[i]->probe_feed(n->probe[i], u);
  for (f = n->finds; f; f = f->next)
    if (f->inst)
      f->stage->feed(f->inst, u);
}

static void
find_out ( void *opaque, const decap_unit_t *u )
{
  find_t *f = opaque;

  f->units++;
  f->bytes += u->len;
  if (f->child)
    node_feed(f->child, u);
}

static void
node_found ( void *opaque, const decap_found_t *df )
{
  const probe_ctx_t *c = opaque;
  node_t *n = c->n;
  const decap_stage_t *st = n->stage[c->i];
  /* (the interface says an address is never NULL; a host takes it as "") */
  const char *address = df->address ? df->address : "";
  find_t *f;
  find_t **last = &n->finds;

  /* a name for another stream: told, nothing is opened */
  if (df->flags & DECAP_FOUND_NAME) {
    printf("%*s%s names \"%s\": %s\n", 2 * n->depth, "", st->name, address, df->label ? df->label : "");
    return;
  }
  for (f = n->finds; f; last = &f->next, f = f->next)
    if (f->stage == st && !strcmp(f->address, address))
      break;
  if (f == NULL) {
    if ((f = calloc(1, sizeof(*f))) == NULL)
      return;
    f->stage = st;
    f->address = strdup(address);
    f->label = strdup(df->label ? df->label : "");
    if (f->address == NULL || f->label == NULL) {
      free(f->address);
      free(f->label);
      free(f);
      return;
    }
    f->told = (df->flags & DECAP_FOUND_TOLD) != 0;
    f->wrap = (df->flags & DECAP_FOUND_WRAP) != 0;
    if (!f->told) {
      if (n->depth < MAX_DEPTH)
        f->child = node_create(st->out, n->depth + 1);
      f->inst = st->open(&host, f->address, find_out, f);
    }
    *last = f;
  }
  if (df->info) {
    free(f->info);
    f->info = strdup(df->info);
  }
  if ((df->flags & DECAP_FOUND_CONTENT) && df->content) {
    free(f->content);
    f->content = strdup(df->content);
  }
}

static node_t *
node_create ( decap_kind_t kind, int depth )
{
  const decap_stage_t *const *s;
  node_t *n = calloc(1, sizeof(*n));

  if (n == NULL) {
    fprintf(stderr, "decap-run: out of memory\n");
    exit(1);
  }
  n->kind = kind;
  n->depth = depth;
  for (s = decap_stages(); *s; s++) {
    if ((*s)->in != kind || n->nprobes == 16)
      continue;
    n->stage[n->nprobes] = *s;
    n->ctx[n->nprobes].n = n;
    n->ctx[n->nprobes].i = n->nprobes;
    n->probe[n->nprobes] = (*s)->probe_open(&host, node_found, &n->ctx[n->nprobes]);
    /* (a probe may not open: its library lacks what the stage needs) */
    if (n->probe[n->nprobes] != NULL)
      n->nprobes++;
  }
  return n;
}

static const char *
kind_name ( decap_kind_t k )
{
  switch (k) {
  case DECAP_TS: return "TS";
  case DECAP_GS: return "GS";
  case DECAP_IP: return "IP";
  case DECAP_IQ: return "IQ";
  }
  return "?";
}

/* the probes end (their last finds and info lines), then the tree; the node
 * goes */
static void
node_finish ( node_t *n )
{
  find_t *f;
  find_t *next;
  char out[64];
  int i;

  for (i = 0; i < n->nprobes; i++)
    n->stage[i]->probe_close(n->probe[i]);
  for (f = n->finds; f; f = f->next) {
    if (f->inst)
      f->stage->close(f->inst);
    f->inst = NULL;
  }
  for (f = n->finds; f; f = f->next) {
    /* what it gives, and what that carries for the most part: "IP (tellicast)" */
    snprintf(out, sizeof(out), "%s%s%s%s", kind_name(f->stage->out), f->content ? " (" : "",
             f->content ? f->content : "", f->content ? ")" : "");
    if (f->told)
      printf("%*s%s %s -> %s: told only%s%s\n", 2 * n->depth, "", f->stage->name, f->address,
             out, f->info ? "; " : "", f->info ? f->info : "");
    else if (f->wrap)
      printf("%*s%s%s%s -> %s (a wrapper): %llu units, %llu bytes%s%s\n", 2 * n->depth, "",
             f->stage->name, *f->address ? " " : "", f->address, out,
             (unsigned long long)f->units, (unsigned long long)f->bytes,
             f->info ? "; " : "", f->info ? f->info : "");
    else
      printf("%*s%s %s -> %s: %llu units, %llu bytes%s%s\n", 2 * n->depth, "", f->stage->name,
             *f->address ? f->address : "(single stream)", out,
             (unsigned long long)f->units, (unsigned long long)f->bytes,
             f->info ? "; " : "", f->info ? f->info : "");
    if (f->child)
      node_finish(f->child);
  }
  for (f = n->finds; f; f = next) {
    next = f->next;
    free(f->address);
    free(f->label);
    free(f->info);
    free(f->content);
    free(f);
  }
  free(n);
}

/* **************************************************************************
 * The chain
 * *************************************************************************/

typedef struct link {
  const decap_stage_t *stage;
  const char  *address;
  void        *inst;
  int          open;
  struct link *next;
} link_t;

/* how a stage that demodulates received, at the end of the capture: a line
 * of its own to stderr */
static void
link_signal ( const link_t *l )
{
  decap_signal_t st;

  memset(&st, 0, sizeof(st));
  if (!DECAP_STAGE_HAS(l->stage, signal) || l->stage->signal(l->inst, &st))
    return;
  fprintf(stderr, "signal %s: %s", l->stage->name, st.lock ? "locked" : "no lock");
  if (st.has_snr)
    fprintf(stderr, ", SNR %.1f dB", st.snr_mdb / 1000.0);
  if (st.tc_bit)
    fprintf(stderr, ", %llu of %llu bits corrected", (unsigned long long)st.ec_bit,
            (unsigned long long)st.tc_bit);
  if (st.tc_block)
    fprintf(stderr, ", %llu of %llu blocks wrong", (unsigned long long)st.ec_block,
            (unsigned long long)st.tc_block);
  fprintf(stderr, "\n");
}

/* what a stage counted (stats()), at the end of the capture: a line to stderr */
static void
link_stats ( const link_t *l )
{
  decap_stats_t st;

  memset(&st, 0, sizeof(st));
  if (!DECAP_STAGE_HAS(l->stage, stats) || l->stage->stats(l->inst, &st))
    return;
  fprintf(stderr, "stats %s: %llu in, %llu out, %llu lost, %llu errors, %llu resyncs\n", l->stage->name,
          (unsigned long long)st.in, (unsigned long long)st.out, (unsigned long long)st.lost,
          (unsigned long long)st.errors, (unsigned long long)st.resyncs);
}

/* the chain goes: its stages close, the output is written out */
static int
chain_end ( link_t *l, int rc )
{
  link_t *next;

  for ( ; l; l = next) {
    next = l->next;
    if (l->inst && l->open) {
      link_signal(l);
      link_stats(l);
      l->stage->close(l->inst);
    }
    free(l);
  }
  fflush(stdout);
  return rc;
}

/* --side <dir>: what the last stage of the chain has beside its stream goes
 * to files there, a logo as logo-<service>-<width>x<height>.<png|jpg> (the
 * last one told of that size) */
static const char *side_dir;

static void
side_file ( void *opaque, const decap_side_t *s )
{
  char path[512];
  FILE *f;

  (void)opaque;
  if (s->kind != DECAP_SIDE_SERVICE_LOGO)
    return;
  snprintf(path, sizeof(path), "%s/logo-%u-%dx%d.%s", side_dir, (unsigned)s->service,
           s->width, s->height, !strcmp(s->mime, "image/jpeg") ? "jpg" : "png");
  f = fopen(path, "wb");
  if (f == NULL) {
    perror(path);
    return;
  }
  fwrite(s->data, 1, s->len, f);
  fclose(f);
}

static uint64_t chain_bytes;     /* what came out of the chain */

static void
link_out ( void *opaque, const decap_unit_t *u )
{
  const link_t *l = opaque;

  if (l->next) {
    l->next->stage->feed(l->next->inst, u);
  } else {
    fwrite(u->data, 1, u->len, stdout);
    chain_bytes += u->len;
  }
}

/* The capture is at its end, and a stage whose output comes from elsewhere -
 * a stage that may take its time (start_ms), an external command - may
 * still have some: such a stage gets an empty unit now and then, as a host
 * goes on feeding, until for a while nothing more came (or nothing at all
 * for some seconds). A stage gives nothing from close() */
#define SETTLE_STEP_MS  20
#define SETTLE_QUIET_MS 300
#define SETTLE_MAX_MS   3000

static void
chain_settle ( link_t *chain )
{
  static const uint8_t none[1];
  const decap_unit_t u = { .data = none, .len = 0, .stream = -1, .flags = 0 };
  const struct timespec step = { .tv_sec = 0, .tv_nsec = SETTLE_STEP_MS * 1000000L };
  const uint64_t before = chain_bytes;
  uint64_t last;
  link_t *l;
  int quiet = 0;
  int t;

  for (l = chain; l && !DECAP_STAGE_VALUE(l->stage, start_ms); l = l->next)
    ;
  if (l == NULL)
    return;
  for (t = 0; t < SETTLE_MAX_MS && quiet < SETTLE_QUIET_MS; t += SETTLE_STEP_MS) {
    nanosleep(&step, NULL);
    last = chain_bytes;
    for (l = chain; l; l = l->next)
      if (DECAP_STAGE_VALUE(l->stage, start_ms))
        l->stage->feed(l->inst, &u);
    quiet = chain_bytes == last && chain_bytes != before ? quiet + SETTLE_STEP_MS : 0;
  }
}

/* **************************************************************************
 * The input
 * *************************************************************************/

typedef struct input {
  node_t *probe;
  link_t *chain;
  decap_gs_source_t *gs;        /* the frames out of the packets of the driver */
  decap_iq_source_t *iq;        /* --via-ts: the samples out of packets ... */
  decap_iq_packer_t *iq_pack;   /* ... they were put in before */
} input_t;

static void
input_unit ( input_t *in, const decap_unit_t *u )
{
  if (in->probe)
    node_feed(in->probe, u);
  else
    in->chain->stage->feed(in->chain->inst, u);
}

static void
input_gs_unit ( void *opaque, const decap_unit_t *u )
{
  input_unit(opaque, u);
}

/* --via-ts: a packet with samples, back to samples */
static void
input_iq_packet ( void *opaque, const uint8_t *ts, size_t len )
{
  input_t *in = opaque;

  (void)len;
  decap_iq_source_packet(in->iq, ts);
}

/* a line of the loader: a warning when a library or a stage of it was not taken */
static void
plugin_line ( int level, const char *line )
{
  fprintf(stderr, "plugin %s%s\n", level <= 4 ? "warning: " : "", line);
}

static int
list_stages ( void )
{
  const decap_stage_t *const *s;

  uint32_t made;
  uint32_t start_ms;
  char start[32];

  /* (at the end of a line: the ids of its TS a stage makes up itself, and
   * how long it may take to its first packet) */
  for (s = decap_stages(); *s; s++) {
    made = DECAP_STAGE_VALUE(*s, made);
    start_ms = DECAP_STAGE_VALUE(*s, start_ms);
    start[0] = '\0';
    if (start_ms)
      snprintf(start, sizeof(start), "  starts within %u ms", start_ms);
    printf("%-8s %s -> %s  %-24s %s%s%s%s%s\n", (*s)->name, kind_name((*s)->in),
           (made & DECAP_MADE_NOTHING) ? "names only" : kind_name((*s)->out),
           (*s)->title, decap_stage_origin(*s) ? decap_stage_origin(*s) : "built in",
           (made & (DECAP_MADE_TSID | DECAP_MADE_ONID)) ? "  its own:" : "",
           (made & DECAP_MADE_TSID) ? " TSID" : "", (made & DECAP_MADE_ONID) ? " ONID" : "", start);
  }
  return 0;
}

/* a stream of a PMT - PID, stream type, descriptors as hex - for the stages
 * that tell theirs by it: a line each, "<stage> <address>"; 1 when none does */
static int
pmt_stream ( const char *pid, const char *type, const char *hex )
{
  const decap_stage_t *const *s;
  uint8_t desc[1024];
  char address[128];
  size_t n = 0;
  unsigned v;
  int rc = 1;

  for ( ; hex[0] && hex[1] && n < sizeof(desc) && sscanf(hex, "%2x", &v) == 1; hex += 2)
    desc[n++] = (uint8_t)v;
  for (s = decap_stages(); *s; s++)
    if (DECAP_STAGE_HAS(*s, pmt_stream) &&
        (*s)->pmt_stream((uint16_t)strtoul(pid, NULL, 0), (uint8_t)strtoul(type, NULL, 0),
                         desc, n, address, sizeof(address))) {
      printf("%s %s\n", (*s)->name, address);
      rc = 0;
    }
  return rc;
}

int
main ( int argc, char **argv )
{
  static uint8_t buf[188 * 512];
  static input_t in;
  link_t *l;
  link_t **tail = &in.chain;
  decap_unit_t u = { .stream = 0, .flags = 0 };
  FILE *f;
  size_t n;
  size_t o;
  decap_iq_t iq = { .format = DECAP_IQ_CU8 };
  decap_kind_t kind = DECAP_TS;
  unsigned long long hz;
  unsigned rate;
  int gs = 0;
  int via_ts = 0;
  int probe = 0;
  int a = 1;

  for ( ; a < argc && argv[a][0] == '-' && argv[a][1] == '-'; a++) {
    if (!strcmp(argv[a], "--gs")) {
      gs = 1;
      kind = DECAP_GS;
    } else if (sscanf(argv[a], "--iq=%u:%llu", &rate, &hz) == 2) {
      iq.rate = rate;
      iq.centre_hz = hz;
      kind = DECAP_IQ;
    } else if (!strcmp(argv[a], "--via-ts"))
      via_ts = 1;
    else if (!strcmp(argv[a], "--probe"))
      probe = 1;
    else if (!strcmp(argv[a], "--plugins") && a + 1 < argc)
      decap_plugins_load(argv[++a], plugin_line);
    else if (!strcmp(argv[a], "--side") && a + 1 < argc)
      side_dir = argv[++a];
    else if (!strcmp(argv[a], "--info") && a + 1 < argc && run_ninfo < MAX_INFO)
      run_info[run_ninfo++] = argv[++a];
    else if (!strcmp(argv[a], "--stages"))
      return list_stages();
    else if (!strcmp(argv[a], "--pmt") && a + 3 < argc)
      return pmt_stream(argv[a + 1], argv[a + 2], argv[a + 3]);
    else
      a = argc;
  }
  if (a >= argc || (!probe && a + 1 >= argc)) {
    fprintf(stderr, "usage: decap-run [--plugins <dir>] [--gs | --iq=<rate>:<Hz> [--via-ts]] [--side <dir>] [--info <key>=<value>] "
                    "<file> <stage> [<address>] ...\n"
                    "       decap-run [--plugins <dir>] [--gs | --iq=<rate>:<Hz>] --probe <file>\n"
                    "       decap-run [--plugins <dir>] --stages\n"
                    "       decap-run [--plugins <dir>] --pmt <pid> <stream type> <descriptors, hex>\n");
    return 2;
  }
  f = fopen(argv[a++], "rb");
  if (f == NULL) {
    perror(argv[a - 1]);
    return 1;
  }
  if (probe)
    in.probe = node_create(kind, 0);
  /* the chain, built from its end: each stage opens with the next as its output */
  for ( ; !probe && a < argc; a++) {
    l = calloc(1, sizeof(*l));
    *tail = l;
    tail = &l->next;
    l->stage = decap_stage_find(argv[a]);
    if (l->stage == NULL) {
      fprintf(stderr, "no stage '%s'\n", argv[a]);
      fclose(f);
      return chain_end(in.chain, 2);
    }
    l->address = "";
    if (a + 1 < argc && decap_stage_find(argv[a + 1]) == NULL)
      l->address = argv[++a];
  }
  for (l = in.chain; l; l = l->next) {
    if (l == in.chain && l->stage->in != kind) {
      fprintf(stderr, "the stage '%s' does not take this input\n", l->stage->name);
      fclose(f);
      return chain_end(in.chain, 2);
    }
    if (l->next && l->next->stage->in != l->stage->out) {
      fprintf(stderr, "the stage '%s' does not take the output of '%s'\n",
              l->next->stage->name, l->stage->name);
      fclose(f);
      return chain_end(in.chain, 2);
    }
    l->inst = l->stage->open(&host, l->address, link_out, l);
    if (l->inst == NULL) {
      fprintf(stderr, "the stage '%s' does not open at '%s'\n", l->stage->name, l->address);
      fclose(f);
      return chain_end(in.chain, 2);
    }
    l->open = 1;
    if (side_dir && l->next == NULL && DECAP_STAGE_HAS(l->stage, side))
      l->stage->side(l->inst, side_file, NULL);
  }

  in.gs = decap_gs_source_create(input_gs_unit, &in);
  if (via_ts) {
    in.iq = decap_iq_source_create(input_gs_unit, &in);
    in.iq_pack = decap_iq_packer_create(&iq, input_iq_packet, &in);
  }
  while ((n = fread(buf, 1, sizeof(buf), f)) >= 188) {
    if (kind == DECAP_IQ) {
      /* whole samples; through packets and back, or as they are */
      n -= n % 2;
      if (via_ts) {
        decap_iq_packer_samples(in.iq_pack, buf, n);
      } else {
        u.data = buf;
        u.len = n;
        u.iq = &iq;
        input_unit(&in, &u);
        iq.sample += n / 2;
      }
      continue;
    }
    n -= n % 188;
    if (!gs) {
      u.data = buf;
      u.len = n;
      input_unit(&in, &u);
      continue;
    }
    for (o = 0; o < n; o += 188)
      if (buf[o] == 0x47 && (((buf[o + 1] & 0x1f) << 8) | buf[o + 2]) == DECAP_GS_PID) {
        decap_gs_source_packet(in.gs, buf + o);
      }
  }
  fclose(f);
  if (via_ts) {
    decap_iq_source_flush(in.iq);
    decap_iq_packer_destroy(in.iq_pack);
    decap_iq_source_destroy(in.iq);
  }
  if (probe) {
    printf("%s%s\n", kind_name(kind), decap_gs_source_counter(in.gs) ?
           ": the stream number counts the frames, one stream" : "");
    node_finish(in.probe);
  }
  decap_gs_source_destroy(in.gs);
  chain_settle(in.chain);
  return chain_end(in.chain, 0);
}
