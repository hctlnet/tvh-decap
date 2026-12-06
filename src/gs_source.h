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

#ifndef DECAP_GS_SOURCE_H
#define DECAP_GS_SOURCE_H

#include "tvh_decap_host.h"
#include "bbframe.h"

/*
 * The GS source of tvh_decap_host.h, inside: the frames out of the packets
 * of the driver, each with its stream, and with DECAP_UNIT_GAP on the first
 * frame of a stream after one that was lost.
 *
 * The stream of a frame is the second byte of its MATYPE, unless the first
 * says the transponder has a single stream - and unless that byte counts
 * the frames: some generic continuous ACM carriers signal multistream, but
 * their MATYPE-2 goes up with every frame (by one, with a gap now and then;
 * or by six where the demodulator decodes only the frames of the most
 * robust MODCOD). Such a carrier has no input streams. It is told by the
 * first 256 steps from frame to frame: nearly all forward and many values,
 * where a real multistream repeats its few streams - and a counter does not
 * step back (255 to 0 is a step forward), where a multistream that sends
 * its streams in turn, each once, steps back once a turn: with 64 to 128
 * streams twice in 256 steps at least. Until then its frames go out with
 * that byte as their stream - four of a value at most, too few for a probe
 * to take one for a stream.
 */

/* (the limits: DECAP_GS_ORDER_* in tvh_decap_host.h) */

typedef enum {
  DECAP_GS_ORDER_UNKNOWN = 0,   /* not enough frames with a stream number yet */
  DECAP_GS_ORDER_STREAMS,       /* input streams */
  DECAP_GS_ORDER_COUNTER,       /* the number counts the frames: one stream */
} decap_gs_order_t;

struct decap_gs_source {
  decap_out_cb_t   out;
  void            *opaque;
  bbframe_split_t  bs;          /* the frames out of the packets */
  int              cur;         /* the stream of the frame begun before the packet at hand */
  uint64_t         lost;        /* frames lost so far */
  uint64_t         orphans;     /* ... and those of a stream not known */
  uint8_t          gap[256];    /* a frame of the stream was lost: its next one says so */
  int              gap_any;     /* the same for the input as a single stream: any
                                 * frame lost, also one of a stream not known */
  decap_gs_order_t order;
  int              last;        /* the number of the frame before, -1 none */
  uint32_t         pairs;
  uint32_t         forward;
  uint32_t         back;
  uint8_t          seen[32];    /* the numbers so far (bits) */
};

#endif /* DECAP_GS_SOURCE_H */
