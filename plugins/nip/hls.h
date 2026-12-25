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

#ifndef NIP_HLS_H
#define NIP_HLS_H

#include <stddef.h>
#include <stdint.h>

/*
 * HLS playlists (RFC 8216) as far as a receiver of DVB-NIP needs them: the
 * variants and audio renditions of a multivariant playlist, the segments of
 * a media playlist. All addresses come out absolute.
 */

#define HLS_URL       512
#define HLS_VARIANTS  16              /* if there are more, those with the highest rates are kept */
#define HLS_AUDIOS    24
#define HLS_SEGMENTS  64
#define HLS_NUMBER    INT64_C(0x3fffffffffffffff)     /* the bits of a segment number that are used:
                                       * numbers can then be added and compared as signed ones */

typedef struct hls_variant {
  char     url[HLS_URL];
  uint32_t bandwidth;
  int      width;
  int      height;
  char     audio[64];     /* the group of its audio renditions, "" none */
  char     codecs[128];   /* "" not said */
} hls_variant_t;

typedef struct hls_audio {
  char url[HLS_URL];      /* "" : in the segments of the variant */
  char group[64];
  char lang[16];
  char codecs[64];        /* from DASH; HLS does not give them: "" */
  int  dflt;
} hls_audio_t;

typedef struct hls_master {
  int           nvariants;
  hls_variant_t variant[HLS_VARIANTS];
  int           naudios;
  hls_audio_t   audio[HLS_AUDIOS];
} hls_master_t;

typedef struct hls_segment {
  char     url[HLS_URL];
  int64_t  seq;           /* its number, never below 0 (by_time: when it starts, microseconds) */
  uint32_t ms;            /* its duration */
  int      encrypted;     /* an EXT-X-KEY with a method applies to it */
} hls_segment_t;

typedef struct hls_media {
  char          map[HLS_URL];   /* the initialisation segment (EXT-X-MAP), "" none */
  int           by_time;        /* of DASH with $Time$: the segments have no numbers */
  int           nsegments;      /* the last HLS_SEGMENTS of the list */
  hls_segment_t segment[HLS_SEGMENTS];
} hls_media_t;

/* what a playlist is: 1 a multivariant one, 2 a media one, 0 neither */
int hls_kind ( const char *txt, size_t n );

/* url: where the playlist itself is, for the addresses in it that are
 * relative */
void hls_master ( const char *txt, size_t n, const char *url, hls_master_t *m );
void hls_media ( const char *txt, size_t n, const char *url, hls_media_t *m );

/* ref as an absolute address, read at base (RFC 3986, as far as playlists
 * use it: a full address, one from the root, one beside the base) */
void hls_resolve ( const char *base, const char *ref, char *out, size_t len );

#endif /* NIP_HLS_H */
