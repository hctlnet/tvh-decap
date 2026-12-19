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

#ifndef RTP_AV_H
#define RTP_AV_H

#include "rtp.h"

#include <stddef.h>
#include <stdint.h>

/*
 * H.264 video (RFC 6184, the non-interleaved mode: single NAL units, STAP-A,
 * FU-A) and Opus audio (RFC 7587) in RTP, each on a port of its own of one
 * multicast group, with RTCP beside each (the port after it), as a transport
 * stream with one service: the video as it is, the audio as AAC-LC.
 *
 * Nothing announces what a port carries here (no SDP): the payload types
 * are dynamic ones. So a port counts as H.264 or Opus only when its packets
 * keep to the rules of that payload format, packet after packet:
 *  - H.264: every payload a single NAL unit, a STAP-A or an FU-A with a
 *    NAL unit header that is one (forbidden bit 0, types 1-23 inside); the
 *    time stamp the same in the packets of an access unit and another after
 *    the packet with the marker bit (its last one); and a sequence parameter
 *    set that reads (profile, level, size);
 *  - Opus: every payload a packet of RFC 6716 (3.1, 3.2: the TOC byte, the
 *    frame count code and the frame lengths it gives), and the time stamp
 *    of the next packet that much later as its frames last, on a clock of
 *    48 kHz.
 * A port with anything else in between starts over.
 *
 * The times: RTP times each stream on a clock of its own. The sender
 * reports of RTCP tell where those clocks are on one wall clock (NTP); the
 * TS starts when each stream had one (at most RAV_SYNC_WAIT of the first
 * stream later), so that sound and picture keep together. A stream alone
 * starts at once. A stream without a report, or with one of a clock far from
 * that of the others, is timed by when its packets came; a report that comes
 * later puts it where it belongs.
 *
 * A sender that starts again (another source, time stamps or sequence
 * numbers that jump) goes on in the TS beside the other streams, whose times
 * do not change, until its next report puts it right. The PCR is with one
 * stream, the first sound; with another one when nothing comes of that one
 * for RAV_SILENT seconds.
 */

#define RAV_PORTS     8         /* ports of a group looked at */
#define RAV_AUDIO_MAX 4         /* Opus streams in the TS, at most: each is coded anew */

typedef enum {
  RAV_NONE = 0,
  RAV_H264,
  RAV_OPUS,
} rav_kind_t;

/* an Opus packet (RFC 6716 3.1, 3.2): the samples it codes at 48 kHz and
 * whether it is coded stereo; 0 when it is none */
int rav_opus_samples ( const uint8_t *p, size_t n, int *stereo );

/* what a sequence parameter set tells */
typedef struct rav_sps {
  int profile;
  int level;              /* level_idc: 30 is 3.0 */
  int width;
  int height;
} rav_sps_t;

/* an SPS NAL unit (with its header): 1 when it reads */
int rav_h264_sps ( const uint8_t *nal, size_t n, rav_sps_t *s );

/* what a port carries, as its packets tell it */
typedef struct rav_detect {
  rav_kind_t kind;        /* certain: H.264 or Opus */
  int        have;        /* a packet before */
  uint8_t    pt;
  int        marker;
  uint16_t   seq;
  uint32_t   ts;
  uint32_t   ssrc;
  int        opus_samples;  /* of the packet before, 0 none */
  unsigned   opus_good;   /* packets in a row that keep to the rules */
  unsigned   h264_good;
  int        sps_read;
  rav_sps_t  sps;
  int        stereo;
  uint64_t   packets;
} rav_detect_t;

/* a packet of the port; its kind once it is certain */
rav_kind_t rav_detect_feed ( rav_detect_t *dt, const rtp_packet_t *r );

/* the line a probe gives for a group: what its ports are */
void rav_detect_text ( char *buf, size_t len, const rav_detect_t *dt, const uint16_t *ports, int n );

/* ---- the TS of a group ------------------------------------------------- */

typedef void (*rav_out_t) ( void *opaque, const uint8_t *ts, size_t len );
typedef void (*rav_log_t) ( void *opaque, int level, const char *msg );

typedef struct rav rav_t;

/* tsid: of the TS; name: of its service (UTF-8; RTP has none) */
rav_t *rav_create ( uint16_t tsid, const char *name, rav_out_t out, rav_log_t log, void *opaque );
void   rav_destroy ( rav_t *rv );

/* a UDP datagram of the group: its port and payload */
void   rav_datagram ( rav_t *rv, uint16_t port, const uint8_t *d, size_t n );

/* the PIDs of the TS someone takes (n less than 0: all): sound nobody takes
 * is not coded, but for the one the PCR is with */
void   rav_out_pids ( rav_t *rv, const uint16_t *pids, int n );

typedef struct rav_stats {
  uint64_t lost;          /* RTP packets that did not come (sequence numbers) */
  uint64_t errors;        /* NAL units left out (a fragment missing), audio
                           * packets the decoder refused, gaps filled */
} rav_stats_t;

void   rav_get_stats ( const rav_t *rv, rav_stats_t *st );

#endif /* RTP_AV_H */
