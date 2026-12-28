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

#include "nipstore.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define NIP_STORE_DAY   86400           /* seconds after which a file that nobody asked for is dropped */
#define NIP_STORE_ODD   64              /* this many pieces of another size in a row: the sender now
                                         * cuts the file in another way */

typedef struct nip_stored {
  char     *url;
  char     *md5;
  uint64_t  length;
  uint32_t  symbol;
  uint32_t  nsym;
  uint32_t  have;
  uint32_t  odd;          /* pieces in a row that were of another size */
  uint8_t  *data;
  uint8_t  *got;          /* a bit a symbol */
  uint64_t  stamp;        /* when it was used last, by the clock of the store ... */
  time_t    used;         /* ... and in seconds */
} nip_stored_t;

static pthread_mutex_t nip_store_lock = PTHREAD_MUTEX_INITIALIZER;
static nip_stored_t    nip_store[NIP_STORE_FILES];
static uint64_t        nip_store_clock;         /* counts the requests to the store */

static time_t
nip_store_seconds ( void )
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec;
}

static void
nip_stored_clear ( nip_stored_t *e )
{
  free(e->url);
  free(e->md5);
  free(e->data);
  free(e->got);
  memset(e, 0, sizeof(*e));
}

/* starts collecting a file (again), in symbols of so many bytes; 0: no
 * memory, and the file is dropped */
static int
nip_stored_begin ( nip_stored_t *e, uint32_t symbol )
{
  free(e->got);
  e->symbol = symbol;
  e->nsym = (uint32_t)((e->length + symbol - 1) / symbol);
  e->have = 0;
  e->odd = 0;
  if ((e->got = calloc((e->nsym + 7) / 8, 1)) != NULL)
    return 1;
  nip_stored_clear(e);
  return 0;
}

/* (called with the lock held, like the next three functions) */
static nip_stored_t *
nip_store_find ( const char *url, const char *md5, uint64_t length )
{
  nip_stored_t *e;
  int i;

  nip_store_clock++;
  for (i = 0; i < NIP_STORE_FILES; i++) {
    e = &nip_store[i];
    if (e->url != NULL && e->length == length && !strcmp(e->url, url) && !strcmp(e->md5, md5)) {
      e->stamp = nip_store_clock;
      e->used = nip_store_seconds();
      return e;
    }
  }
  return NULL;
}

static int
nip_stored_idle ( const nip_stored_t *e )
{
  return e->stamp + NIP_STORE_IDLE <= nip_store_clock;
}

/* a place for a file of so many bytes. Files that nobody asked for in a day
 * are dropped in any case, and so is another edition of this file that is no
 * longer used. Then the idle ones make room, the one used longest ago first,
 * if that is enough. NULL: the file has to wait */
static nip_stored_t *
nip_store_room ( const char *url, uint64_t length )
{
  const time_t now = nip_store_seconds();
  nip_stored_t *place = NULL;
  nip_stored_t *old;
  nip_stored_t *e;
  uint64_t bytes = 0;
  uint64_t idle = 0;
  int i;

  for (i = 0; i < NIP_STORE_FILES; i++) {
    e = &nip_store[i];
    if (e->url != NULL && (e->used + NIP_STORE_DAY < now || (nip_stored_idle(e) && !strcmp(e->url, url))))
      nip_stored_clear(e);
    if (e->url == NULL) {
      place = e;
      continue;
    }
    bytes += e->length;
    if (nip_stored_idle(e))
      idle += e->length;
  }
  if (bytes - idle + length > NIP_STORE_BYTES)
    return NULL;
  while (place == NULL || bytes + length > NIP_STORE_BYTES) {
    old = NULL;
    for (i = 0; i < NIP_STORE_FILES; i++) {
      e = &nip_store[i];
      if (e->url != NULL && nip_stored_idle(e) && (old == NULL || e->stamp < old->stamp))
        old = e;
    }
    if (old == NULL)
      return NULL;
    bytes -= old->length;
    nip_stored_clear(old);
    place = old;
  }
  return place;
}

static nip_stored_t *
nip_store_new ( const char *url, const char *md5, uint64_t length, uint32_t symbol )
{
  nip_stored_t *e = nip_store_room(url, length);

  if (e == NULL)
    return NULL;
  e->length = length;
  e->stamp = nip_store_clock;
  e->used = nip_store_seconds();
  e->url = strdup(url);
  e->md5 = strdup(md5);
  e->data = malloc(length);
  if (e->url == NULL || e->md5 == NULL || e->data == NULL) {
    nip_stored_clear(e);
    return NULL;
  }
  return nip_stored_begin(e, symbol) ? e : NULL;
}

int
nip_store_piece ( const char *url, const char *md5, uint64_t length, uint32_t symbol,
                  uint64_t off, const uint8_t *d, size_t n )
{
  nip_stored_t *e;
  uint64_t idx;
  uint8_t bit;
  int r = -1;

  if (length == 0 || length > NIP_STORE_FILE || symbol == 0)
    return -1;
  pthread_mutex_lock(&nip_store_lock);
  if ((e = nip_store_find(url, md5, length)) == NULL)
    e = nip_store_new(url, md5, length, symbol);
  if (e != NULL && e->have == e->nsym) {
    r = 1;
  } else if (e != NULL && off % symbol == 0 && off < length && n <= symbol &&
             off + n <= length && (n == symbol || off + n == length)) {
    /* a piece is one symbol at its place, and only the last one may be
     * shorter. (Two senders may cut one file in two ways, so a single piece
     * of another size does not start it again) */
    if (e->symbol == symbol)
      e->odd = 0;
    else if (++e->odd >= NIP_STORE_ODD && !nip_stored_begin(e, symbol))
      e = NULL;
    if (e != NULL && e->symbol == symbol) {
      idx = off / symbol;
      bit = (uint8_t)(1 << (idx % 8));
      if ((e->got[idx / 8] & bit) && memcmp(e->data + off, d, n)) {
        /* another file has the name now */
        memset(e->got, 0, (e->nsym + 7) / 8);
        e->have = 0;
      }
      if (!(e->got[idx / 8] & bit)) {
        memcpy(e->data + off, d, n);
        e->got[idx / 8] |= bit;
        e->have++;
      }
    }
    r = e != NULL && e->have == e->nsym;
  }
  pthread_mutex_unlock(&nip_store_lock);
  return r;
}

int
nip_store_read ( const char *url, const char *md5, uint64_t length,
                 void (*cb) (void *opaque, const uint8_t *d, size_t n), void *opaque )
{
  nip_stored_t *e;
  uint8_t *copy = NULL;

  /* (a copy is read, without the lock: reading it - unpacking, parsing -
   * takes long, and the other receivers of the process wait for the lock) */
  pthread_mutex_lock(&nip_store_lock);
  e = nip_store_find(url, md5, length);
  if (e != NULL && e->have == e->nsym && (copy = malloc(e->length)) != NULL)
    memcpy(copy, e->data, e->length);
  pthread_mutex_unlock(&nip_store_lock);
  if (copy == NULL)
    return 0;
  cb(opaque, copy, length);
  free(copy);
  return 1;
}

int
nip_store_have ( const char *url, const char *md5, uint64_t length )
{
  nip_stored_t *e;
  int r = -1;

  pthread_mutex_lock(&nip_store_lock);
  e = nip_store_find(url, md5, length);
  if (e != NULL)
    r = (int)((uint64_t)e->have * 1000 / e->nsym);
  pthread_mutex_unlock(&nip_store_lock);
  return r;
}

void
nip_store_drop ( const char *url, const char *md5, uint64_t length )
{
  nip_stored_t *e;

  pthread_mutex_lock(&nip_store_lock);
  if ((e = nip_store_find(url, md5, length)) != NULL)
    nip_stored_clear(e);
  pthread_mutex_unlock(&nip_store_lock);
}

/* the plugin goes (the process ends, or the host lets go of it) */
static void __attribute__((destructor))
nip_store_done ( void )
{
  int i;

  for (i = 0; i < NIP_STORE_FILES; i++)
    nip_stored_clear(&nip_store[i]);
}
