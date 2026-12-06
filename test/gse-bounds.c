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
 * What a GSE decoder (src/gse.c) keeps of PDUs that are not whole: a stream
 * that begins PDUs of 64 KB in every fragment ID and never ends them does
 * not make it hold more than its budget, and a PDU in fragments is still put
 * together afterwards. Frames of continuous GSE, built here.
 */

#include "gse.h"

#include <stdio.h>
#include <string.h>

#define DATA_FIELD 4000

static uint8_t
crc8 ( const uint8_t *p, int len )
{
  uint8_t c = 0;
  int i;

  while (len-- > 0) {
    c ^= *p++;
    for (i = 0; i < 8; i++)
      c = (c & 0x80) ? (uint8_t)((c << 1) ^ 0xd5) : (uint8_t)(c << 1);
  }
  return c;
}

static uint32_t
crc32 ( uint32_t c, const uint8_t *d, size_t n )
{
  int i;

  while (n--) {
    c ^= (uint32_t)*d++ << 24;
    for (i = 0; i < 8; i++)
      c = (c & 0x80000000) ? (c << 1) ^ 0x04c11db7 : c << 1;
  }
  return c;
}

/* a frame of continuous GSE (MATYPE-1 0x72: generic continuous, single
 * stream; UPL 0) around a data field of n bytes */
static size_t
frame ( uint8_t *f, const uint8_t *data, size_t n )
{
  memset(f, 0, 10);
  f[0] = 0x72;
  f[4] = (uint8_t)((n * 8) >> 8);
  f[5] = (uint8_t)(n * 8);
  f[9] = crc8(f, 9);
  memcpy(f + 10, data, n);
  return 10 + n;
}

/* a GSE packet (broadcast label) of a fragment: start, end, its id, the
 * total length of its PDU (a start), its data; the bytes it took */
static size_t
packet ( uint8_t *p, int start, int end, int id, unsigned total, const uint8_t *d, size_t n )
{
  size_t h = 2;
  size_t len;

  if (!start || !end)
    p[h++] = (uint8_t)id;
  if (start && !end) {
    p[h++] = (uint8_t)(total >> 8);
    p[h++] = (uint8_t)total;
  }
  if (start) {
    p[h++] = 0x08;              /* IPv4 */
    p[h++] = 0x00;
  }
  memcpy(p + h, d, n);
  len = h + n;
  p[0] = (uint8_t)((start ? 0x80 : 0) | (end ? 0x40 : 0) | 0x20 | ((len - 2) >> 8));
  p[1] = (uint8_t)(len - 2);
  return len;
}

static int pdus;
static size_t pdu_len;
static int pdu_good;

static void
pdu ( void *opaque, const gse_pdu_t *p )
{
  size_t i;

  (void)opaque;
  pdus++;
  pdu_len = p->len;
  pdu_good = 1;
  for (i = 0; i < p->len; i++)
    if (p->data[i] != (uint8_t)i)
      pdu_good = 0;
}

static int fails;

static void
expect ( const char *what, long long got, long long want, int at_most )
{
  if (at_most ? got <= want : got == want)
    return;
  fprintf(stderr, "gse-bounds: %s: %lld, expected %s%lld\n", what, got, at_most ? "at most " : "", want);
  fails++;
}

int
main ( void )
{
  static uint8_t data[DATA_FIELD], f[10 + DATA_FIELD], body[3000];
  gse_t *g = gse_create();
  uint8_t head[4];
  uint32_t c;
  size_t n;
  size_t i;
  int id;
  int k;

  if (g == NULL)
    return 2;
  memset(body, 0xaa, sizeof(body));
  /* a PDU of 64 KB begun in every fragment ID, then more of each, never an end */
  for (id = 0; id < 256; id++) {
    n = packet(data, 1, 0, id, 0xffff, body, 1000);
    gse_bbframe(g, f, frame(f, data, n), pdu, NULL);
  }
  for (k = 0; k < 30; k++)
    for (id = 0; id < 256; id++) {
      n = packet(data, 0, 0, id, 0, body, sizeof(body));
      gse_bbframe(g, f, frame(f, data, n), pdu, NULL);
    }
  expect("bytes held for PDUs never ended", (long long)gse_buffered(g), 1024 * 1024 + 16384, 1);
  expect("PDUs out of them", pdus, 0, 0);

  /* a PDU in three fragments after that: whole, with its CRC-32 */
  for (i = 0; i < sizeof(body); i++)
    body[i] = (uint8_t)i;
  head[0] = 2900 >> 8;
  head[1] = 2900 & 0xff;
  head[2] = 0x08;
  head[3] = 0x00;
  c = crc32(0xffffffff, head, 4);
  c = crc32(c, body, 2900);
  n = packet(data, 1, 0, 7, 2900, body, 1000);
  gse_bbframe(g, f, frame(f, data, n), pdu, NULL);
  n = packet(data, 0, 0, 7, 0, body + 1000, 1000);
  gse_bbframe(g, f, frame(f, data, n), pdu, NULL);
  {
    uint8_t last[904];

    memcpy(last, body + 2000, 900);
    last[900] = (uint8_t)(c >> 24);
    last[901] = (uint8_t)(c >> 16);
    last[902] = (uint8_t)(c >> 8);
    last[903] = (uint8_t)c;
    n = packet(data, 0, 1, 7, 0, last, sizeof(last));
    gse_bbframe(g, f, frame(f, data, n), pdu, NULL);
  }
  expect("a PDU in fragments after them", pdus, 1, 0);
  expect("... its length", (long long)pdu_len, 2900, 0);
  expect("... its data", pdu_good, 1, 0);
  expect("bytes held then", (long long)gse_buffered(g), 1024 * 1024 + 16384, 1);
  gse_destroy(g);

  if (fails)
    return 1;
  printf("gse-bounds: ok\n");
  return 0;
}
