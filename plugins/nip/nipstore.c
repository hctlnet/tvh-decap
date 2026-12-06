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

#define NIP_STORE_FILES 4

typedef struct nip_stored {
  char     *url;
  char     *md5;
  uint64_t  length;
  uint32_t  symbol;
  uint32_t  nsym;
  uint32_t  have;
  uint8_t  *data;
  uint8_t  *got;          /* a bit a symbol */
  uint64_t  stamp;        /* when it was used last */
} nip_stored_t;

static pthread_mutex_t nip_store_lock = PTHREAD_MUTEX_INITIALIZER;
static nip_stored_t    nip_store[NIP_STORE_FILES];
static uint64_t        nip_store_clock;

static void
nip_stored_clear ( nip_stored_t *e )
{
  free(e->url);
  free(e->md5);
  free(e->data);
  free(e->got);
  memset(e, 0, sizeof(*e));
}

/* (with the lock held) */
static nip_stored_t *
nip_store_find ( const char *url, const char *md5, uint64_t length )
{
  nip_stored_t *e;
  int i;

  for (i = 0; i < NIP_STORE_FILES; i++) {
    e = &nip_store[i];
    if (e->url != NULL && e->length == length && !strcmp(e->url, url) && !strcmp(e->md5, md5)) {
      e->stamp = ++nip_store_clock;
      return e;
    }
  }
  return NULL;
}

static nip_stored_t *
nip_store_new ( const char *url, const char *md5, uint64_t length, uint32_t symbol )
{
  nip_stored_t *e = &nip_store[0];
  int i;

  for (i = 0; i < NIP_STORE_FILES; i++) {
    if (nip_store[i].url == NULL) {
      e = &nip_store[i];
      break;
    }
    if (nip_store[i].stamp < e->stamp)
      e = &nip_store[i];
  }
  nip_stored_clear(e);
  e->length = length;
  e->symbol = symbol;
  e->nsym = (uint32_t)((length + symbol - 1) / symbol);
  e->url = strdup(url);
  e->md5 = strdup(md5);
  e->data = malloc(length);
  e->got = calloc((e->nsym + 7) / 8, 1);
  if (e->url == NULL || e->md5 == NULL || e->data == NULL || e->got == NULL) {
    nip_stored_clear(e);
    return NULL;
  }
  e->stamp = ++nip_store_clock;
  return e;
}

int
nip_store_piece ( const char *url, const char *md5, uint64_t length, uint32_t symbol,
                  uint64_t off, const uint8_t *d, size_t n )
{
  nip_stored_t *e;
  uint64_t idx;
  int r = -1;

  if (length == 0 || length > NIP_STORE_FILE || symbol == 0)
    return -1;
  pthread_mutex_lock(&nip_store_lock);
  if ((e = nip_store_find(url, md5, length)) == NULL)
    e = nip_store_new(url, md5, length, symbol);
  /* a piece is one symbol at its place: whole, but for the last */
  if (e != NULL && e->symbol == symbol && off % symbol == 0 && off < length && n <= symbol &&
      off + n <= length && (n == symbol || off + n == length)) {
    idx = off / symbol;
    if (!(e->got[idx / 8] & (1 << (idx % 8)))) {
      memcpy(e->data + off, d, n);
      e->got[idx / 8] |= (uint8_t)(1 << (idx % 8));
      e->have++;
    }
    r = e->have == e->nsym;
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

/* the plugin goes (the process ends, or the host lets go of it) */
static void __attribute__((destructor))
nip_store_done ( void )
{
  int i;

  for (i = 0; i < NIP_STORE_FILES; i++)
    nip_stored_clear(&nip_store[i]);
}
