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

#ifndef NIP_MP4_H
#define NIP_MP4_H

#include <stddef.h>
#include <stdint.h>

/*
 * Fragmented MP4 (ISO/IEC 14496-12, CMAF) as HLS and DASH send it: the
 * track of an initialisation segment, and the samples of the fragments of a
 * media segment - as much as it takes to put H.264, HEVC and AAC into a
 * transport stream. One track a file, which is how the segments of a
 * rendition are made. Nothing here trusts a length it read.
 */

enum { MP4_H264 = 1, MP4_HEVC, MP4_AAC };

typedef struct mp4_track {
  int      codec;         /* MP4_..., 0: none that is known */
  uint32_t id;
  uint32_t timescale;
  /* video */
  int      nal_len;       /* bytes of the length before each NAL unit */
  uint8_t *ps;            /* its parameter sets, each behind a start code */
  size_t   ps_len;
  int      width;
  int      height;
  /* audio (AAC): the object type, the index of the sampling frequency and
   * the channel configuration of its AudioSpecificConfig */
  int      aot;
  int      sfi;
  int      channels;
  /* what a fragment takes when it does not say (trex) */
  uint32_t def_duration;
  uint32_t def_size;
  uint32_t def_flags;
} mp4_track_t;

/* the track of an initialisation segment; 1 when it has one that is known */
int mp4_init ( const uint8_t *d, size_t n, mp4_track_t *t );
void mp4_track_clear ( mp4_track_t *t );

typedef struct mp4_sample {
  uint64_t       dts;     /* in the timescale of the track */
  int64_t        cto;     /* the presentation time is dts + cto */
  const uint8_t *data;    /* in the segment */
  uint32_t       size;
  int            sync;    /* a point to start decoding at */
} mp4_sample_t;

typedef void (*mp4_sample_cb_t) (void *opaque, const mp4_sample_t *s);

/* the samples of all fragments of a media segment, in their order; returns
 * how many */
int mp4_fragments ( const uint8_t *d, size_t n, const mp4_track_t *t, mp4_sample_cb_t cb, void *opaque );

#endif /* NIP_MP4_H */
