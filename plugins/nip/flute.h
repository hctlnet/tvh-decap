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

#ifndef NIP_FLUTE_H
#define NIP_FLUTE_H

#include <stddef.h>
#include <stdint.h>

/*
 * FLUTE (RFC 6726) as DVB-MABR and DVB-NIP send files over multicast: the
 * UDP payloads of any number of sessions in, whole files out. A session is
 * a group, a port and the TSI of its packets. Its file delivery table (the
 * object with TOI 0, sent in instances) lists the files; the caller says for
 * each one whether it wants it, and gets those it wanted when all their
 * symbols came. An instance is sent many times and read once: it is known
 * again by its number and its content - a sender that starts anew may give
 * a number it used before to another table. FEC without a code only (Compact No-Code, encoding id 0),
 * which is what the profile asks for. Everything is bounded: sessions,
 * files of a session, the bytes held at once.
 *
 * A file can also be taken in pieces: its symbols are handed on as they
 * come, each with its place in the file, and nothing of it is held here.
 * That is for a large file of a slow carousel, which the caller keeps
 * beyond the life of a receiver (a round of such a carousel takes longer
 * than a receiver may live).
 */

typedef struct flute flute_t;

/* a file as a file delivery table lists it; the texts are valid during the
 * call only */
typedef struct flute_file {
  uint32_t    group;      /* IPv4, host byte order */
  uint16_t    port;
  uint32_t    tsi;
  uint32_t    toi;
  const char *location;   /* Content-Location */
  const char *type;       /* Content-Type, "" none */
  const char *md5;        /* Content-MD5 as the table has it, "" none */
  uint64_t    length;     /* Transfer-Length: the bytes sent; in want() 0 when the table
                           * does not say it (the packets of the file do) */
  uint64_t    max;        /* want() may set it for such a file: the bytes it may have at
                           * most - one whose packets say more is given up before it
                           * takes room (0: as many as any file) */
  uint32_t    symbol;     /* the bytes of a symbol: of a piece, but for the last */
  uint32_t    symbols;    /* how many it has, and how many of them came (a file collected here) */
  uint32_t    came;
  int         packed;     /* the bytes sent are the file with a gzip content encoding */
  void       *tag;        /* what want() set for it: the caller's own */
} flute_file_t;

/* what want() says of a file */
enum {
  FLUTE_NO = 0,           /* not taken */
  FLUTE_WHOLE,            /* collected here and given with file() */
  FLUTE_PIECES,           /* its symbols given with piece() as they come */
};

/* The calls back may call flute_forget() and flute_ask_again(); the file a
 * call of file() or piece() is about is out of the files being collected
 * while it runs (it is not given up under it) */
typedef struct flute_ops {
  /* a file of a table, each time a new instance lists it: FLUTE_... (f->tag
   * may be set and comes back with file() and piece(); f->max may be set) */
  int  (*want) (void *opaque, flute_file_t *f);
  /* a file that was wanted is whole: its bytes as it was made (a gzip
   * content encoding is undone) */
  void (*file) (void *opaque, const flute_file_t *f, const uint8_t *data, size_t len);
  /* a symbol of a file taken in pieces: len of the bytes sent, at offset
   * (a multiple of f->symbol). A carousel sends a symbol again and again,
   * and so it comes here. 1: the caller has all of the file it needs - no
   * more of it comes */
  int  (*piece) (void *opaque, const flute_file_t *f, uint64_t offset, const uint8_t *data, size_t len);
} flute_ops_t;

/* max_bytes: what the files being collected may take together (more:
 * the oldest of them is given up) */
flute_t *flute_create ( const flute_ops_t *ops, void *opaque, size_t max_bytes );
void flute_destroy ( flute_t *fl );

/* the UDP payload of a datagram for a group and port; 1 if it was a packet
 * of the protocol */
int flute_packet ( flute_t *fl, uint32_t group, uint16_t port, const uint8_t *d, size_t n );

/* the instances of the tables that were read are read again when they come
 * next (they are sent over and over): for a caller that wants other files
 * now than when it was asked */
void flute_ask_again ( flute_t *fl );

/* the files being collected of which which() says so (1) are given up:
 * for a caller that knows they will not come whole any more (a live segment
 * that later ones overtook). Not counted as incomplete: the caller knows
 * what it lost */
void flute_forget ( flute_t *fl, int (*which) (void *opaque, const flute_file_t *f), void *opaque );

/* a gzip content encoding undone into a new buffer (*out, to be freed): for
 * the caller that put the pieces of a packed file together. 0: it is none,
 * or grows beyond what a file may be */
int flute_unpack ( const uint8_t *in, size_t n, uint8_t **out, size_t *outlen );

/* whether a UDP payload looks like a packet of the protocol (version, a
 * header that fits, a code of its own) */
int flute_is_packet ( const uint8_t *d, size_t n );

typedef struct flute_stats {
  uint64_t packets;       /* taken */
  uint64_t files;         /* given whole */
  uint64_t incomplete;    /* given up: symbols missing, or no room */
  uint64_t broken;        /* packets that did not fit: a header, an offset beyond the file */
  uint64_t renumbered;    /* tables that came under the number of another one read before (a sender that started anew) */
} flute_stats_t;

void flute_get_stats ( const flute_t *fl, flute_stats_t *st );

#endif /* NIP_FLUTE_H */
