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

#ifndef NIP_STORE_H
#define NIP_STORE_H

#include <stddef.h>
#include <stdint.h>

/*
 * The large files of a slow carousel, kept for all receivers of the plugin
 * in the process. The content guide of a DVB-NIP stream is one file of some
 * megabytes that comes once in a round of its carousel, and a round takes
 * longer than a service may be open: what one receiver got of it the next
 * one goes on with, and a file that is whole is there for every service of
 * the stream at once.
 *
 * A file is told by its address, the MD5 its file table gives (when it gives
 * one) and its length. A few files at most, each bounded; the one used
 * longest ago makes room.
 */

#define NIP_STORE_FILE  (16u << 20)     /* a file at most */

/* a piece of a file: n bytes at off; symbol the bytes of every piece but
 * the last. 1: the file is whole (with it, or was), 0: not yet, -1: it does
 * not fit, or there is no room */
int nip_store_piece ( const char *url, const char *md5, uint64_t length, uint32_t symbol,
                      uint64_t off, const uint8_t *d, size_t n );

/* the file, when it is whole, to a reader: cb is called with a copy of its
 * bytes (valid during the call only), without the lock of the files, and 1
 * returned; 0: not whole, or no memory for the copy */
int nip_store_read ( const char *url, const char *md5, uint64_t length,
                     void (*cb) (void *opaque, const uint8_t *d, size_t n), void *opaque );

/* how much of a file is there, in a thousandth; -1: nothing */
int nip_store_have ( const char *url, const char *md5, uint64_t length );

#endif /* NIP_STORE_H */
