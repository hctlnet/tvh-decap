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

#ifndef RTP_AV_OPUS_AAC_H
#define RTP_AV_OPUS_AAC_H

#include <stddef.h>
#include <stdint.h>

/*
 * Opus packets in, AAC-LC frames in ADTS out (48 kHz, the channels of the
 * stream): a receiver and tvheadend know AAC in a TS, Opus they do not.
 * The times are those of the RTP clock of Opus (48 kHz, counted on past the
 * 32 bits of RTP): a gap in them is filled with silence up to a second,
 * after a longer one the audio starts anew; what comes before the end of the
 * last packet is left out. libavcodec: its Opus decoder and its AAC encoder.
 */

typedef struct opus_aac opus_aac_t;

/* an AAC frame in ADTS (len bytes), the time of its first sample */
typedef void (*opus_aac_cb_t) ( void *opaque, const uint8_t *adts, size_t len, int64_t t48 );

/* libavcodec has the decoder and the encoder */
int         opus_aac_available ( void );

/* channels: 1 or 2; NULL when it cannot be */
opus_aac_t *opus_aac_create ( int channels, opus_aac_cb_t cb, void *opaque );
void        opus_aac_destroy ( opus_aac_t *oa );

/* an Opus packet (n bytes) of so many samples, its first one at t48 */
void        opus_aac_packet ( opus_aac_t *oa, const uint8_t *d, size_t n, int64_t t48, int samples );

/* packets the decoder refused, and gaps filled */
uint64_t    opus_aac_errors ( const opus_aac_t *oa );

#endif /* RTP_AV_OPUS_AAC_H */
