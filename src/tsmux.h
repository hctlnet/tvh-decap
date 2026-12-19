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

#ifndef TVH_DECAP_TSMUX_H
#define TVH_DECAP_TSMUX_H

#include <stddef.h>
#include <stdint.h>

/*
 * The transport stream side of a stage that makes one: the tables it writes
 * (PAT, PMT, SDT, EIT) and the PES packets of its streams. Sections are built
 * into a buffer of TS_SECTION_MAX bytes, with their CRC.
 */

#define TS_SECTION_MAX 4096
#define TS_PID_PAT     0x0000
#define TS_PID_SDT     0x0011
#define TS_PID_EIT     0x0012

typedef void (*ts_out_t) (void *opaque, const uint8_t *ts, size_t len);

/* a section as packets of a PID (cc: its continuity counter, counted on) */
void ts_section_out ( const uint8_t *sec, size_t n, int pid, uint8_t *cc, ts_out_t out, void *opaque );

/* the sections; each returns its length */
size_t ts_pat ( uint8_t *sec, uint16_t tsid, uint16_t program, uint16_t pmt_pid );
/* the streams of a PMT: PID and stream type; the PCR is in the first */
typedef struct ts_es {
  uint16_t pid;
  uint8_t  type;          /* 0x1b H.264, 0x24 HEVC, 0x0f AAC in ADTS */
  char     lang[4];       /* ISO 639-2 for audio, "" none */
} ts_es_t;
/* version: of the table, which a receiver reads again when it changes */
size_t ts_pmt ( uint8_t *sec, uint16_t program, const ts_es_t *es, int n, uint8_t version );
/* provider and name in UTF-8; version: of the table, which a receiver reads
 * again when it changes; eit: the stream has an EIT schedule of the service */
size_t ts_sdt ( uint8_t *sec, uint16_t tsid, uint16_t onid, uint16_t sid, uint8_t type,
                const char *provider, const char *name, uint8_t version, int eit );

/* the first PAT in a run of packets: its transport stream id, its first
 * programme and that one's PMT PID; 0 when there is none */
int ts_pat_find ( const uint8_t *ts, size_t len, uint16_t *tsid, uint16_t *program, uint16_t *pmt_pid );

/* the first presentation time stamp in a run of packets (of any PID); 0
 * when it has none */
int ts_first_pts ( const uint8_t *ts, size_t len, uint64_t *pts );

/* An elementary stream as PES in packets of a PID: an access unit with its
 * times (90 kHz); pcr: the packet that starts it carries a PCR (dts minus
 * lead). */
typedef struct ts_pes {
  uint16_t pid;
  uint8_t  stream_id;     /* 0xe0 video, 0xc0 audio */
  uint8_t  cc;
  int      discontinuity; /* the time base is another from the next unit on: it says so, once */
} ts_pes_t;

void ts_pes_out ( ts_pes_t *p, const uint8_t *au, size_t n, uint64_t pts, uint64_t dts,
                  int with_pcr, uint64_t pcr, int random_access, ts_out_t out, void *opaque );

#endif /* TVH_DECAP_TSMUX_H */
