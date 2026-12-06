/*
 *  Tvheadend - the TS packets of BBFrames (DVB-S2, DVB-T2)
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

#include <string.h>
#include "bbframe.h"

/* the CRC-8 of DVB-S2 (polynomial 0xD5): of a BBHeader, and of each user
 * packet of a packetized stream in normal mode */
static const uint8_t bbframe_crc8_table[256] = {
  0x00, 0xd5, 0x7f, 0xaa, 0xfe, 0x2b, 0x81, 0x54, 0x29, 0xfc, 0x56, 0x83,
  0xd7, 0x02, 0xa8, 0x7d, 0x52, 0x87, 0x2d, 0xf8, 0xac, 0x79, 0xd3, 0x06,
  0x7b, 0xae, 0x04, 0xd1, 0x85, 0x50, 0xfa, 0x2f, 0xa4, 0x71, 0xdb, 0x0e,
  0x5a, 0x8f, 0x25, 0xf0, 0x8d, 0x58, 0xf2, 0x27, 0x73, 0xa6, 0x0c, 0xd9,
  0xf6, 0x23, 0x89, 0x5c, 0x08, 0xdd, 0x77, 0xa2, 0xdf, 0x0a, 0xa0, 0x75,
  0x21, 0xf4, 0x5e, 0x8b, 0x9d, 0x48, 0xe2, 0x37, 0x63, 0xb6, 0x1c, 0xc9,
  0xb4, 0x61, 0xcb, 0x1e, 0x4a, 0x9f, 0x35, 0xe0, 0xcf, 0x1a, 0xb0, 0x65,
  0x31, 0xe4, 0x4e, 0x9b, 0xe6, 0x33, 0x99, 0x4c, 0x18, 0xcd, 0x67, 0xb2,
  0x39, 0xec, 0x46, 0x93, 0xc7, 0x12, 0xb8, 0x6d, 0x10, 0xc5, 0x6f, 0xba,
  0xee, 0x3b, 0x91, 0x44, 0x6b, 0xbe, 0x14, 0xc1, 0x95, 0x40, 0xea, 0x3f,
  0x42, 0x97, 0x3d, 0xe8, 0xbc, 0x69, 0xc3, 0x16, 0xef, 0x3a, 0x90, 0x45,
  0x11, 0xc4, 0x6e, 0xbb, 0xc6, 0x13, 0xb9, 0x6c, 0x38, 0xed, 0x47, 0x92,
  0xbd, 0x68, 0xc2, 0x17, 0x43, 0x96, 0x3c, 0xe9, 0x94, 0x41, 0xeb, 0x3e,
  0x6a, 0xbf, 0x15, 0xc0, 0x4b, 0x9e, 0x34, 0xe1, 0xb5, 0x60, 0xca, 0x1f,
  0x62, 0xb7, 0x1d, 0xc8, 0x9c, 0x49, 0xe3, 0x36, 0x19, 0xcc, 0x66, 0xb3,
  0xe7, 0x32, 0x98, 0x4d, 0x30, 0xe5, 0x4f, 0x9a, 0xce, 0x1b, 0xb1, 0x64,
  0x72, 0xa7, 0x0d, 0xd8, 0x8c, 0x59, 0xf3, 0x26, 0x5b, 0x8e, 0x24, 0xf1,
  0xa5, 0x70, 0xda, 0x0f, 0x20, 0xf5, 0x5f, 0x8a, 0xde, 0x0b, 0xa1, 0x74,
  0x09, 0xdc, 0x76, 0xa3, 0xf7, 0x22, 0x88, 0x5d, 0xd6, 0x03, 0xa9, 0x7c,
  0x28, 0xfd, 0x57, 0x82, 0xff, 0x2a, 0x80, 0x55, 0x01, 0xd4, 0x7e, 0xab,
  0x84, 0x51, 0xfb, 0x2e, 0x7a, 0xaf, 0x05, 0xd0, 0xad, 0x78, 0xd2, 0x07,
  0x53, 0x86, 0x2c, 0xf9,
};

static uint8_t
bbframe_crc8 ( const uint8_t *p, size_t len )
{
  uint8_t c = 0;

  while (len-- > 0)
    c = bbframe_crc8_table[c ^ *p++];
  return c;
}

int
bbframe_header_mode ( const uint8_t *h )
{
  int m = bbframe_crc8(h, 9) ^ h[9];
  return (m == 0 || m == 1) ? m : -1;
}

int
bbframe_kind ( const uint8_t *frame, size_t len )
{
  const int mode = len >= BBFRAME_HEADER ? bbframe_header_mode(frame) : -1;
  int ts_gs;
  int upl;

  if (mode < 0)
    return BBFRAME_KIND_BAD;
  ts_gs = frame[0] >> 6;
  upl = (frame[2] << 8) | frame[3];
  if (ts_gs == 3)
    return mode == 0 && upl == 0 ? BBFRAME_KIND_GSE : BBFRAME_KIND_TS;
  if (ts_gs == 2)
    return BBFRAME_KIND_GSE;
  return mode == 0 && upl == 188 * 8 ? BBFRAME_KIND_TS : BBFRAME_KIND_GSE;
}

int
bbframe_frame_cut ( const uint8_t *frame, size_t len )
{
  return len >= BBFRAME_HEADER && bbframe_header_mode(frame) >= 0 &&
         BBFRAME_HEADER + ((((size_t)frame[4] << 8) | frame[5]) >> 3) > len;
}

void
bbframe_ts_init ( bbframe_ts_t *bt )
{
  memset(bt, 0, sizeof(*bt));
}

/* the packet that waits for the CRC-8 in the user packet after it goes out
 * as it is: what comes next is not that one */
static void
bbframe_ts_flush ( bbframe_ts_t *bt, bbframe_ts_cb_t cb, void *opaque )
{
  if (!bt->bt_held_n)
    return;
  bt->bt_held_n = 0;
  cb(opaque, bt->bt_held);
}

int
bbframe_frame_ts ( bbframe_ts_t *bt, const uint8_t *frame, size_t len,
                   bbframe_ts_cb_t cb, void *opaque )
{
  const uint8_t *h = frame;
  const uint8_t *d = h + BBFRAME_HEADER;
  size_t dfl, syncd, upl, i = 0, n;
  int mode = len < BBFRAME_HEADER ? -1 : bbframe_header_mode(h);
  int check;
  uint8_t ts[188];

  if (mode < 0) {
    bt->bt_errors++;
    bt->bt_synced = 0;
    return -1;
  }
  dfl = (((size_t)h[4] << 8) | h[5]) >> 3;
  if (BBFRAME_HEADER + dfl > len) {
    bt->bt_errors++;
    bt->bt_synced = 0;
    return -1;
  }
  /* a TS stream; a generic one of 188 byte user packets is one too (16E
   * 12677.964V says generic continuous, UPL 1504, SYNC 0xBB, and carries
   * PAT, PMT, SDT, NIT) */
  if (bbframe_kind(frame, len) != BBFRAME_KIND_TS)
    return 0;
  syncd = ((size_t)h[7] << 8) | h[8];
  if (mode == 1)
    upl = 187 + ((h[0] & 0x04) ? 1 : 0);
  else
    upl = (((size_t)h[2] << 8) | h[3]) >> 3;
  /* in normal mode the CRC-8 of the packet before comes first: the user
   * packet has the 187 bytes of the TS packet behind it */
  if (upl < (mode == 1 ? 187 : 188) || upl > sizeof(bt->bt_up)) {
    bt->bt_errors++;
    bt->bt_synced = 0;
    return -1;
  }
  if (syncd != 0xffff)
    syncd >>= 3;
  /* in normal mode a packetized stream (a TS, a generic packetized one) has
   * the CRC-8 of each user packet - all of it but that first byte, its ISSY
   * and DNP with it - in the first byte of the next: a packet waits for
   * it, and has the transport error indicator when it is not right. (Not in
   * a generic continuous stream, which may have none, nor in high
   * efficiency mode, which has none) */
  check = mode == 0 && ((h[0] >> 6) == 3 || (h[0] >> 6) == 0);

  /* the user packet begun in the frame before goes on only in a frame of
   * the same mode and UPL: another layout, and its rest may be longer than
   * a whole user packet of this frame. Else, or when SYNCD does not fit it,
   * the first user packet of this frame starts again. */
  if (!bt->bt_synced || mode != bt->bt_mode || upl != bt->bt_upl ||
      (syncd != 0xffff && syncd != (upl - bt->bt_up_len) % upl)) {
    bbframe_ts_flush(bt, cb, opaque);
    bt->bt_synced = 0;
    bt->bt_up_len = 0;
    bt->bt_mode = mode;
    bt->bt_upl = upl;
    if (syncd == 0xffff || syncd >= dfl)
      return 0;
    i = syncd;
    bt->bt_synced = 1;
    if (bt->bt_found)
      bt->bt_resyncs++;
    bt->bt_found = 1;
  }

  while (i < dfl) {
    n = upl - bt->bt_up_len;
    if (n > dfl - i)
      n = dfl - i;
    memcpy(bt->bt_up + bt->bt_up_len, d + i, n);
    bt->bt_up_len += n;
    i += n;
    if (bt->bt_up_len < upl)
      break;
    bt->bt_up_len = 0;
    if (!check) {
      bbframe_ts_flush(bt, cb, opaque);
      ts[0] = 0x47;
      memcpy(ts + 1, bt->bt_up + (mode == 1 ? 0 : 1), 187);
      cb(opaque, ts);
      continue;
    }
    if (bt->bt_held_n) {
      if (bt->bt_up[0] != bt->bt_held_crc)
        bt->bt_held[1] |= 0x80;
      cb(opaque, bt->bt_held);
    }
    bt->bt_held[0] = 0x47;
    memcpy(bt->bt_held + 1, bt->bt_up + 1, 187);
    bt->bt_held_crc = bbframe_crc8(bt->bt_up + 1, upl - 1);
    bt->bt_held_n = 1;
  }
  return 0;
}

/* **************************************************************************
 * The BBFrames in the packets of the Neumo driver
 * *************************************************************************/

#define BB_SYNC       0xb8
#define BB_PKT_DATA   180   /* bytes of a packet from byte 8 on */

int
bbframe_packet_header ( const uint8_t *pkt, uint8_t *isi, uint8_t *matype )
{
  if (pkt[5] != 0x80 || pkt[7] < 1 + BBFRAME_HEADER || pkt[7] > BB_PKT_DATA ||
      pkt[8] != BB_SYNC || bbframe_header_mode(pkt + 9) < 0)
    return -1;
  *matype = pkt[9];
  *isi = pkt[10];
  return 0;
}

void
bbframe_split_init ( bbframe_split_t *bs, int isi )
{
  memset(bs, 0, sizeof(*bs));
  bbframe_ts_init(&bs->bs_ts);
  bs->bs_isi = isi;
  bs->bs_cur = -1;
}

int
bbframe_split_take ( bbframe_split_t *bs, const uint8_t *pkt )
{
  uint8_t isi, matype;

  if (pkt[5] != 0x80 || pkt[7] == 0 || pkt[7] > BB_PKT_DATA)
    return 0;
  if (pkt[8] == BB_SYNC)
    bs->bs_cur = bbframe_packet_header(pkt, &isi, &matype) == 0 ? isi : -1;
  return bs->bs_cur >= 0 && (bs->bs_isi < 0 || bs->bs_cur == bs->bs_isi);
}

/* a frame of the stream that was not complete */
static void
bbframe_split_lost ( bbframe_split_t *bs )
{
  bs->bs_ts.bt_errors++;
  bs->bs_ts.bt_synced = 0;
  bs->bs_len = 0;
}

/* the frame given out was cut short: it is lost, and so is the start of the
 * frame whose packet cut it */
static void
bbframe_split_cut ( bbframe_split_t *bs )
{
  if (!bs->bs_cut)
    return;
  bs->bs_cut = 0;
  bs->bs_orphans++;
  bbframe_split_lost(bs);
}

/* a packet: the frame it completes (header and data field, *flen bytes),
 * else NULL */
static const uint8_t *
bbframe_split_add ( bbframe_split_t *bs, const uint8_t *pkt, size_t *flen )
{
  size_t len = pkt[7], dfl;
  const uint8_t *src;
  int start = pkt[8] == BB_SYNC;

  if (!bbframe_split_take(bs, pkt)) {
    if (start && bs->bs_len)
      bbframe_split_lost(bs);
    /* the start of a frame whose header is broken: the frame is lost, and
     * of which stream it was nobody knows - as one whose start did not
     * come. (Its other packets are passed over without a count: bs_cur
     * says they are of no stream) */
    if (start && bs->bs_cur < 0 && pkt[5] == 0x80 && pkt[7] != 0 && pkt[7] <= BB_PKT_DATA)
      bs->bs_orphans++;
    return NULL;
  }

  if (start) {
    if (bs->bs_len)
      bbframe_split_lost(bs);
    bs->bs_next = 1;
    src = pkt + 8;
  } else {
    /* a packet that does not follow the one before (by its counter): what
     * was lost in between ends the frame begun - its rest, and the start of
     * the frame this one is of. Without this, the packets of a frame whose
     * start was lost went on with one whose end was: a frame of two. The
     * frame goes out cut short (what came of it is whole: a GSE stream has
     * its packets in it) and counts as lost when it is out */
    if (bs->bs_len && pkt[8] != bs->bs_next) {
      bs->bs_next = pkt[8] + 1;
      bs->bs_cut = 1;
      *flen = bs->bs_len - 1;
      bs->bs_len = 0;
      return bs->bs_frame + 1;
    }
    if (bs->bs_len == 0) {
      if (pkt[8] != bs->bs_next)
        bs->bs_orphans++;          /* the start of a frame was lost */
      bs->bs_next = pkt[8] + 1;
      return NULL;
    }
    bs->bs_next = pkt[8] + 1;
    src = pkt + 9;
    len--;
  }
  if (bs->bs_len + len > sizeof(bs->bs_frame)) {
    bbframe_split_lost(bs);
    return NULL;
  }
  memcpy(bs->bs_frame + bs->bs_len, src, len);
  bs->bs_len += len;

  if (bs->bs_len < 1 + BBFRAME_HEADER)
    return NULL;
  dfl = (((size_t)bs->bs_frame[5] << 8) | bs->bs_frame[6]) >> 3;
  if (bs->bs_len < 1 + BBFRAME_HEADER + dfl)
    return NULL;
  bs->bs_len = 0;
  *flen = BBFRAME_HEADER + dfl;
  return bs->bs_frame + 1;
}

void
bbframe_split_ts ( bbframe_split_t *bs, const uint8_t *pkt,
                   bbframe_ts_cb_t cb, void *opaque )
{
  const uint8_t *frame;
  size_t len;

  /* (a frame cut short has no user packet that is whole for certain: it
   * counts once, as the frame lost that it is) */
  if ((frame = bbframe_split_add(bs, pkt, &len)) != NULL && !bs->bs_cut)
    bbframe_frame_ts(&bs->bs_ts, frame, len, cb, opaque);
  bbframe_split_cut(bs);
}

void
bbframe_split_frames ( bbframe_split_t *bs, const uint8_t *pkt,
                       bbframe_frame_cb_t cb, void *opaque )
{
  const uint8_t *frame;
  size_t len;

  if ((frame = bbframe_split_add(bs, pkt, &len)) != NULL)
    cb(opaque, frame, len, bs->bs_cur);
  bbframe_split_cut(bs);
}
