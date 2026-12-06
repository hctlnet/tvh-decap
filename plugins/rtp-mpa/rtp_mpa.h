/*
 *  Tvheadend - MPEG audio and AAC in RTP as a transport stream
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
 *  along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef __TVH_RTP_MPA_H__
#define __TVH_RTP_MPA_H__

#include <stddef.h>
#include <stdint.h>

/*
 * MPEG audio in RTP (RFC 2250; the static payload type 14 of RFC 3551: layer
 * I, II or III, a clock of 90 kHz) as a transport stream with one radio
 * service: the frames of an RTP packet are a PES packet (a frame that comes
 * in several packets when all of them are there), the RTP time stamp its
 * PTS and, a little earlier, the PCR; a PAT, a PMT and an SDT go with it.
 *
 * And AAC in RTP as some senders of radio feeds have it: a dynamic payload
 * type, the payload ADTS frames one after the other and nothing else, or
 * the frames of an audio sync stream of LATM (with their sync word; not the
 * bare elements of RFC 3016); or ADTS frames in the payload type 14 of MPEG
 * audio, after the header of RFC 2250. The clock is the sampling frequency of the
 * audio or 90 kHz: which, two packets in a row tell. The same TS, its audio
 * AAC in ADTS or in LATM. Such a sender may put a header extension (id 0x5685)
 * before the audio, with the bytes of a serial line in it that go to the RDS
 * encoder of a transmitter: UECP frames (SPB 490). Those for every encoder
 * are a stream for RDS in the TS (stream type 0x89 with the ancillary data
 * descriptor "RDS via UECP", a frame a PES packet with the PTS of the audio
 * it came with); those for the encoder of one site are left out - nothing
 * tells which site the audio of a group is for.
 * Plain computation: no tvheadend state, no locks.
 */

#define RTP_MPA_PT 14

/* a UDP payload (n bytes) is such an RTP packet: version 2, payload type 14,
 * the header of RFC 2250 and - where a frame begins, at fragment offset 0 -
 * the header of an audio frame. *off and *len: the audio data; *frag: its
 * offset in the frame it is of (0: the packet begins with a frame).
 * 0: it is none */
int rtp_mpa_payload ( const uint8_t *d, size_t n, size_t *off, size_t *len, int *frag );

/* a UDP payload (n bytes) is an RTP packet with AAC: version 2, a dynamic
 * payload type, ADTS frames of one sampling frequency (*rate) from the first
 * byte of the payload to its last (*off, *len; *samples: of them all) - or
 * the payload type 14, the header of RFC 2250 (zero: no fragment) before
 * those frames.
 * 0: it is none */
int rtp_adts_payload ( const uint8_t *d, size_t n, size_t *off, size_t *len,
                       uint32_t *rate, uint32_t *samples );

/* the same for AAC in LATM: frames of an audio sync stream, 1024 samples
 * each. *rate: what a configuration in one of them told (AAC-LC only), 0 if
 * none has one */
int rtp_loas_payload ( const uint8_t *d, size_t n, size_t *off, size_t *len,
                       uint32_t *rate, uint32_t *samples );

/* the clock of the time stamps of AAC: a packet of so many samples of that
 * sampling frequency, the next one step later. The sampling frequency or
 * 90000, 0: neither */
uint32_t rtp_aac_clock ( uint32_t rate, uint32_t samples, uint32_t step );

typedef void (*rtp_mpa_cb_t) ( void *opaque, const uint8_t *ts, size_t len );

typedef struct rtp_mpa rtp_mpa_t;

/* tsid: of the transport stream; name: of its service (RTP has none) */
rtp_mpa_t *rtp_mpa_create ( uint16_t tsid, const char *name, rtp_mpa_cb_t cb, void *opaque );
void       rtp_mpa_destroy ( rtp_mpa_t *rm );

/* a UDP payload: if it is such an RTP packet, the TS packets of its frames
 * go to cb (188 bytes a call). A frame with a part missing is left out */
void       rtp_mpa_packet ( rtp_mpa_t *rm, const uint8_t *d, size_t n );

typedef struct rtp_mpa_stats {
  uint64_t rds_frames;    /* UECP frames given */
  uint64_t rds_other;     /* ... for the encoder of one site: left out */
  uint64_t rds_broken;    /* ... not whole: the length, the CRC */
} rtp_mpa_stats_t;

void       rtp_mpa_get_stats ( const rtp_mpa_t *rm, rtp_mpa_stats_t *st );

#endif /* __TVH_RTP_MPA_H__ */
