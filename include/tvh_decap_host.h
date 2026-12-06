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

#ifndef TVH_DECAP_HOST_H
#define TVH_DECAP_HOST_H

#include "tvh_decap.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * For a host of stages (tvheadend, decap-run): the stages there are - those
 * built into this library, and those of plugins, shared libraries that
 * export tvh_decap_stages(). Not thread safe: stages are registered at the
 * start, before any is used.
 */

/* all stages, NULL-terminated; one by its name */
const decap_stage_t *const *decap_stages ( void );
const decap_stage_t *decap_stage_find ( const char *name );

/* where a stage is from: NULL built in, else the path of its plugin */
const char *decap_stage_origin ( const decap_stage_t *s );

/* an address of the stage without the fields that are options of it
 * (decap_stage_t.options): what tells one stream of the stage from another.
 * Into buf (len bytes with the 0); the length it has, len and more when it
 * did not fit (as snprintf). Two addresses are one stream when these are
 * equal. A stage without options (st may be NULL): the address as it is */
size_t decap_addr_identity ( const decap_stage_t *st, const char *address, char *buf, size_t len );

/* a plugin: its stages are added. A stage is refused when it was built for
 * another ABI, lacks a function every stage has, has a name that is none
 * (empty, other than lower case letters, digits and "-" - no blank, no "/" -,
 * or of 32 characters and more), or the name of one that is there (a plugin
 * replaces nothing). Returns the stages added, -1 when the library does not
 * load or is no plugin; err says why - each stage refused, and a plugin
 * without stages */
int decap_plugin_load ( const char *path, char *err, size_t errlen );

/* every *.so of a directory, by name; log (may be NULL) gets a line a
 * library - the number of stages it added and every reason - with a level as
 * in syslog: 6 when it added all its stages, 4 when it did not load or a
 * stage of it was refused. Returns the stages added */
int decap_plugins_load ( const char *dir, void (*log)(int level, const char *line) );

/*
 * A GS input from the packets of the Neumo driver: BBFrames in the packets
 * of a pseudo TS PID. out() gets the frames as units, each with its stream
 * and with DECAP_UNIT_GAP on the first frame of a stream after one that was
 * lost; a frame that lost packets after its start comes cut short (less than
 * the DFL of its header says) before that. A carrier that signals multistream
 * but whose stream number only counts the frames is told by its first frames
 * and comes out as the single stream it is.
 */
#define DECAP_GS_PID 0x10e      /* the PID the driver puts the frames in */

typedef struct decap_gs_source decap_gs_source_t;

decap_gs_source_t *decap_gs_source_create ( decap_out_cb_t out, void *opaque );
void decap_gs_source_destroy ( decap_gs_source_t *s );

/* a packet (188 bytes) of that PID: out() gets the frames that are whole
 * with it */
void decap_gs_source_packet ( decap_gs_source_t *s, const uint8_t *pkt );

/* 1: the stream number of this input counts its frames - it is one stream;
 * 0: input streams, or not known yet */
int decap_gs_source_counter ( const decap_gs_source_t *s );

/* how a counter is told (src/gs_source.h): the first steps of the stream
 * number from frame to frame, a counter has at least so many values in them,
 * at least so many percent of the steps forward (by 1 to 127) and so many
 * back (by 128 to 255) at most. For a host that tells it by itself as well
 * (the statistics of a tuned mux) */
#define DECAP_GS_ORDER_PAIRS    256
#define DECAP_GS_ORDER_VALUES   64
#define DECAP_GS_ORDER_PERCENT  95
#define DECAP_GS_ORDER_BACK     1

/* A frame as out() of a GS input gets it: 1 if its header (MATYPE-1, UPL)
 * tells a single input stream that is a transport stream - what a tuner
 * gives as a TS without the frames; 0 if it tells anything else (one input
 * stream of several, GSE, a generic stream, also one of TS packets); -1 if
 * it has no valid header. A host that tuned a transponder for its BBFrames
 * on the word of a driver sees by it whether the frames say so too */
int decap_gs_frame_plain_ts ( const uint8_t *frame, size_t len );

/*
 * An IQ input in the packets of a PID, so that a host can pass the samples
 * of a receiver the way it passes every other stream. The packets go in
 * blocks of 64. The first one of a block has the payload unit start flag and
 * begins with 24 bytes that say what the samples are of - "IQ", the format,
 * 0, the rate (4 bytes), the frequency in the middle in Hz (8 bytes) and the
 * number of the first sample of this packet (8 bytes: decap_iq_t's sample),
 * the most significant byte first - and has 160 bytes of samples; the 63
 * packets after it have 184 bytes of samples each. The continuity counter
 * tells lost packets, the number in a header how many samples were lost.
 */
#define DECAP_IQ_PID 0x10f

typedef void (*decap_ts_cb_t) (void *opaque, const uint8_t *ts, size_t len);

/* samples into packets: for a host with a receiver. The packer counts the
 * samples from its creation on (the sample of an iq given to it is not
 * read). The window may change (the receiver was retuned): the next packet
 * begins a new block, and what was begun of a packet for the window before
 * is lost - its samples are counted all the same, the count goes on */
typedef struct decap_iq_packer decap_iq_packer_t;

decap_iq_packer_t *decap_iq_packer_create ( const decap_iq_t *iq, decap_ts_cb_t out, void *opaque );
void decap_iq_packer_destroy ( decap_iq_packer_t *p );
void decap_iq_packer_window ( decap_iq_packer_t *p, const decap_iq_t *iq );
/* whole samples */
void decap_iq_packer_samples ( decap_iq_packer_t *p, const uint8_t *data, size_t len );
/* samples the host lost before the packer (the buffer of a receiver ran
 * over): they are counted, and the next packet begins a new block, with a
 * header, so that the jump reaches the other side. A packet begun and not
 * sent is lost with them (its samples are counted already) */
void decap_iq_packer_skip ( decap_iq_packer_t *p, uint64_t samples );

/* packets into IQ units: out() gets the samples in pieces, with what they
 * are of and the number of the first sample of each (iq->sample). A header
 * whose number is not the one expected, or lost packets (the continuity
 * counter jumped; what comes after them is dropped until the next header):
 * what was waiting goes out first, and the next piece has DECAP_UNIT_GAP -
 * its number says how many samples are missing before it */
typedef struct decap_iq_source decap_iq_source_t;

decap_iq_source_t *decap_iq_source_create ( decap_out_cb_t out, void *opaque );
void decap_iq_source_destroy ( decap_iq_source_t *s );
void decap_iq_source_packet ( decap_iq_source_t *s, const uint8_t *pkt );
/* what is waiting for more goes out now */
void decap_iq_source_flush ( decap_iq_source_t *s );

#ifdef __cplusplus
}
#endif

#endif /* TVH_DECAP_HOST_H */
