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

#ifndef NIP_UTIL_H
#define NIP_UTIL_H

#include <stddef.h>
#include <string.h>

/* a text into a buffer of len bytes (with the 0), cut to fit: n bytes of
 * src at most */
static inline void
nip_copyn ( char *dst, size_t len, const char *src, size_t n )
{
  if (len == 0)
    return;
  if (n >= len)
    n = len - 1;
  memcpy(dst, src, n);
  dst[n] = '\0';
}

static inline void
nip_copy ( char *dst, size_t len, const char *src )
{
  nip_copyn(dst, len, src, strlen(src));
}

/* ... and one behind what is there */
static inline void
nip_cat ( char *dst, size_t len, const char *src )
{
  const size_t have = strlen(dst);

  if (have < len)
    nip_copy(dst + have, len - have, src);
}

#endif /* NIP_UTIL_H */
