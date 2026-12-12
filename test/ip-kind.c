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
 * TelliCast groups in the IP statistic: told by the address of the sender
 * in their header (two datagrams in a row), named by their packets of type
 * 0x20, and listed by name in the text of the probe. Datagrams built here,
 * as the streams of EUMETCast on 13E have them. DVB-NIP: told by its
 * announcement channel (224.0.23.14 or ff0x::12d, port 3937).
 */

#include "ip_stats.h"
#include "content.h"

#include <stdio.h>
#include <string.h>

static int fails;

static const uint8_t SENDER[4] = { 192, 168, 1, 1 };
static const uint8_t OTHER[4] = { 192, 168, 1, 2 };

/* an IPv4 UDP datagram from src to group 224.223.222.<g>:port with the
 * payload p (n bytes) into the statistic */
static void
datagram_to ( ip_stats_t *st, const uint8_t *src, const uint8_t *dst, int port,
              const uint8_t *p, size_t n )
{
  uint8_t d[1600];

  memset(d, 0, 28);
  d[0] = 0x45;
  d[2] = (uint8_t)((28 + n) >> 8);
  d[3] = (uint8_t)(28 + n);
  d[8] = 16;
  d[9] = 17;
  memcpy(d + 12, src, 4);
  memcpy(d + 16, dst, 4);
  d[22] = (uint8_t)(port >> 8);
  d[23] = (uint8_t)port;
  d[24] = (uint8_t)((8 + n) >> 8);
  d[25] = (uint8_t)(8 + n);
  memcpy(d + 28, p, n);
  ip_stats_ipv4(st, d, 28 + n);
}

/* an IPv6 UDP datagram to dst (16 bytes):port */
static void
datagram6 ( ip_stats_t *st, const uint8_t *dst, int port, const uint8_t *p, size_t n )
{
  uint8_t d[1600];

  memset(d, 0, 48);
  d[0] = 0x60;
  d[4] = (uint8_t)((8 + n) >> 8);
  d[5] = (uint8_t)(8 + n);
  d[6] = 17;
  d[7] = 16;
  d[23] = 1;
  memcpy(d + 24, dst, 16);
  d[42] = (uint8_t)(port >> 8);
  d[43] = (uint8_t)port;
  d[44] = (uint8_t)((8 + n) >> 8);
  d[45] = (uint8_t)(8 + n);
  memcpy(d + 48, p, n);
  ip_stats_ipv6(st, d, 48 + n);
}

static void
datagram ( ip_stats_t *st, const uint8_t *src, int g, int port, const uint8_t *p, size_t n )
{
  uint8_t d[1600];

  memset(d, 0, 28);
  d[0] = 0x45;
  d[2] = (uint8_t)((28 + n) >> 8);
  d[3] = (uint8_t)(28 + n);
  d[8] = 16;
  d[9] = 17;
  memcpy(d + 12, src, 4);
  d[16] = 224; d[17] = 223; d[18] = 222; d[19] = (uint8_t)g;
  d[22] = (uint8_t)(port >> 8);
  d[23] = (uint8_t)port;
  d[24] = (uint8_t)((8 + n) >> 8);
  d[25] = (uint8_t)(8 + n);
  memcpy(d + 28, p, n);
  ip_stats_ipv4(st, d, 28 + n);
}

/* a TelliCast payload of type `type` with the sender `in` in its header;
 * name: that of the channel (type 0x20) */
static size_t
tellicast ( uint8_t *p, uint8_t type, const uint8_t *in, const char *name )
{
  size_t l;

  memset(p, 0xa5, 300);
  p[0] = 0x01;
  p[1] = type;
  p[2] = 0x97;
  p[3] = 0xc8;
  memset(p + 4, 0, 12);
  memcpy(p + 16, in, 4);
  if (name == NULL)
    return 300;
  l = strlen(name) + 1;
  p[53] = (uint8_t)l;
  memcpy(p + 54, name, l);
  return 54 + l + 1;
}

static const ip_flow_t *
flow ( const ip_stats_t *st, int g )
{
  int i;

  for (i = 0; i < st->nflows; i++)
    if (st->flows[i].addr[3] == g)
      return &st->flows[i];
  return NULL;
}

static void
expect ( const char *what, int ok )
{
  if (!ok) {
    fprintf(stderr, "ip-kind: %s\n", what);
    fails++;
  }
}

int
main ( void )
{
  static ip_stats_t st;
  uint8_t p[1100];
  char text[512];
  const ip_flow_t *f;
  size_t n;
  int i;

  /* a channel: data, then its name; the announcements */
  for (i = 0; i < 6; i++) {
    n = tellicast(p, i == 3 ? 0x20 : 0x00, SENDER, i == 3 ? "E1B-EPS-11" : NULL);
    datagram(&st, SENDER, 240, 7122, p, n);
    datagram(&st, SENDER, 240, 7122, p, n);
    n = tellicast(p, i == 2 ? 0x20 : 0x01, SENDER, i == 2 ? "TSL Announcement Channel" : NULL);
    datagram(&st, SENDER, 223, 4711, p, n);
  }
  f = flow(&st, 240);
  expect("the channel is no TelliCast group", f && f->kind == IP_FLOW_TELLICAST);
  expect("the channel has no name", f && !strcmp(f->name, "E1B-EPS-11"));
  f = flow(&st, 223);
  expect("the announcements are no TelliCast group", f && f->kind == IP_FLOW_TELLICAST);
  expect("the announcements have no name", f && !strcmp(f->name, "TSL Announcement Channel"));

  /* the address in the header is not that of the sender: no TelliCast */
  for (i = 0; i < 8; i++) {
    n = tellicast(p, 0x00, OTHER, NULL);
    datagram(&st, SENDER, 1, 2010, p, n);
  }
  f = flow(&st, 1);
  expect("another address in the header is TelliCast", f && f->kind == IP_FLOW_UDP);

  /* one datagram alike among others: no TelliCast (two in a row tell it) */
  for (i = 0; i < 8; i++) {
    n = tellicast(p, 0x00, SENDER, NULL);
    if (i != 4)
      p[10] = 0x55;
    datagram(&st, SENDER, 2, 2020, p, n);
  }
  f = flow(&st, 2);
  expect("a single datagram tells TelliCast", f && f->kind == IP_FLOW_UDP);

  /* a name without its closing zero, or with a byte that is no text: none */
  n = tellicast(p, 0x20, SENDER, "E1H-RDS-1");
  p[53 + p[53]] = 'x';
  expect("a name without its zero is taken", !ip_tellicast_name(p, n, text, sizeof(text)));
  n = tellicast(p, 0x20, SENDER, "E1H-RDS-1");
  p[56] = 0x01;
  expect("a name with a control byte is taken", !ip_tellicast_name(p, n, text, sizeof(text)));
  n = tellicast(p, 0x00, SENDER, "E1H-RDS-1");
  expect("a name in a packet of type 0 is taken", !ip_tellicast_name(p, n, text, sizeof(text)));

  /* the text: the kinds, then the names, the largest channel first */
  decap_ip_text(&st, 0, text, sizeof(text));
  expect("the text has no tellicast groups", strstr(text, "2 tellicast") != NULL);
  expect("the text does not name the channels",
         strstr(text, "; TelliCast E1B-EPS-11, TSL Announcement Channel") != NULL);
  /* short: what does not fit whole is "..." */
  decap_ip_text(&st, 0, text, 80);
  expect("a short text cuts a name", strstr(text, "Announcement") == NULL &&
         strstr(text, "E1B-EPS-11, ...") != NULL);

  /* the content: a kind with more than half of the bytes; none where
   * nothing known (udp) has as much */
  {
    static ip_stats_t a, b;
    const char *ca, *cb;

    for (i = 0; i < 6; i++) {
      n = tellicast(p, 0x00, SENDER, NULL);
      datagram(&a, SENDER, 240, 7122, p, n);
      datagram(&b, SENDER, 240, 7122, p, n);
      n = tellicast(p, 0x00, OTHER, NULL);
      datagram(&b, SENDER, 1, 2010, p, n);
      datagram(&b, SENDER, 1, 2010, p, n);
    }
    ca = decap_ip_content(&a);
    cb = decap_ip_content(&b);
    expect("a group of TelliCast alone is no content tellicast", ca && !strcmp(ca, "tellicast"));
    expect("TelliCast with a third of the bytes is the content", cb == NULL);
  }

  /* DVB-NIP: its announcement channel, however small beside the files;
   * a group or port next to it is none */
  {
    static ip_stats_t a, b, c, v6, v6b;
    static const uint8_t ANN[4] = { 224, 0, 23, 14 }, NEXT[4] = { 224, 0, 23, 15 };
    static const uint8_t FILES[4] = { 239, 1, 1, 1 };
    uint8_t g6[16] = { 0xff, 0x05 };
    const char *x;

    memset(p, 0x10, 1000);
    for (i = 0; i < 50; i++) {
      datagram_to(&a, SENDER, FILES, 4000, p, 1000);
      datagram_to(&b, SENDER, FILES, 4000, p, 1000);
      datagram_to(&c, SENDER, FILES, 4000, p, 1000);
    }
    datagram_to(&a, SENDER, ANN, 3937, p, 100);
    datagram_to(&b, SENDER, NEXT, 3937, p, 100);
    datagram_to(&c, SENDER, ANN, 3938, p, 100);
    x = decap_ip_content(&a);
    expect("the announcement channel is no DVB-NIP", x && !strcmp(x, "dvb-nip"));
    expect("the group beside it is DVB-NIP", decap_ip_content(&b) == NULL);
    expect("another port is DVB-NIP", decap_ip_content(&c) == NULL);

    g6[14] = 0x01;
    g6[15] = 0x2d;
    datagram6(&v6, g6, 3937, p, 100);
    x = decap_ip_content(&v6);
    expect("ff05::12d is no DVB-NIP", x && !strcmp(x, "dvb-nip"));
    g6[15] = 0x2e;
    datagram6(&v6b, g6, 3937, p, 100);
    expect("ff05::12e is DVB-NIP", decap_ip_content(&v6b) == NULL);
  }

  /* DVB-NIP: what a stream says it is (EXT_NACI, ETSI TS 103 876 8.7): an
   * LCT packet of TSI 1 without payload, its header extension of type 68 */
  {
    static ip_stats_t a, b;
    static const uint8_t ANN[4] = { 224, 0, 23, 14 };
    /* version 1, S=0 H=1 (TSI and TOI 16 bits), HDR_LEN 8 words: CCI,
     * TSI 1, TOI 0, EXT_NACI of 5 words (ids 318, 7500, 0, 17702, the name
     * "EUTELSAT"), its FEC payload id */
    static const uint8_t naci[] = {
      0x10, 0x10, 8, 0, 0, 0, 0, 0, 0, 1, 0, 0,
      68, 5, 0x01, 0x3e, 0x1d, 0x4c, 0x00, 0x00, 0x45, 0x26, 0, 8,
      'E', 'U', 'T', 'E', 'L', 'S', 'A', 'T', 0, 0, 0, 0,
    };
    static uint8_t tsi0[sizeof(naci)];
    static const char *want = "DVB-NIP EUTELSAT: network 318, carrier 7500, link 0, service 17702; multicast ";
    char line[256];

    memcpy(tsi0, naci, sizeof(naci));
    tsi0[9] = 0;
    datagram_to(&a, SENDER, ANN, 3937, naci, sizeof(naci));
    datagram_to(&b, SENDER, ANN, 3937, tsi0, sizeof(tsi0));
    expect("EXT_NACI is not read",
           a.nip_naci.have && a.nip_naci.network == 318 && a.nip_naci.carrier == 7500 && a.nip_naci.link == 0 &&
           a.nip_naci.service == 17702 && !strcmp(a.nip_naci.provider, "EUTELSAT"));
    expect("an EXT_NACI of another session than TSI 1 is read", !b.nip_naci.have);
    decap_ip_text(&a, 0, line, sizeof(line));
    expect("the information line does not begin with what the stream says it is",
           !strncmp(line, want, strlen(want)));
  }

  if (fails)
    return 1;
  printf("ip-kind: ok\n");
  return 0;
}
