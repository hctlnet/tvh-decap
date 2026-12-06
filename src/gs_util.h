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

#ifndef DECAP_GS_UTIL_H
#define DECAP_GS_UTIL_H

#include <stddef.h>
#include <stdint.h>

#include "tvh_decap.h"

/* a frame carries GSE, not TS packets: by its own header (bbframe_kind()) */
int decap_frame_is_gse ( const uint8_t *frame, size_t len );

/*
 * What the probes of a GS input count, the same for both kinds: the frames
 * of each stream, those of GSE among them. The first frames of a stream
 * tell what it is: more than half GSE a GSE stream (gse), else one of TS
 * packets (bbf-ts) - one rule for the two, said once, with the frame that
 * makes them enough, so that a stream is one or the other whatever its
 * later frames are (a stream of both kinds of frames is what most of its
 * first ones are: gse leaves out the frames of TS packets, bbf-ts those of
 * GSE).
 */
#define DECAP_GS_PROBE_FRAMES 8         /* the frames of a stream that tell what it is */
#define DECAP_GS_PROBE_STREAMS 257      /* by stream + 1: -1 the single one, 0..255 */

typedef struct decap_gs_count {
  uint64_t frames;
  uint64_t gse;                 /* of them GSE by their header */
  int      kind;                /* what the first frames told: BBFRAME_KIND_GSE or
                                 * BBFRAME_KIND_TS, 0 not enough of them yet */
  int      plp;                 /* a PLP of a T2 signal, no input stream */
} decap_gs_count_t;

/* a unit of a GS input counted with its stream (c: DECAP_GS_PROBE_STREAMS of
 * them): the index of the stream, -1 for one that is no frame */
int decap_gs_count ( decap_gs_count_t *c, const decap_unit_t *u );

/* what the first frames of a stream told: BBFRAME_KIND_GSE or
 * BBFRAME_KIND_TS, 0 when there are not enough yet. It does not change */
int decap_gs_count_kind ( const decap_gs_count_t *c );

/* a find of a stream (its index: stream + 1): "stream=<n>", labelled "ISI
 * <n>" or "PLP <n>"; "" for the single stream. content: what it carries for
 * the most part (decap_found_t), NULL not known */
void decap_gs_tell ( decap_found_cb_t found, void *opaque, int index, const decap_gs_count_t *c,
                     const char *info, const char *content );

#endif /* DECAP_GS_UTIL_H */
