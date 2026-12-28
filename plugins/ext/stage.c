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
 * ext: what an external command makes of the UDP datagrams of one IPv4
 * multicast group and port - a transport stream. For what only a program of
 * its maker decodes (an FM multiplex signal in MicroMPX, for one). Address:
 * "a.b.c.d:port;cmd=<name>".
 *
 * The commands are the executable files of one directory: that of the
 * environment variable TVH_DECAP_EXT_DIR, else <prefix>/libexec/tvh-decap/ext.
 * Nothing of a signal says what is run - a name is letters, digits, "_" and
 * "-", and names a file there. The command is started with the group and the
 * port as its arguments, and with what is known of the stream in its
 * environment: TVH_DECAP_SERVICE, the name of the service the stream is in
 * (the host tells it), and TVH_DECAP_PROVIDER, a provider for the services
 * it makes - that of this service where its mux names one, else what the
 * format says. Both may be what a signal says: a command quotes them. It
 * reads the datagrams from its standard input, each after two
 * bytes with its length (the higher byte first), and writes the transport
 * stream to its standard output. It is started with the first datagram of
 * its group, by the thread that feeds the stage - not in open(), which a
 * host may call with its locks held and before anything comes - and gets
 * SIGTERM when that thread ends (a host that ends or dies without closing
 * the stage). When the stage closes, the
 * input of the command ends and its process group gets SIGTERM, SIGKILL two
 * seconds later; what it writes after that is not taken (a stage gives
 * nothing from close(): the stages after it may be closed already). When it
 * ends by itself it is started again with the next datagram, but not sooner
 * than five seconds after its last start.
 *
 * A format is a kind of stream and the name of the command that decodes it:
 * what its datagrams look like, what it is called, a provider for what
 * comes out where the signal names none. The stage knows some by itself (ext_builtin below: MicroMPX);
 * a file <name>.match of the directory tells another, or one the stage
 * knows otherwise. The probe finds the groups of each format. Where the
 * command of a format is not installed, the find is told only
 * (DECAP_FOUND_TOLD): what the stream is shows, nothing is made of it.
 */

#define _GNU_SOURCE             /* pipe2(), SOCK_CLOEXEC */

#include "stage_util.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef DECAP_EXT_DIR
#define DECAP_EXT_DIR "/usr/local/libexec/tvh-decap/ext"
#endif

#define EXT_NAME_MAX    48
#define EXT_RESTART_US  5000000   /* between two starts of a command */
#define EXT_KILL_S      2         /* SIGTERM, then SIGKILL */
#define EXT_TS_BUF      (188 * 256)
#define EXT_READS       8         /* reads of its output in one feed() at most */
#define EXT_READ_US     20000     /* without a datagram of its own: a look that often */
#define EXT_ENV_SERVICE  "TVH_DECAP_SERVICE"
#define EXT_ENV_PROVIDER "TVH_DECAP_PROVIDER"

extern char **environ;

static const char *
ext_dir ( void )
{
  const char *d = getenv("TVH_DECAP_EXT_DIR");

  return d && d[0] ? d : DECAP_EXT_DIR;
}

static int64_t
ext_now_us ( void )
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

/* a name of a command: no path, nothing a shell reads */
static int
ext_name_ok ( const char *s, size_t n )
{
  size_t i;

  if (n == 0 || n >= EXT_NAME_MAX)
    return 0;
  for (i = 0; i < n; i++)
    if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') ||
          (s[i] >= '0' && s[i] <= '9') || s[i] == '_' || s[i] == '-'))
      return 0;
  return 1;
}

/* "a.b.c.d:port;cmd=<name>": the group, the port, the name; 0: it is not that */
static int
ext_address ( const char *address, uint32_t *addr, uint16_t *port, char *name )
{
  char group[32];
  const char *sep = address ? strchr(address, ';') : NULL;
  size_t n;

  if (sep == NULL || (size_t)(sep - address) >= sizeof(group) || strncmp(sep, ";cmd=", 5))
    return 0;
  memcpy(group, address, sep - address);
  group[sep - address] = '\0';
  n = strlen(sep + 5);
  if (!decap_addr_group(group, addr, port) || !ext_name_ok(sep + 5, n))
    return 0;
  memcpy(name, sep + 5, n + 1);
  return 1;
}

/* **************************************************************************
 * The formats: the kinds of stream the stage tells, and their commands
 * *************************************************************************/

#define EXT_FORMATS      16
#define EXT_SIG_PARTS    8
#define EXT_SIG_BYTES    16
#define EXT_FORMAT_TEXT  4096

/*
 * A format is a few lines of text - in the stage (ext_builtin), or in a file
 * <name>.match of the directory of the commands:
 *   info <text>        what a find of it is called
 *   provider <text>    the provider of the services its command makes,
 *                      where the service the stream is in has none
 *   <offset> <hex>     bytes every datagram of it has at this place of its
 *                      UDP payload (a "#" after them begins a comment)
 * Empty lines and lines that start with "#" say nothing; blanks at the end
 * of a line neither. Its name is that of the command that decodes it. A
 * file with a line that is none of these (or of more than 4 KB) is left out,
 * and the host is told so once.
 */
typedef struct ext_format {
  char     name[EXT_NAME_MAX];
  char     info[96];
  char     provider[64];
  int      parts;
  struct {
    size_t  off;
    size_t  len;
    uint8_t bytes[EXT_SIG_BYTES];
  } part[EXT_SIG_PARTS];
} ext_format_t;

/* the formats the stage knows by itself: one more is one more entry */
static const struct {
  const char *name;
  const char *text;
} ext_builtin[] = {
  /* MicroMPX (Thimeo): an FM multiplex signal, compressed - the feed of an
   * FM transmitter - a block of the signal in each datagram. What every
   * feed seen had: 3 in the first byte (the version of the bitstream, it
   * seems), and after a counter of samples the length of a block - 2040
   * samples at 192 kHz, counted in sixteenths */
  { "micrompx",
    "info FM multiplex in MicroMPX\n"
    "provider MPX\n"
    "0 03\n"
    "8 7f80\n" },
};
#define EXT_BUILTIN (sizeof(ext_builtin) / sizeof(ext_builtin[0]))

static int
ext_hex ( int c )
{
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

/* control characters of a text as blanks: it ends up in the environment
 * and the command line of a command */
static void
ext_printable ( char *s )
{
  for ( ; *s; s++)
    if ((unsigned char)*s < 0x20 || *s == 0x7f)
      *s = ' ';
}

/* a text after a keyword of a line */
static void
ext_format_word ( char *dst, size_t len, const char *p )
{
  snprintf(dst, len, "%s", p + strspn(p, " \t"));
  ext_printable(dst);
}

/* the keyword of a line: what follows it (after a blank), or NULL */
static const char *
ext_keyword ( const char *p, const char *keyword )
{
  const size_t k = strlen(keyword);

  if (strncmp(p, keyword, k))
    return NULL;
  if (p[k] == '\0')
    return p + k;
  return p[k] == ' ' || p[k] == '\t' ? p + k + 1 : NULL;
}

/* the lines of a format; 0: they tell no datagram - no bytes, or a line that
 * is none (*bad its number, else 0) */
static int
ext_format_parse ( ext_format_t *fm, const char *name, const char *text, int *bad )
{
  char line[256];
  const char *nl;
  const char *w;
  char *p;
  char *e;
  unsigned long off;
  size_t n;
  int no = 0;

  memset(fm, 0, sizeof(*fm));
  snprintf(fm->name, sizeof(fm->name), "%s", name);
  *bad = 0;
  for (; *text; text = *nl ? nl + 1 : nl) {
    nl = text + strcspn(text, "\n");
    no++;
    if ((size_t)(nl - text) >= sizeof(line)) {
      *bad = no;                /* (a line cut would tell fewer bytes) */
      return fm->parts = 0;
    }
    memcpy(line, text, nl - text);
    line[nl - text] = '\0';
    line[strcspn(line, "\r")] = '\0';
    for (n = strlen(line); n > 0 && (line[n - 1] == ' ' || line[n - 1] == '\t'); n--)
      line[n - 1] = '\0';
    p = line + strspn(line, " \t");
    if (*p == '\0' || *p == '#')
      continue;
    if ((w = ext_keyword(p, "info")) != NULL) {
      ext_format_word(fm->info, sizeof(fm->info), w);
      continue;
    }
    if ((w = ext_keyword(p, "provider")) != NULL) {
      ext_format_word(fm->provider, sizeof(fm->provider), w);
      continue;
    }
    off = strtoul(p, &e, 10);
    if (e == p || fm->parts >= EXT_SIG_PARTS || off > 65535) {
      *bad = no;
      return fm->parts = 0;
    }
    p = e + strspn(e, " \t");
    for (n = 0; n < EXT_SIG_BYTES && ext_hex(p[0]) >= 0 && ext_hex(p[1]) >= 0; n++, p += 2)
      fm->part[fm->parts].bytes[n] = (uint8_t)(ext_hex(p[0]) * 16 + ext_hex(p[1]));
    p += strspn(p, " \t");
    if (n == 0 || (*p != '\0' && *p != '#')) {
      *bad = no;
      return fm->parts = 0;
    }
    fm->part[fm->parts].off = off;
    fm->part[fm->parts].len = n;
    fm->parts++;
  }
  return fm->parts > 0;
}

/* a file of a format that is left out: the host is told once (a probe
 * reads the files at each scan) */
static void
ext_format_refused ( const decap_host_t *h, const char *name, const char *why )
{
  static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
  static char told[EXT_FORMATS][EXT_NAME_MAX];
  int first;
  int i;

  pthread_mutex_lock(&lock);
  for (i = 0; i < EXT_FORMATS && told[i][0]; i++)
    if (!strcmp(told[i], name))
      break;
  first = i < EXT_FORMATS && !told[i][0];
  if (first)
    snprintf(told[i], sizeof(told[i]), "%s", name);
  pthread_mutex_unlock(&lock);
  if (first && h && h->log)
    h->log(h->ctx, 4, "ext: %s.match in %s is left out: %s", name, ext_dir(), why);
}

/* the format of a name: the file <dir>/<name>.match, else what the stage
 * knows itself; 0: none */
static int
ext_format_get ( ext_format_t *fm, const char *dir, const char *name, const decap_host_t *h )
{
  char path[768];
  char text[EXT_FORMAT_TEXT];
  char why[64];
  FILE *f;
  size_t n;
  size_t k;
  int whole;
  int bad;

  snprintf(path, sizeof(path), "%s/%s.match", dir, name);
  if ((f = fopen(path, "r")) != NULL) {
    n = fread(text, 1, sizeof(text) - 1, f);
    whole = fgetc(f) == EOF;
    fclose(f);
    text[n] = '\0';
    if (!whole) {
      ext_format_refused(h, name, "more than 4 KB");
    } else if (ext_format_parse(fm, name, text, &bad)) {
      return 1;
    } else {
      if (bad)
        snprintf(why, sizeof(why), "line %d is none of a format", bad);
      else
        snprintf(why, sizeof(why), "no bytes that tell its datagrams");
      ext_format_refused(h, name, why);
    }
  }
  for (k = 0; k < EXT_BUILTIN; k++)
    if (!strcmp(ext_builtin[k].name, name))
      return ext_format_parse(fm, name, ext_builtin[k].text, &bad);
  return 0;
}

/* 1: a file that can be run (a directory of the name is none) */
static int
ext_runnable ( const char *path )
{
  struct stat st;

  return stat(path, &st) == 0 && S_ISREG(st.st_mode) && access(path, X_OK) == 0;
}

/* 1: the command of a name is there */
static int
ext_command ( const char *dir, const char *name )
{
  char path[768];

  snprintf(path, sizeof(path), "%s/%s", dir, name);
  return ext_runnable(path);
}

/* **************************************************************************
 * The probe: the multicast groups whose datagrams are of a format
 * *************************************************************************/

#define EXT_PROBE_FLOWS  64      /* groups that look like a format, at once */
#define EXT_PROBE_DGRAMS 16     /* as many datagrams of a group, all alike, tell */

typedef struct ext_probe {
  const decap_host_t *host;
  decap_found_cb_t found;
  void            *opaque;
  int              nformats;
  ext_format_t     format[EXT_FORMATS];
  uint8_t          command[EXT_FORMATS];   /* its command is there */
  int              nflows;
  struct {
    uint32_t addr;
    uint16_t port;
    uint32_t seen;
    uint32_t alike;             /* a bit for each format it still looks like */
  } flow[EXT_PROBE_FLOWS];
} ext_probe_t;

/* one more format of the probe, once by its name */
static void
ext_probe_format ( ext_probe_t *p, const char *dir, const char *name )
{
  int i;

  for (i = 0; i < p->nformats; i++)
    if (!strcmp(p->format[i].name, name))
      return;
  if (p->nformats == EXT_FORMATS || !ext_format_get(&p->format[i], dir, name, p->host))
    return;
  p->command[i] = (uint8_t)ext_command(dir, name);
  p->nformats++;
}

static void *
ext_probe_open ( const decap_host_t *h, decap_found_cb_t found, void *opaque )
{
  const char *dir = ext_dir();
  ext_probe_t *p = calloc(1, sizeof(*p));
  struct dirent **de;
  char name[EXT_NAME_MAX];
  size_t n;
  size_t k;
  int nde;
  int i;

  if (p == NULL)
    return NULL;
  p->host = h;
  /* what the stage knows itself, then what the files of the directory tell,
   * by their names (a group that fits two formats takes the first) */
  for (k = 0; k < EXT_BUILTIN; k++)
    ext_probe_format(p, dir, ext_builtin[k].name);
  if ((nde = scandir(dir, &de, NULL, alphasort)) >= 0) {
    for (i = 0; i < nde; i++) {
      n = strlen(de[i]->d_name);
      if (n > 6 && !strcmp(de[i]->d_name + n - 6, ".match") && ext_name_ok(de[i]->d_name, n - 6)) {
        memcpy(name, de[i]->d_name, n - 6);
        name[n - 6] = '\0';
        ext_probe_format(p, dir, name);
      }
      free(de[i]);
    }
    free(de);
  }
  if (p->nformats == 0) {
    free(p);
    return NULL;
  }
  p->found = found;
  p->opaque = opaque;
  return p;
}

static int
ext_format_fits ( const ext_format_t *fm, const uint8_t *d, size_t len )
{
  int i;

  for (i = 0; i < fm->parts; i++)
    if (fm->part[i].off + fm->part[i].len > len ||
        memcmp(d + fm->part[i].off, fm->part[i].bytes, fm->part[i].len))
      return 0;
  return 1;
}

static void
ext_probe_feed ( void *probe, const decap_unit_t *u )
{
  ext_probe_t *p = probe;
  decap_found_t f = { .flags = 0 };
  const ext_format_t *fm;
  char address[96];
  char label[32];
  char info[192];
  uint32_t addr;
  uint16_t port;
  size_t ulen;
  const uint8_t *d = decap_udp_multicast(u->data, u->len, &addr, &port, &ulen);
  uint32_t alike;
  int i, k;

  if (d == NULL)
    return;
  for (i = 0; i < p->nflows && (p->flow[i].addr != addr || p->flow[i].port != port); i++)
    ;
  if (i == p->nflows) {
    /* a group gets a place when a datagram of it looks like a format, and
     * keeps it while all of them do: the groups of other kinds - an input
     * may have hundreds - take none (they held all the places once, and a
     * group that came after them was never looked at) */
    alike = 0;
    for (k = 0; k < p->nformats; k++)
      if (ext_format_fits(&p->format[k], d, ulen))
        alike |= 1U << k;
    if (alike == 0 || p->nflows == EXT_PROBE_FLOWS)
      return;
    p->flow[i].addr = addr;
    p->flow[i].port = port;
    p->flow[i].alike = alike;
    p->flow[i].seen = 1;
    p->nflows++;
    return;
  }
  if (p->flow[i].seen >= EXT_PROBE_DGRAMS)
    return;                             /* told */
  for (k = 0; k < p->nformats; k++)
    if ((p->flow[i].alike & (1U << k)) && !ext_format_fits(&p->format[k], d, ulen))
      p->flow[i].alike &= ~(1U << k);
  if (p->flow[i].alike == 0) {
    p->flow[i] = p->flow[--p->nflows];
    return;
  }
  if (++p->flow[i].seen < EXT_PROBE_DGRAMS)
    return;
  for (k = 0; !(p->flow[i].alike & (1U << k)); k++)
    ;
  fm = &p->format[k];
  decap_addr_format(label, sizeof(label), addr, port);
  if ((p->flow[i].alike & ~(1U << k)) && p->host && p->host->log)
    p->host->log(p->host->ctx, 4, "ext: %s fits more formats than one: %s is taken", label, fm->name);
  snprintf(address, sizeof(address), "%s;cmd=%s", label, fm->name);
  f.address = address;
  f.label = label;
  if (p->command[k]) {
    f.info = fm->info[0] ? fm->info : NULL;
  } else {
    /* what it is can be told, nothing here decodes it */
    snprintf(info, sizeof(info), "%s%sno command \"%s\" to decode it", fm->info,
             fm->info[0] ? " - " : "", fm->name);
    f.info = info;
    f.flags = DECAP_FOUND_TOLD;
  }
  p->found(p->opaque, &f);
}

/* **************************************************************************
 * The stage: a command for one group
 * *************************************************************************/

typedef struct ext {
  const decap_host_t *host;
  uint32_t       addr;
  uint16_t       port;
  char           name[EXT_NAME_MAX];
  char           path[768];
  char           group[24];
  char           portstr[8];
  char           service[sizeof(EXT_ENV_SERVICE) + 1 + 96];   /* "TVH_DECAP_SERVICE=<name>", "" none */
  char           provider[sizeof(EXT_ENV_PROVIDER) + 1 + 64]; /* "TVH_DECAP_PROVIDER=<name>", "" none */
  char         **envp;          /* the environment of the command */
  decap_out_cb_t out;
  void          *opaque;
  pid_t          pid;           /* 0: it does not run */
  int            in_fd;         /* to its standard input */
  int            out_fd;        /* from its standard output */
  int64_t        started;
  int64_t        read_at;       /* the last look at its output */
  unsigned       starts;
  uint8_t       *pend;          /* the rest of a datagram its input did not take yet */
  size_t         pend_len;
  size_t         pend_off;
  uint64_t       dropped;       /* datagrams it did not take: it read too slowly */
  size_t         have;
  uint8_t        ts[EXT_TS_BUF];
  /* what is counted from open() on */
  uint64_t       datagrams;     /* of its group */
  uint64_t       lost;          /* ... that reached no command: none ran, or
                                   one ended; and those left out (dropped) of
                                   the commands that ended */
  uint64_t       packets;       /* given */
  int            framed;        /* its packets came in step */
  uint64_t       resyncs;       /* ... and were again after bytes between them */
} ext_t;

static void
ext_log ( const ext_t *t, int level, const char *what )
{
  if (t->host && t->host->log)
    t->host->log(t->host->ctx, level, "ext %s %s:%s - %s", t->name, t->group, t->portstr, what);
}

/*
 * What is left of a command after its stage: its process group, told to
 * end (SIGTERM). A thread waits for it - for the command, whose end it takes
 * note of (a host that waits for all its children may have done that
 * already), and for the rest of its group, a shell's children - and sends
 * SIGKILL to the group when it is not gone two seconds later. A host that
 * ends waits for these threads (that long at most) before it goes: they
 * would end with it, their SIGKILL with them.
 */
typedef struct ext_reaping {
  pid_t               pid;      /* the command: its process group too */
  int                 leader;   /* its end is still to be taken note of */
  struct ext_reaping *next;
} ext_reaping_t;

static pthread_mutex_t ext_reaping_lock = PTHREAD_MUTEX_INITIALIZER;
static ext_reaping_t  *ext_reapings;
static pid_t           ext_reaping_pid;  /* the process the list and its threads are of */

/* 1: nothing of the process group is left */
static int
ext_group_gone ( pid_t pid )
{
  return kill(-pid, 0) < 0 && errno == ESRCH;
}

static void
ext_reaping_end ( ext_reaping_t *r )
{
  ext_reaping_t **p;

  pthread_mutex_lock(&ext_reaping_lock);
  for (p = &ext_reapings; *p && *p != r; p = &(*p)->next)
    ;
  if (*p)
    *p = r->next;
  pthread_mutex_unlock(&ext_reaping_lock);
  free(r);
}

static void *
ext_reap ( void *arg )
{
  ext_reaping_t *r = arg;
  struct timespec ts = { .tv_sec = 0, .tv_nsec = 50000000 };
  int i;

  for (i = 0; i < EXT_KILL_S * 20; i++) {
    if (r->leader && waitpid(r->pid, NULL, WNOHANG) != 0)
      r->leader = 0;
    if (!r->leader && ext_group_gone(r->pid))
      break;
    nanosleep(&ts, NULL);
  }
  if (i == EXT_KILL_S * 20) {
    kill(-r->pid, SIGKILL);
    if (r->leader)
      waitpid(r->pid, NULL, 0);
  }
  ext_reaping_end(r);
  return NULL;
}

/* the end of the host (or of this library): the commands told to end are
 * given their time, and their SIGKILL. Not in a process the host forked
 * that ends with exit() (a program it could not start): that one has a copy
 * of the list and of the lock as they were, and none of the threads - it
 * would wait the whole time for nothing, or for a lock nobody gives back */
__attribute__((destructor))
static void
ext_reapings_wait ( void )
{
  const struct timespec ts = { .tv_sec = 0, .tv_nsec = 20000000 };
  const int64_t until = ext_now_us() + EXT_KILL_S * 1000000LL + 500000;
  int left;

  if (__atomic_load_n(&ext_reaping_pid, __ATOMIC_RELAXED) != getpid())
    return;
  for (;;) {
    pthread_mutex_lock(&ext_reaping_lock);
    left = ext_reapings != NULL;
    pthread_mutex_unlock(&ext_reaping_lock);
    if (!left || ext_now_us() >= until)
      return;
    nanosleep(&ts, NULL);
  }
}

/* SIGTERM to the process group of the command; a thread takes care of what
 * is left of it */
static void
ext_end ( pid_t pid )
{
  pthread_t th;
  pthread_attr_t at;
  ext_reaping_t *r;
  int leader;

  kill(-pid, SIGTERM);
  leader = waitpid(pid, NULL, WNOHANG) == 0;
  if (!leader && ext_group_gone(pid))
    return;
  if ((r = calloc(1, sizeof(*r))) == NULL) {
    kill(-pid, SIGKILL);
    return;
  }
  r->pid = pid;
  r->leader = leader;
  pthread_mutex_lock(&ext_reaping_lock);
  __atomic_store_n(&ext_reaping_pid, getpid(), __ATOMIC_RELAXED);
  r->next = ext_reapings;
  ext_reapings = r;
  pthread_mutex_unlock(&ext_reaping_lock);
  pthread_attr_init(&at);
  pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
  if (pthread_create(&th, &at, ext_reap, r)) {
    kill(-pid, SIGKILL);
    ext_reaping_end(r);
  }
  pthread_attr_destroy(&at);
}

static void
ext_stop ( ext_t *t )
{
  char what[96];

  if (t->dropped) {
    snprintf(what, sizeof(what), "%llu datagrams left out: the command did not read them fast enough",
             (unsigned long long)t->dropped);
    ext_log(t, 4, what);
    t->lost += t->dropped;
    t->dropped = 0;
  }
  if (t->in_fd >= 0)
    close(t->in_fd);
  if (t->out_fd >= 0)
    close(t->out_fd);
  t->in_fd = t->out_fd = -1;
  free(t->pend);
  t->pend = NULL;
  t->pend_len = t->pend_off = 0;
  t->have = 0;
  t->framed = 0;
  if (t->pid <= 0)
    return;
  ext_end(t->pid);
  t->pid = 0;
}

static int
ext_start ( ext_t *t )
{
  char *const argv[] = { t->path, t->group, t->portstr, NULL };
  const long maxfd = sysconf(_SC_OPEN_MAX);
  const pid_t host = getpid();
  struct sigaction dfl;
  sigset_t none;
  int sv[2];
  int pv[2];
  int fd;
  int sig;
  pid_t pid;

  t->started = ext_now_us();
  if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv))
    return -1;
  if (pipe2(pv, O_CLOEXEC)) {
    close(sv[0]);
    close(sv[1]);
    return -1;
  }
  memset(&dfl, 0, sizeof(dfl));
  dfl.sa_handler = SIG_DFL;
  sigemptyset(&dfl.sa_mask);
  sigemptyset(&none);
  pid = fork();
  if (pid < 0) {
    close(sv[0]);
    close(sv[1]);
    close(pv[0]);
    close(pv[1]);
    return -1;
  }
  if (pid == 0) {
    /* (the host has threads: only what is safe after a fork) */
    setsid();
    /* it ends with the thread that feeds it: also when the host ends or
     * dies without closing the stage (and its reaper with it) */
    prctl(PR_SET_PDEATHSIG, SIGTERM);
    if (getppid() != host)
      _exit(127);
    /* the signals as a shell has them: a host blocks nearly all of them in
     * its threads, and ignored ones would stay so (SIGPIPE: a pipeline in
     * the command would not end with its last part) */
    for (sig = 1; sig < NSIG; sig++)
      sigaction(sig, &dfl, NULL);
    sigprocmask(SIG_SETMASK, &none, NULL);
    if (dup2(sv[1], 0) < 0 || dup2(pv[1], 1) < 0)
      _exit(126);
    fd = open("/dev/null", O_WRONLY);
    if (fd >= 0)
      dup2(fd, 2);
    /* nothing of the host goes along: its tuners would stay open in the
     * command - all of its descriptors, however many it may have */
#ifdef SYS_close_range
    if (syscall(SYS_close_range, 3U, ~0U, 0U) != 0)
#endif
      for (fd = 3; fd < (maxfd > 0 && maxfd < 65536 ? maxfd : 65536); fd++)
        close(fd);
    execve(t->path, argv, t->envp);
    _exit(127);
  }
  close(sv[1]);
  close(pv[1]);
  fcntl(sv[0], F_SETFL, fcntl(sv[0], F_GETFL) | O_NONBLOCK);
  fcntl(pv[0], F_SETFL, fcntl(pv[0], F_GETFL) | O_NONBLOCK);
  t->pid = pid;
  t->in_fd = sv[0];
  t->out_fd = pv[0];
  return 0;
}

/* the packets of the command, whole ones from a sync byte on - as many as
 * are in step, each with its sync byte where the one before ends: bytes
 * that are none between them are skipped, and the packets found again (by
 * a sync byte with the next one a packet on, which is waited for; one in
 * step with what came before needs no second) */
static void
ext_packets ( ext_t *t )
{
  decap_unit_t o = { .stream = 0, .flags = 0 };
  size_t off = 0;
  size_t n;

  while (t->have - off >= 188) {
    /* (not in step: a sync byte alone is no packet - any byte of what a
     * command writes besides its packets may be one. It waits for the 188
     * bytes after it, so the first packet of a command goes out when its
     * second one is there) */
    if (t->ts[off] == 0x47 && !t->framed && t->have - off < 376)
      break;
    if (t->ts[off] != 0x47 || (!t->framed && t->ts[off + 188] != 0x47)) {
      if (t->framed)
        t->resyncs++;
      t->framed = 0;
      off++;
      continue;
    }
    for (n = 188; t->have - off - n >= 188 && t->ts[off + n] == 0x47; n += 188)
      ;
    o.data = t->ts + off;
    o.len = n;
    t->framed = 1;
    t->packets += n / 188;
    t->out(t->opaque, &o);
    off += n;
  }
  memmove(t->ts, t->ts + off, t->have - off);
  t->have -= off;
}

/* what the command wrote, EXT_READS buffers at most: one that writes faster
 * than it is read waits for the next feed() (its pipe is full), it does not
 * keep the host in here; 1: something came or may still come, 0: the
 * command ended */
static int
ext_read ( ext_t *t )
{
  ssize_t r;
  int i;

  for (i = 0; i < EXT_READS; i++) {
    r = read(t->out_fd, t->ts + t->have, sizeof(t->ts) - t->have);
    if (r > 0) {
      t->have += (size_t)r;
      ext_packets(t);
      continue;
    }
    if (r == 0)
      return 0;
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
  }
  return 1;
}

/* 1: taken (or left out: the command does not read fast enough), 0: its
 * input is closed */
static int
ext_write ( ext_t *t, const uint8_t *d, size_t len )
{
  /* (a UDP payload has 65527 bytes at most: its length fits two bytes) */
  uint8_t head[2] = { (uint8_t)(len >> 8), (uint8_t)len };
  struct iovec iov[2] = { { head, 2 }, { (void *)d, len } };
  struct msghdr mh = { .msg_iov = iov, .msg_iovlen = 2 };
  ssize_t r;
  size_t done;

  if (t->pend) {
    r = send(t->in_fd, t->pend + t->pend_off, t->pend_len - t->pend_off, MSG_NOSIGNAL | MSG_DONTWAIT);
    if (r < 0)
      return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR ? (t->dropped++, 1) : 0;
    t->pend_off += (size_t)r;
    if (t->pend_off < t->pend_len) {
      t->dropped++;
      return 1;
    }
    free(t->pend);
    t->pend = NULL;
  }
  r = sendmsg(t->in_fd, &mh, MSG_NOSIGNAL | MSG_DONTWAIT);
  if (r < 0)
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR ? (t->dropped++, 1) : 0;
  done = (size_t)r;
  if (done < len + 2) {
    /* a part went: the rest goes first, whole datagrams or none */
    t->pend_len = len + 2 - done;
    t->pend_off = 0;
    if ((t->pend = malloc(t->pend_len)) == NULL)
      return 0;
    if (done < 2) {
      memcpy(t->pend, head + done, 2 - done);
      memcpy(t->pend + 2 - done, d, len);
    } else {
      memcpy(t->pend, d + done - 2, t->pend_len);
    }
  }
  return 1;
}

static void
ext_feed ( void *inst, const decap_unit_t *u )
{
  ext_t *t = inst;
  size_t ulen;
  const uint8_t *d = decap_udp_payload(u->data, u->len, t->addr, t->port, &ulen);
  const int64_t now = ext_now_us();

  if (d != NULL)
    t->datagrams++;
  /* (started with the first datagram of its group, again with one after
   * it ended) */
  if (t->pid == 0) {
    if (d == NULL)
      return;
    if (now - t->started < EXT_RESTART_US) {
      t->lost++;
      return;
    }
    if (ext_start(t)) {
      t->lost++;
      ext_log(t, 3, "the command cannot be started");
      return;
    }
    if (t->starts++)
      ext_log(t, 6, "the command is started again");
  }
  /* a datagram of its own goes in; its output is looked at then, and now
   * and then with the datagrams of other groups (most of an IP stream) */
  if (d != NULL && !ext_write(t, d, ulen)) {
    t->lost++;
    ext_log(t, 4, "the command ended");
    ext_stop(t);
    return;
  }
  if (d == NULL && now - t->read_at < EXT_READ_US)
    return;
  t->read_at = now;
  if (!ext_read(t)) {
    ext_log(t, 4, "the command ended");
    ext_stop(t);
  }
}

/* in: the datagrams of its group; out: TS packets; errors: the datagrams that
 * reached no command, because none ran or it did not read fast enough (they
 * are lost here, not before the stage); resyncs: the times the packets of the
 * command were found again after bytes that were no packets */
static int
ext_stats ( void *inst, decap_stats_t *st )
{
  const ext_t *t = inst;

  st->in = t->datagrams;
  st->out = t->packets;
  st->lost = 0;
  st->errors = t->lost + t->dropped;
  st->resyncs = t->resyncs;
  return 0;
}

/* (a host may close it with its locks held, and the stages after it first:
 * nothing is read or waited for here) */
static void
ext_close ( void *inst )
{
  ext_t *t = inst;

  ext_stop(t);
  free(t->envp);
  free(t);
}

/* 1: a variable the stage sets itself */
static int
ext_env_own ( const char *e )
{
  static const char *const own[] = { EXT_ENV_SERVICE, EXT_ENV_PROVIDER };
  size_t i;
  size_t n;

  for (i = 0; i < sizeof(own) / sizeof(own[0]); i++) {
    n = strlen(own[i]);
    if (!strncmp(e, own[i], n) && e[n] == '=')
      return 1;
  }
  return 0;
}

/* what the host knows of the stream by a key, without control characters
 * (it ends up in a command line of the command); 0: nothing */
static int
ext_host_info ( const decap_host_t *h, const char *key, char *buf, size_t len )
{
  buf[0] = '\0';
  if (!DECAP_HOST_HAS(h, info) || !h->info(h->ctx, key, buf, len))
    return 0;
  buf[len - 1] = '\0';
  ext_printable(buf);
  return buf[strspn(buf, " ")] != '\0';
}

/* the environment of the command: that of the host, and what is known of
 * the stream - the name of the service it is in, as the host tells it, and
 * a provider for what the command makes: that of this service where its mux
 * names one, else what the format says. Never one that came along from
 * elsewhere */
static int
ext_environment ( ext_t *t, const decap_host_t *h )
{
  ext_format_t fm;
  char text[96];
  size_t n = 0;
  size_t i;
  size_t k = 0;

  while (environ && environ[n])
    n++;
  if ((t->envp = calloc(n + 3, sizeof(char *))) == NULL)
    return -1;
  for (i = 0; i < n; i++)
    if (!ext_env_own(environ[i]))
      t->envp[k++] = environ[i];
  if (ext_host_info(h, "service", text, sizeof(text))) {
    snprintf(t->service, sizeof(t->service), "%s=%s", EXT_ENV_SERVICE, text);
    t->envp[k++] = t->service;
  }
  if (ext_host_info(h, "provider", text, sizeof(text))) {
    snprintf(t->provider, sizeof(t->provider), "%s=%.64s", EXT_ENV_PROVIDER, text);
    t->envp[k++] = t->provider;
  } else if (ext_format_get(&fm, ext_dir(), t->name, h) && fm.provider[0]) {
    snprintf(t->provider, sizeof(t->provider), "%s=%s", EXT_ENV_PROVIDER, fm.provider);
    t->envp[k++] = t->provider;
  }
  t->envp[k] = NULL;
  return 0;
}

static void *
ext_open ( const decap_host_t *h, const char *address, decap_out_cb_t out, void *opaque )
{
  ext_t *t = calloc(1, sizeof(*t));

  if (t == NULL)
    return NULL;
  t->host = h;
  t->out = out;
  t->opaque = opaque;
  t->in_fd = t->out_fd = -1;
  if (!ext_address(address, &t->addr, &t->port, t->name)) {
    free(t);
    return NULL;
  }
  decap_addr_format(t->group, sizeof(t->group), t->addr, -1);
  snprintf(t->portstr, sizeof(t->portstr), "%u", t->port);
  snprintf(t->path, sizeof(t->path), "%s/%s", ext_dir(), t->name);
  if (!ext_runnable(t->path)) {
    ext_log(t, 3, "no such command in the directory of the external commands");
    free(t);
    return NULL;
  }
  if (ext_environment(t, h)) {
    free(t);
    return NULL;
  }
  /* the command starts with the first datagram of its group */
  t->started = ext_now_us() - EXT_RESTART_US;
  return t;
}

static const decap_stage_t decap_stage_ext = {
  DECAP_STAGE_HEAD("ext", "External", DECAP_IP, DECAP_TS),
  .probe_open  = ext_probe_open,
  .probe_feed  = ext_probe_feed,
  .probe_close = free,
  .open        = ext_open,
  .feed        = ext_feed,
  .close       = ext_close,
  .stats       = ext_stats,
  /* (what a command gives is of its making: it builds the TS) */
  .made        = DECAP_MADE_TSID | DECAP_MADE_ONID,
  /* the command is started for the stream, and what it starts (a decoder in
   * a container) takes its time: 16 s were seen with six at once */
  .start_ms    = 30000,
};

/* this stage is a plugin: what the library exports */
static const decap_stage_t *const ext_stages[] = { &decap_stage_ext, NULL };

const decap_stage_t *const *
tvh_decap_stages ( int host_abi )
{
  return host_abi == TVH_DECAP_ABI ? ext_stages : NULL;
}
