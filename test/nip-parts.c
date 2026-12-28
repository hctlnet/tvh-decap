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
 * Tests parts of the nip plugin directly, with input for which a whole test
 * stream would take too long: the MP4 reader with fragments whose runs all
 * point at the same bytes, the file store with more files than it has room
 * for, and playlists with more variants than are kept.
 */

#include "hls.h"
#include "mp4.h"
#include "nipstore.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failed;

/* fmt: the two numbers that show what was wrong, NULL when there is nothing to tell */
static void
ok ( const char *what, int good, const char *fmt, unsigned long long a, unsigned long long b )
{
  printf("%s  nip: %s", good ? "ok  " : "FAIL", what);
  if (!good && fmt) {
    printf(": ");
    printf(fmt, a, b);
  }
  printf("\n");
  failed |= !good;
}

/* --- the MP4 reader ---------------------------------------------------- */

static uint8_t *
box32 ( uint8_t *p, uint32_t v )
{
  p[0] = (uint8_t)(v >> 24);
  p[1] = (uint8_t)(v >> 16);
  p[2] = (uint8_t)(v >> 8);
  p[3] = (uint8_t)v;
  return p + 4;
}

static uint8_t *
box ( uint8_t *p, const char *kind, uint32_t len )
{
  p = box32(p, len);
  memcpy(p, kind, 4);
  return p + 4;
}

/* a fragment with this many runs, all of which point at the data that follows.
 * Each has as many samples of size bytes as the data holds. Returns its
 * length */
static size_t
fragment ( uint8_t *b, uint32_t runs, uint32_t data, uint32_t size )
{
  const uint32_t traf = 8 + 20 + runs * 20;
  uint8_t *p = b;
  uint32_t i;

  p = box(p, "moof", 8 + traf);
  p = box(p, "traf", traf);
  p = box(p, "tfhd", 20);               /* (the size of a sample, for all) */
  p = box32(box32(box32(p, 0x000010), 1), size);
  for (i = 0; i < runs; i++) {
    p = box(p, "trun", 20);
    p = box32(box32(box32(p, 0x000001), data / size), 8 + traf + 8);
  }
  p = box(p, "mdat", 8 + data);
  memset(p, 0x41, data);
  return (size_t)(p - b) + data;
}

typedef struct sum {
  unsigned long long samples;
  unsigned long long bytes;
} sum_t;

static int
sum_cb ( void *opaque, const mp4_sample_t *s )
{
  sum_t *sum = opaque;

  sum->samples++;
  sum->bytes += s->size;
  return 0;
}

static void
test_mp4 ( void )
{
  mp4_track_t t = { .codec = MP4_AAC, .timescale = 48000, .alone = 1 };
  uint8_t *b = malloc(2 << 20);
  sum_t sum = { 0, 0 };
  size_t n;

  if (!b)
    exit(1);
  n = fragment(b, 1, 47 * 100, 100);
  mp4_fragments(b, n, &t, sum_cb, &sum);
  ok("the samples of a run are as many as it says", sum.samples == 47 && sum.bytes == 4700, "%llu samples, %llu bytes", sum.samples, sum.bytes);

  sum.samples = sum.bytes = 0;
  n = fragment(b, 20000, 512 << 10, 512 << 10);
  mp4_fragments(b, n, &t, sum_cb, &sum);
  ok("runs that all point at the same bytes do not make more of them than the segment has", sum.bytes <= n, "%llu bytes out of %llu",
     sum.bytes, n);

  sum.samples = sum.bytes = 0;
  n = fragment(b, 13000, 256 << 10, 1);
  mp4_fragments(b, n, &t, sum_cb, &sum);
  ok("... nor do as many runs of samples of a byte each", sum.bytes <= n, "%llu bytes out of %llu", sum.bytes, n);
  free(b);
}

/* --- the store of the large files --------------------------------------- */

#define PIECE 1400

/* a byte of the edition e of the file f */
static uint8_t
byte_of ( int f, int e, uint64_t off )
{
  return (uint8_t)(f * 31 + e * 7 + (off >> 8) * 13 + off);
}

static int
piece ( const char *url, uint64_t length, uint32_t size, uint64_t i, int f, int e )
{
  static uint8_t b[PIECE];
  const uint64_t off = i * size;
  const size_t n = off + size > length ? (size_t)(length - off) : size;
  size_t k;

  for (k = 0; k < n; k++)
    b[k] = byte_of(f, e, off + k);
  return nip_store_piece(url, "", length, size, off, b, n);
}

typedef struct want {
  int f, e, wrong;
} want_t;

static void
want_cb ( void *opaque, const uint8_t *d, size_t n )
{
  want_t *w = opaque;
  size_t k;

  for (k = 0; k < n; k++)
    w->wrong += d[k] != byte_of(w->f, w->e, k);
}

/* the file is whole, and is this edition */
static int
is_whole ( const char *url, uint64_t length, int f, int e )
{
  want_t w = { f, e, 0 };

  return nip_store_read(url, "", length, want_cb, &w) && !w.wrong;
}

static void
test_store ( void )
{
  const uint64_t small = 50000, large = 5000000;
  char url[64];
  int f, round, whole = 0, was[20] = { 0 };
  uint64_t i;

  /* (a piece of each file in turn, like a carousel that sends all of them at the same time) */
  for (i = 0; i * PIECE < small; i++)
    for (f = 0; f < 200; f++) {
      snprintf(url, sizeof(url), "http://a/%d", f);
      piece(url, small, PIECE, i, f, 0);
    }
  for (f = 0; f < 200; f++) {
    snprintf(url, sizeof(url), "http://a/%d", f);
    whole += is_whole(url, small, f, 0);
  }
  ok("200 documents that are collected at the same time all come whole", whole == 200, "%llu of %llu", (unsigned long long)whole, 200);

  /* (100 MB of files: there is room for 64) */
  for (round = 0, whole = 0; round < 8 && whole < 20; round++)
    for (i = 0; i * PIECE < large; i++)
      for (f = 0; f < 20; f++) {
        snprintf(url, sizeof(url), "http://b/%d", f);
        if (!was[f] && piece(url, large, PIECE, i, f, 0) == 1)
          was[f] = ++whole;
      }
  ok("of more documents than there is room for, those that wait get the room of those that are read", whole == 20, "%llu of %llu",
     (unsigned long long)whole, 20);

  for (i = 0; i < 20; i++)
    piece("http://c/1", small, PIECE, i, 1, 0);
  for (i = 0; i * PIECE < small; i++)
    piece("http://c/1", small, PIECE, i, 1, 1);
  ok("a document that is exchanged while it is collected is not put together from both", is_whole("http://c/1", small, 1, 1), NULL, 0, 0);

  for (i = 0; i < 20; i++)
    piece("http://c/2", small, PIECE, i, 2, 0);
  for (round = 0; round < 2; round++)
    for (i = 0; i * 700 < small; i++)
      piece("http://c/2", small, 700, i, 2, 0);
  ok("a document that is cut in another way from now on is collected anew", is_whole("http://c/2", small, 2, 0), NULL, 0, 0);

  nip_store_drop("http://c/2", "", small);
  ok("a document that was dropped is not there any more", nip_store_have("http://c/2", "", small) == -1, NULL, 0, 0);
  ok("a document larger than the store takes is refused", piece("http://c/3", NIP_STORE_FILE + 1ull, PIECE, 0, 3, 0) == -1, NULL, 0, 0);
}

/* --- the playlists ------------------------------------------------------ */

static void
test_master ( void )
{
  static hls_master_t m;
  static char txt[16384];
  size_t n;
  uint32_t low = UINT32_MAX;
  int i, best = 0;

  /* (thirty variants, the rates going up: there is room for sixteen) */
  n = (size_t)snprintf(txt, sizeof(txt), "#EXTM3U\n");
  for (i = 1; i <= 30; i++)
    n += (size_t)snprintf(txt + n, sizeof(txt) - n, "#EXT-X-STREAM-INF:BANDWIDTH=%d00000,RESOLUTION=640x360\nv%d.m3u8\n", i, i);
  hls_master(txt, n, "http://a/index.m3u8", &m);
  for (i = 0; i < m.nvariants; i++) {
    if (m.variant[i].bandwidth < low)
      low = m.variant[i].bandwidth;
    best |= m.variant[i].bandwidth == 3000000;
  }
  ok("of more variants than there is room for, those of the highest rates are kept", m.nvariants == HLS_VARIANTS && best && low == 1500000,
     "%llu variants, the lowest rate is %llu", (unsigned long long)m.nvariants, low);
}

int
main ( void )
{
  test_mp4();
  test_store();
  test_master();
  return failed;
}
