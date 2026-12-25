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
 * tracks of an initialisation segment, and the samples of the fragments of a
 * media segment - as much as it takes to put H.264, HEVC and AAC into a
 * transport stream. A file has the video of a presentation, its audio, or
 * both (CMAF has one track per file, HLS may have two). Nothing here
 * trusts a length it read, and the samples of a segment never take more
 * bytes than the segment has.
 */

enum { MP4_H264 = 1, MP4_HEVC, MP4_AAC };

/* which tracks a file has */
#define MP4_VIDEO         0x1   /* a video track that is known: t[0] of mp4_init() */
#define MP4_AUDIO         0x2   /* an audio track that is known: t[1] */
#define MP4_VIDEO_UNKNOWN 0x4   /* a video track, but none that is known */
#define MP4_AUDIO_UNKNOWN 0x8   /* an audio track, but none that is known */

typedef struct mp4_track {
  int      codec;         /* MP4_..., 0: none that is known */
  uint32_t id;
  int      alone;         /* the only track of its file: all fragments are of it, whatever their track ID */
  uint32_t entry;         /* which of its sample entries was read (from 1); 0: it has only one */
  uint32_t timescale;
  int64_t  shift;         /* by the edit list: subtracted from each of its times (in the timescale) */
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
  uint32_t def_entry;
  uint32_t def_duration;
  uint32_t def_size;
  uint32_t def_flags;
} mp4_track_t;

/* the tracks of an initialisation segment: the first video track that is
 * known (t[0]) and the first such audio track (t[1]). Returns what the file
 * has (MP4_VIDEO, ...). What t held before is not freed. */
int mp4_init ( const uint8_t *d, size_t n, mp4_track_t t[2] );
void mp4_track_clear ( mp4_track_t *t );

typedef struct mp4_sample {
  uint64_t       dts;     /* in the timescale of the track */
  int64_t        cto;     /* the presentation time is dts + cto */
  const uint8_t *data;    /* in the segment */
  uint32_t       size;
  int            sync;    /* a point to start decoding at */
} mp4_sample_t;

/* takes a sample; returns 0 to go on, anything else to end the segment */
typedef int (*mp4_sample_cb_t) (void *opaque, const mp4_sample_t *s);

/* the samples of a track in all fragments of a media segment, in their
 * order; returns how many. Samples do not overlap: a segment that claims
 * more bytes of them than it has is broken, and is read no further */
int mp4_fragments ( const uint8_t *d, size_t n, const mp4_track_t *t, mp4_sample_cb_t cb, void *opaque );

/* *at: when the first sample of a track in a media segment is decoded (in its
 * timescale, corrected by the edit list); 0 when the segment has none */
int mp4_start ( const uint8_t *d, size_t n, const mp4_track_t *t, int64_t *at );

#endif /* NIP_MP4_H */
