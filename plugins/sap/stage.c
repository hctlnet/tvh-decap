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
 */

#include "stage_util.h"

#define SAP_PORT   9875
#define SAP_NAMES  64
#define SAP_NAME   64     /* the bytes of a name: what a service name takes */

typedef struct sap_name {
  char target[48];
  char name[SAP_NAME + 1];
} sap_name_t;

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

/* a name for a stream: told when it is new, or another one than before */
static void
sap_probe_tell ( sap_probe_t *p, const char *target, const char *name )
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
  } else if (!strcmp(sn->name, name)) {
    return;
  }
  snprintf(sn->name, sizeof(sn->name), "%s", name);
  f.address = sn->target;
  f.label = sn->name;
  f.info = NULL;
  p->found(p->opaque, &f);
}

/* the value of a line of a description as a name: without what is no text
 * (control characters; a tab or the separator of a chain would not do in a
 * label), cut at a whole character of UTF-8 */
static void
sap_text ( char *buf, size_t len, const char *v, size_t n )
{
  size_t o = 0;
  size_t i;

  for (i = 0; i < n && o + 1 < len; i++)
    if ((unsigned char)v[i] >= 0x20 && v[i] != 0x7f)
      buf[o++] = v[i];
  while (o > 0 && ((unsigned char)buf[o - 1] & 0xc0) == 0x80 && i < n)
    o--;                        /* (cut within a character: without its start) */
  if (o > 0 && (unsigned char)buf[o - 1] >= 0xc0 && i < n)
    o--;
  while (o > 0 && buf[o - 1] == ' ')
    o--;
  buf[o] = '\0';
}

/* a description (SDP): the lines of one session with one stream */
static void
sap_probe_sdp ( sap_probe_t *p, const char *s, size_t n )
{
  char name[SAP_NAME + 1] = "";
  char info[SAP_NAME + 1] = "";
  char both[2 * SAP_NAME + 8];
  char target[48];
  unsigned a[4] = { 0, 0, 0, 0 };
  unsigned port = 0;
  unsigned pid = 0;
  int have_group = 0;
  int have_port = 0;
  int have_pid = 0;
  int media = 0;
  size_t i = 0;
  size_t e;
  char line[160];

  while (i < n) {
    for (e = i; e < n && s[e] != '\n' && s[e] != '\r'; e++)
      ;
    if (e - i >= 2 && s[i + 1] == '=' && e - i < sizeof(line)) {
      memcpy(line, s + i, e - i);
      line[e - i] = '\0';
      if (line[0] == 's')
        sap_text(name, sizeof(name), line + 2, e - i - 2);
      else if (line[0] == 'i' && !media)
        sap_text(info, sizeof(info), line + 2, e - i - 2);
      else if (line[0] == 'c')
        have_group = sscanf(line, "c=IN IP4 %3u.%3u.%3u.%3u", &a[0], &a[1], &a[2], &a[3]) == 4 &&
                     a[0] >= 224 && a[0] <= 239 && a[1] <= 255 && a[2] <= 255 && a[3] <= 255;
      else if (line[0] == 'm') {
        media++;
        have_port = sscanf(line, "m=audio %5u ", &port) == 1 && port > 0 && port <= 65535;
      } else if (!strncmp(line, "a=X-PID:", 8))
        have_pid = sscanf(line + 8, "%5u", &pid) == 1 && pid < 0x1fff;
    }
    i = e + 1;
  }
  /* one audio stream at a group, and where it is */
  if (media != 1 || !have_group || !have_port || !have_pid)
    return;
  /* senders fill the two lines differently: the name in the session and
   * what is coded in the information (7E 12554V), the name with its region
   * in the information (30W), the channel in the session and the name in
   * the information (30W). Neither is taken for the other: both, the same
   * once */
  if (info[0] && strcmp(info, name)) {
    snprintf(both, sizeof(both), "%s%s%s", name, name[0] ? " \xc2\xb7 " : "", info);
    sap_text(name, sizeof(name), both, strlen(both));
  }
  if (!name[0])
    return;
  snprintf(target, sizeof(target), "pid=%u %u.%u.%u.%u:%u", pid, a[0], a[1], a[2], a[3], port);
  sap_probe_tell(p, target, name);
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
