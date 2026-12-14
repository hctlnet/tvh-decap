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
 * mpe: the IP datagrams in the datagram sections (EN 301 192, table 0x3E) of
 * one PID of a TS input. Address: "pid=<n>".
 */

#include "stage_util.h"
#include "content.h"
#include "mpe.h"

typedef struct mpe_stage {
  const decap_host_t *host;
  int            pid;
  mpe_t         *mpe;
  decap_out_cb_t out;
  void          *opaque;
  uint64_t       datagrams;     /* given */
  int            crc_told;      /* that the CRC-32 of its sections is wrong */
} mpe_stage_t;

static int
mpe_stage_in_pids ( const char *address, uint16_t *pids, int max )
{
  return decap_pid_in_pids(decap_addr_num(address, "pid"), pids, max);
}

static void
mpe_stage_close ( void *inst )
{
  mpe_stage_t *m = inst;

  mpe_destroy(m->mpe);
  free(m);
}

static void *
mpe_stage_open ( const decap_host_t *h, const char *address, decap_out_cb_t out, void *opaque )
{
  const long pid = decap_addr_num(address, "pid");
  mpe_stage_t *m;

  if (pid < 0 || pid > 0x1fff)
    return NULL;
  m = calloc(1, sizeof(*m));
  if (m == NULL)
    return NULL;
  m->host = h;
  m->pid = (int)pid;
  m->out = out;
  m->opaque = opaque;
  m->mpe = mpe_create();
  if (m->mpe == NULL) {
    free(m);
    return NULL;
  }
  return m;
}

static void
mpe_stage_datagram ( void *opaque, const mpe_datagram_t *d )
{
  mpe_stage_t *m = opaque;
  const decap_unit_t u = { .data = d->data, .len = d->len, .stream = 0, .flags = 0 };

  if (d->ethertype != 0x0800 && d->ethertype != 0x86dd)
    return;
  m->datagrams++;
  m->out(m->opaque, &u);
}

static void
mpe_stage_feed ( void *inst, const decap_unit_t *u )
{
  mpe_stage_t *m = inst;

  mpe_feed(m->mpe, u->data, u->len, m->pid, mpe_stage_datagram, m);
  /* (told once: the sender writes a wrong CRC-32, and the sections are
   * taken by the checksums of their UDP datagrams) */
  if (!m->crc_told && mpe_counts(m->mpe)->crc_udp) {
    m->crc_told = 1;
    if (m->host != NULL && m->host->log != NULL)
      m->host->log(m->host->ctx, 6, "mpe: PID %d: the CRC-32 of its sections is wrong; they are taken "
                   "by the checksums of their UDP datagrams", m->pid);
  }
}

/* datagram sections in, IP datagrams out; the sections cut by a loss and
 * those dropped for their CRC-32 or length */
static int
mpe_stage_stats ( void *inst, decap_stats_t *st )
{
  const mpe_stage_t *m = inst;
  const mpe_counts_t *c = mpe_counts(m->mpe);

  st->in = c->sections;
  st->out = m->datagrams;
  st->lost = c->lost;
  st->errors = c->errors;
  st->resyncs = 0;
  return 0;
}

/* the probe: the PIDs of the TS with datagram sections, and what their
 * datagrams carry */
typedef struct mpe_probe_pid {
  uint64_t   ip;                /* IPv4 and IPv6 datagrams */
  uint64_t   other;             /* datagrams of other protocols */
  int64_t    first;             /* the clock of the host at the first one and the last */
  int64_t    last;
  ip_stats_t st;
} mpe_probe_pid_t;

typedef struct mpe_probe {
  const decap_host_t *host;
  decap_found_cb_t    found;
  void               *opaque;
  mpe_pids_t          pids;
} mpe_probe_t;

static void *
mpe_probe_open ( const decap_host_t *h, decap_found_cb_t found, void *opaque )
{
  mpe_probe_t *p = calloc(1, sizeof(*p));

  if (p == NULL)
    return NULL;
  p->host = h;
  p->found = found;
  p->opaque = opaque;
  return p;
}

static void
mpe_probe_tell ( const mpe_probe_t *p, const mpe_pid_t *mp, const char *info )
{
  const mpe_probe_pid_t *pp = mp->user;
  decap_found_t f = { .flags = DECAP_FOUND_CONTENT };
  char address[16];
  char label[16];

  snprintf(address, sizeof(address), "pid=%u", mp->pid);
  snprintf(label, sizeof(label), "PID %u", mp->pid);
  f.address = address;
  f.label = label;
  f.info = info;
  /* (with the info line: what the PID carried, when the probe ends) */
  f.content = info && pp ? decap_ip_content(&pp->st) : NULL;
  p->found(p->opaque, &f);
}

static void
mpe_probe_datagram ( void *opaque, mpe_pid_t *mp, const mpe_datagram_t *d )
{
  const mpe_probe_t *p = opaque;
  mpe_probe_pid_t *pp = mp->user;

  if (pp == NULL) {             /* the first one of the PID */
    pp = mp->user = calloc(1, sizeof(*pp));
    if (pp == NULL)
      return;
    pp->first = decap_now(p->host);
  }
  pp->last = decap_now(p->host);
  if (d->ethertype == 0x0800)
    ip_stats_ipv4(&pp->st, d->data, d->len);
  else if (d->ethertype == 0x86dd)
    ip_stats_ipv6(&pp->st, d->data, d->len);
  else {
    pp->other++;
    return;
  }
  /* IP: the PID is told now, what it carries when the probe ends */
  if (pp->ip++ == 0)
    mpe_probe_tell(p, mp, NULL);
}

static void
mpe_probe_feed ( void *probe, const decap_unit_t *u )
{
  mpe_probe_t *p = probe;

  mpe_pids_feed(&p->pids, u->data, u->len, mpe_probe_datagram, p);
}

/* what the PID carried: its IP traffic (and that the CRC-32 of its sections
 * is wrong, when they were taken by their UDP checksums), or that its
 * datagrams are no IP, or that its sections are scrambled; NULL: no
 * datagram section got whole */
static const char *
mpe_probe_info ( const mpe_pid_t *mp, char *info, size_t len )
{
  const mpe_probe_pid_t *pp = mp->user;
  const mpe_counts_t *c = mpe_counts(mp->mpe);
  size_t n;

  if (pp && pp->ip) {
    if ((n = decap_ip_text(&pp->st, pp->last - pp->first, info, len)) == 0)
      n = (size_t)snprintf(info, len, "IP");
    if (c->crc_udp && n < len)
      snprintf(info + n, len - n, "; CRC-32 wrong, taken by the UDP checksum");
  } else if (pp && pp->other) {
    snprintf(info, len, "no IP");
  } else if (c->scrambled) {
    snprintf(info, len, "scrambled");
  } else {
    return NULL;
  }
  return info;
}

static void
mpe_probe_close ( void *probe )
{
  mpe_probe_t *p = probe;
  char info[512];
  int i;

  for (i = 0; i < p->pids.n; i++)
    if (mpe_probe_info(&p->pids.p[i], info, sizeof(info)))
      mpe_probe_tell(p, &p->pids.p[i], info);
  mpe_pids_clear(&p->pids, free);
  free(p);
}

const decap_stage_t decap_stage_mpe = {
  DECAP_STAGE_HEAD("mpe", "MPE", DECAP_TS, DECAP_IP),
  .probe_open  = mpe_probe_open,
  .probe_feed  = mpe_probe_feed,
  .probe_close = mpe_probe_close,
  .open        = mpe_stage_open,
  .feed        = mpe_stage_feed,
  .close       = mpe_stage_close,
  .in_pids     = mpe_stage_in_pids,
  .stats       = mpe_stage_stats,
};
