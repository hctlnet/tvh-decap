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
 * sap: the session announcements (SAP, RFC 2974, with a description in SDP,
 * RFC 8866) that a sender of radio feeds puts beside its streams: for each
 * stream its name, the group and port it is sent to and - in an attribute of
 * these senders, "a=X-PID:<pid>" - the PID of the transport stream that
 * carries its datagrams. What a service description table is for a TS: the
 * streams themselves name nothing.
 *
 * The stage unpacks nothing (DECAP_MADE_NOTHING). Its probe tells the names,
 * each as a find with DECAP_FOUND_NAME: the address says where the stream is
 * from the mux down ("pid=1001 229.0.0.1:10001"), the label what it is called:
 * the session name "s=" of the description and its information line "i=", as
 * "<s> \u00b7 <i>" - one of them where the other is missing or the same.
 * An announcement without the PID names nothing here: a group alone does
 * not say where in the mux it is.
 *
 * Some streams are taken by their group, whatever their ports are: rtp-av
 * makes one service of the picture and the sound it finds there. A session
 * with a picture, with sound in Opus or with several streams therefore names
 * its group as well ("pid=1001 229.0.0.1").
 */

#include "stage_util.h"

#include <strings.h>

#define SAP_PORT   9875
#define SAP_NAMES  64
#define SAP_NAME   64     /* the bytes of a name: what a service name takes */

typedef struct sap_name {
  char     target[48];
  unsigned port;          /* of a group: the port of the session that names it */
  char     name[SAP_NAME + 1];
} sap_name_t;

/* a stream of a session: a media description of SDP */
typedef struct sap_stream {
  uint32_t group;         /* 0: none */
  unsigned port;          /* 0: none */
  int      pid;           /* -1: it does not say */
  enum { SAP_DATA, SAP_AUDIO, SAP_VIDEO } kind;
} sap_stream_t;

/* what a description says of its session */
typedef struct sap_session {
  sap_stream_t first;
  int          streams;
  int          apart;     /* they are not all at one group in one PID */
  int          by_group;  /* one of them is taken by its group (rtp-av) */
  sap_stream_t only[3];   /* the last one of each kind ... */
  int          count[3];  /* ... and how many of that kind there are */
} sap_session_t;

typedef struct sap_probe {
  decap_found_cb_t found;
  void            *opaque;
  int              n;
  sap_name_t       names[SAP_NAMES];
} sap_probe_t;

static void *
sap_probe_open ( const decap_host_t *h, decap_found_cb_t found, void *opaque )
{
  sap_probe_t *p = calloc(1, sizeof(*p));

  (void)h;
  if (p == NULL)
    return NULL;
  p->found = found;
  p->opaque = opaque;
  return p;
}

/* A name for a stream, or for its group (then port is that of the session,
 * else 0). It is told when it is new or has changed. Of several sessions at a
 * group only the first one names it: their announcements come in turn, and
 * each would replace the name of the other */
static void
sap_probe_tell ( sap_probe_t *p, const char *target, unsigned port, const char *name )
{
  decap_found_t f = { .flags = DECAP_FOUND_NAME };
  sap_name_t *sn = NULL;
  int i;

  for (i = 0; i < p->n && sn == NULL; i++)
    if (!strcmp(p->names[i].target, target))
      sn = &p->names[i];
  if (sn == NULL) {
    if (p->n == SAP_NAMES)
      return;
    sn = &p->names[p->n++];
    snprintf(sn->target, sizeof(sn->target), "%s", target);
    sn->port = port;
  } else if (sn->port != port || !strcmp(sn->name, name)) {
    return;
  }
  snprintf(sn->name, sizeof(sn->name), "%s", name);
  f.address = sn->target;
  f.label = sn->name;
  f.info = NULL;
  p->found(p->opaque, &f);
}

/* how many of the n bytes at v the first character takes in UTF-8; 0: it is
 * not UTF-8 (a byte of another character set, or a character cut off) */
static size_t
sap_utf8 ( const unsigned char *v, size_t n )
{
  size_t l = 1;
  size_t i;

  if (v[0] >= 0x80) {
    l = v[0] >= 0xf0 ? 4 : v[0] >= 0xe0 ? 3 : 2;
    if (v[0] < 0xc2 || v[0] > 0xf4 || l > n)
      return 0;
    for (i = 1; i < l; i++)
      if ((v[i] & 0xc0) != 0x80)
        return 0;
    /* (longer than necessary, half of a surrogate pair, or beyond the last
     * code point) */
    if ((v[0] == 0xe0 && v[1] < 0xa0) || (v[0] == 0xed && v[1] > 0x9f) ||
        (v[0] == 0xf0 && v[1] < 0x90) || (v[0] == 0xf4 && v[1] > 0x8f))
      return 0;
  }
  return l;
}

/* The value of a line of a description as a name in UTF-8, cut at a whole
 * character. A description is written in UTF-8 unless it names another
 * character set (RFC 8866, 6.10); latin1: it named ISO-8859-1. Control
 * characters are left out, as a tab or the separator of a chain has no place
 * in a label, and "?" stands for a byte that is not UTF-8. */
static void
sap_text ( char *buf, size_t len, const char *v, size_t n, int latin1 )
{
  const unsigned char *b = (const unsigned char *)v;
  unsigned char c[4];           /* the character as it is written */
  size_t l;                     /* ... and its bytes */
  size_t took;                  /* the bytes it had in the value */
  size_t o = 0;
  size_t i;

  for (i = 0; i < n; i += took) {
    took = l = latin1 ? 1 : sap_utf8(b + i, n - i);
    if (l == 0) {
      took = l = 1;
      c[0] = '?';
    } else if (latin1 && b[i] >= 0x80) {
      l = 2;
      c[0] = 0xc0 | b[i] >> 6;
      c[1] = 0x80 | (b[i] & 0x3f);
    } else {
      memcpy(c, b + i, l);
    }
    if (c[0] < 0x20 || c[0] == 0x7f || (c[0] == 0xc2 && c[1] < 0xa0))
      continue;
    if (o + l >= len)
      break;
    memcpy(buf + o, c, l);
    o += l;
  }
  while (o > 0 && buf[o - 1] == ' ')
    o--;
  buf[o] = '\0';
}

/* a stream of the session is complete: the lines after it are of another one */
static void
sap_session_stream ( sap_session_t *ss, const sap_stream_t *st )
{
  if (ss->streams++ == 0)
    ss->first = *st;
  else if (st->group != ss->first.group || st->pid != ss->first.pid)
    ss->apart = 1;
  ss->by_group |= st->kind == SAP_VIDEO || ss->streams > 1;
  ss->only[st->kind] = *st;
  ss->count[st->kind]++;
}

/* a line of a description, about the session or the stream it belongs to */
static void
sap_session_line ( sap_session_t *ss, sap_stream_t *st, const char *line )
{
  unsigned a[4];
  unsigned v;
  const char *c;

  if (line[0] == 'c') {
    st->group = 0;
    if (sscanf(line, "c=IN IP4 %3u.%3u.%3u.%3u", &a[0], &a[1], &a[2], &a[3]) == 4 &&
        a[0] >= 224 && a[0] <= 239 && a[1] <= 255 && a[2] <= 255 && a[3] <= 255)
      st->group = a[0] << 24 | a[1] << 16 | a[2] << 8 | a[3];
  } else if (line[0] == 'm') {
    st->kind = !strncmp(line, "m=audio ", 8) ? SAP_AUDIO : !strncmp(line, "m=video ", 8) ? SAP_VIDEO : SAP_DATA;
    c = strchr(line, ' ');
    st->port = c != NULL && sscanf(c, " %5u ", &v) == 1 && v <= 65535 ? v : 0;
  } else if (!strncmp(line, "a=X-PID:", 8)) {
    st->pid = sscanf(line + 8, "%5u", &v) == 1 && v < 0x1fff ? (int)v : -1;
  } else if (!strncmp(line, "a=rtpmap:", 9) && (c = strchr(line, ' ')) != NULL) {
    ss->by_group |= !strncasecmp(c + 1, "opus/", 5);
  }
}

/* a description (SDP): the name of a session, and where its streams are */
static void
sap_probe_sdp ( sap_probe_t *p, const char *s, size_t n )
{
  sap_session_t ss = { .streams = 0 };
  sap_stream_t common = { .pid = -1 };          /* what is said before the first stream: for all */
  sap_stream_t stream = common;
  char name[SAP_NAME + 1] = "";
  char info[SAP_NAME + 1] = "";
  char both[2 * SAP_NAME + 8];
  char target[48];
  char line[160];
  const char *title = NULL;
  const char *about = NULL;
  const sap_stream_t *st;
  size_t title_len = 0;
  size_t about_len = 0;
  size_t i = 0;
  size_t e;
  size_t o;
  int within = 0;
  int latin1 = 0;
  int k;

  while (i < n) {
    for (e = i; e < n && s[e] != '\n' && s[e] != '\r'; e++)
      ;
    if (e - i >= 2 && s[i + 1] == '=' && e - i < sizeof(line)) {
      memcpy(line, s + i, e - i);
      line[e - i] = '\0';
      if (line[0] == 's') {
        title = s + i + 2;
        title_len = e - i - 2;
      } else if (line[0] == 'i' && !within) {
        about = s + i + 2;
        about_len = e - i - 2;
      } else if (!strncmp(line, "a=charset:", 10)) {
        latin1 = !strcasecmp(line + 10, "ISO-8859-1");
      } else if (line[0] == 'm') {
        if (within)
          sap_session_stream(&ss, &stream);
        within = 1;
        stream = common;
        sap_session_line(&ss, &stream, line);
      } else {
        sap_session_line(&ss, within ? &stream : &common, line);
      }
    }
    i = e + 1;
  }
  if (within)
    sap_session_stream(&ss, &stream);
  /* senders fill the two lines differently: the name in the session and
   * what is coded in the information (7E 12554V), the name with its region
   * in the information (30W), the channel in the session and the name in
   * the information (30W). Neither is taken for the other: both, the same
   * once. ("-": the session has no name, RFC 8866, 5.3) */
  if (title != NULL)
    sap_text(name, sizeof(name), title, title_len, latin1);
  if (about != NULL)
    sap_text(info, sizeof(info), about, about_len, latin1);
  if (!strcmp(name, "-"))
    name[0] = '\0';
  if (info[0] && strcmp(info, name)) {
    snprintf(both, sizeof(both), "%s%s%s", name, name[0] ? " \xc2\xb7 " : "", info);
    sap_text(name, sizeof(name), both, strlen(both), 0);
  }
  if (!name[0])
    return;
  /* the stream that is the only one of its kind (with two, the name would not
   * say which one it means) ... */
  for (k = SAP_AUDIO; k <= SAP_VIDEO; k++) {
    st = &ss.only[k];
    if (ss.count[k] != 1 || !st->group || !st->port || st->pid < 0)
      continue;
    o = (size_t)snprintf(target, sizeof(target), "pid=%d ", st->pid);
    decap_addr_format(target + o, sizeof(target) - o, st->group, (int)st->port);
    sap_probe_tell(p, target, 0, name);
  }
  /* ... and the group */
  st = &ss.first;
  if (!ss.by_group || ss.apart || !st->group || !st->port || st->pid < 0)
    return;
  o = (size_t)snprintf(target, sizeof(target), "pid=%d ", st->pid);
  decap_addr_format(target + o, sizeof(target) - o, st->group, -1);
  sap_probe_tell(p, target, st->port, name);
}

static void
sap_probe_feed ( void *probe, const decap_unit_t *u )
{
  sap_probe_t *p = probe;
  uint32_t addr;
  uint16_t port;
  size_t n;
  size_t h;
  const uint8_t *d = decap_udp_multicast(u->data, u->len, &addr, &port, &n);
  const char *s;

  if (d == NULL || port != SAP_PORT || n < 8)
    return;
  /* the header: version 1; an announcement (not a deletion), neither
   * encrypted nor compressed; an origin of IPv4 or IPv6; authentication
   * data of so many words */
  if ((d[0] >> 5) != 1 || (d[0] & 0x07))
    return;
  h = 4 + ((d[0] & 0x10) ? 16 : 4) + 4 * (size_t)d[1];
  if (h >= n)
    return;
  /* the type of the payload, if it is told ("application/sdp" then); a
   * description begins with its version line */
  s = (const char *)d + h;
  n -= h;
  if (n < 3 || memcmp(s, "v=0", 3)) {
    if (n < 16 || memcmp(s, "application/sdp", 16))
      return;
    s += 16;
    n -= 16;
  }
  sap_probe_sdp(p, s, n);
}

static void
sap_probe_close ( void *probe )
{
  free(probe);
}

/* nothing is unpacked: no address is one of this stage */
static void *
sap_stage_open ( const decap_host_t *h, const char *address, decap_out_cb_t out, void *opaque )
{
  (void)h;
  (void)address;
  (void)out;
  (void)opaque;
  return NULL;
}

static void
sap_stage_feed ( void *inst, const decap_unit_t *u )
{
  (void)inst;
  (void)u;
}

static void
sap_stage_close ( void *inst )
{
  (void)inst;
}

static const decap_stage_t decap_stage_sap = {
  DECAP_STAGE_HEAD("sap", "SAP", DECAP_IP, DECAP_TS),
  .probe_open  = sap_probe_open,
  .probe_feed  = sap_probe_feed,
  .probe_close = sap_probe_close,
  .open        = sap_stage_open,
  .feed        = sap_stage_feed,
  .close       = sap_stage_close,
  .made        = DECAP_MADE_NOTHING,
};

static const decap_stage_t *const sap_stages[] = { &decap_stage_sap, NULL };

const decap_stage_t *const *
tvh_decap_stages ( int host_abi )
{
  return host_abi == TVH_DECAP_ABI ? sap_stages : NULL;
}
