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

#include "opus_aac.h"

#include <stdlib.h>
#include <string.h>

#include <libavcodec/avcodec.h>
#include <libavutil/audio_fifo.h>
#include <libavutil/channel_layout.h>
#include <libavutil/mem.h>

#define OA_RATE      48000
#define OA_FRAME     1024           /* samples of an AAC-LC frame */
#define OA_GAP_MAX   OA_RATE        /* a gap filled with silence, at most */
#define OA_BITRATE   64000          /* a channel */

struct opus_aac {
  AVCodecContext *dec;
  AVCodecContext *enc;
  AVAudioFifo    *fifo;
  AVPacket       *pkt;
  AVFrame        *frame;
  AVFrame        *aac_in;
  int             channels;
  int             running;          /* next and fifo_t say something */
  int64_t         next;             /* the time the next packet should have */
  int64_t         fifo_t;           /* the time of the first sample in the fifo */
  uint64_t        errors;
  opus_aac_cb_t   cb;
  void           *opaque;
};

/* the identification header of Ogg Opus (RFC 7845 5.1), which the decoder
 * of libavcodec takes as its extradata: channel mapping family 0, no
 * pre-skip (RTP times the first sample a packet codes) */
static int
oa_opus_head ( AVCodecContext *c, int channels )
{
  static const uint8_t head[19] = {
    'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, 0, 0, 0, 0x80, 0xbb, 0, 0, 0, 0, 0
  };

  c->extradata = av_mallocz(sizeof(head) + AV_INPUT_BUFFER_PADDING_SIZE);
  if (c->extradata == NULL)
    return -1;
  memcpy(c->extradata, head, sizeof(head));
  c->extradata[9] = (uint8_t)channels;
  c->extradata_size = sizeof(head);
  return 0;
}

int
opus_aac_available ( void )
{
  return avcodec_find_decoder(AV_CODEC_ID_OPUS) != NULL && avcodec_find_encoder(AV_CODEC_ID_AAC) != NULL;
}

opus_aac_t *
opus_aac_create ( int channels, opus_aac_cb_t cb, void *opaque )
{
  const AVCodec *dc = avcodec_find_decoder(AV_CODEC_ID_OPUS);
  const AVCodec *ec = avcodec_find_encoder(AV_CODEC_ID_AAC);
  opus_aac_t *oa;

  if (dc == NULL || ec == NULL || channels < 1 || channels > 2)
    return NULL;
  oa = calloc(1, sizeof(*oa));
  if (oa == NULL)
    return NULL;
  oa->channels = channels;
  oa->cb = cb;
  oa->opaque = opaque;

  oa->dec = avcodec_alloc_context3(dc);
  if (oa->dec == NULL)
    goto fail;
  oa->dec->sample_rate = OA_RATE;
  av_channel_layout_default(&oa->dec->ch_layout, channels);
  if (oa_opus_head(oa->dec, channels) || avcodec_open2(oa->dec, dc, NULL) < 0)
    goto fail;

  oa->enc = avcodec_alloc_context3(ec);
  if (oa->enc == NULL)
    goto fail;
  oa->enc->sample_rate = OA_RATE;
  oa->enc->sample_fmt = AV_SAMPLE_FMT_FLTP;
  oa->enc->bit_rate = (int64_t)OA_BITRATE * channels;
  oa->enc->profile = AV_PROFILE_AAC_LOW;
  oa->enc->time_base = (AVRational){ 1, OA_RATE };
  av_channel_layout_default(&oa->enc->ch_layout, channels);
  if (avcodec_open2(oa->enc, ec, NULL) < 0 || oa->enc->frame_size != OA_FRAME)
    goto fail;

  oa->fifo = av_audio_fifo_alloc(AV_SAMPLE_FMT_FLTP, channels, 4 * OA_FRAME);
  oa->pkt = av_packet_alloc();
  oa->frame = av_frame_alloc();
  oa->aac_in = av_frame_alloc();
  if (oa->fifo == NULL || oa->pkt == NULL || oa->frame == NULL || oa->aac_in == NULL)
    goto fail;
  oa->aac_in->nb_samples = OA_FRAME;
  oa->aac_in->format = AV_SAMPLE_FMT_FLTP;
  oa->aac_in->sample_rate = OA_RATE;
  if (av_channel_layout_copy(&oa->aac_in->ch_layout, &oa->enc->ch_layout) < 0 ||
      av_frame_get_buffer(oa->aac_in, 0) < 0)
    goto fail;
  return oa;

fail:
  opus_aac_destroy(oa);
  return NULL;
}

void
opus_aac_destroy ( opus_aac_t *oa )
{
  if (oa == NULL)
    return;
  avcodec_free_context(&oa->dec);
  avcodec_free_context(&oa->enc);
  if (oa->fifo)
    av_audio_fifo_free(oa->fifo);
  av_packet_free(&oa->pkt);
  av_frame_free(&oa->frame);
  av_frame_free(&oa->aac_in);
  free(oa);
}

uint64_t
opus_aac_errors ( const opus_aac_t *oa )
{
  return oa->errors;
}

/* an AAC frame from the encoder, with the header of ADTS (ISO/IEC 13818-7
 * 6.2: MPEG-4, no CRC, AAC-LC, 48 kHz - index 3) */
static void
oa_adts_out ( opus_aac_t *oa, const AVPacket *p )
{
  uint8_t buf[7 + 8192];
  const size_t len = 7 + (size_t)p->size;

  if (p->size <= 0 || len > sizeof(buf))
    return;
  buf[0] = 0xff;
  buf[1] = 0xf1;
  buf[2] = (uint8_t)((1 << 6) | (3 << 2) | ((oa->channels >> 2) & 1));
  buf[3] = (uint8_t)(((oa->channels & 3) << 6) | ((len >> 11) & 3));
  buf[4] = (uint8_t)(len >> 3);
  buf[5] = (uint8_t)(((len & 7) << 5) | 0x1f);
  buf[6] = 0xfc;
  memcpy(buf + 7, p->data, (size_t)p->size);
  oa->cb(oa->opaque, buf, len, p->pts);
}

/* the frames of 1024 samples the fifo holds, through the encoder */
static void
oa_encode ( opus_aac_t *oa )
{
  while (av_audio_fifo_size(oa->fifo) >= OA_FRAME) {
    if (av_frame_make_writable(oa->aac_in) < 0 ||
        av_audio_fifo_read(oa->fifo, (void **)oa->aac_in->data, OA_FRAME) != OA_FRAME)
      return;
    oa->aac_in->pts = oa->fifo_t;
    oa->fifo_t += OA_FRAME;
    if (avcodec_send_frame(oa->enc, oa->aac_in) < 0)
      continue;
    while (avcodec_receive_packet(oa->enc, oa->pkt) == 0) {
      oa_adts_out(oa, oa->pkt);
      av_packet_unref(oa->pkt);
    }
  }
}

/* so many samples of silence into the fifo */
static void
oa_silence ( opus_aac_t *oa, int samples )
{
  static const float zero[1024];
  const void *planes[2] = { zero, zero };
  int n;

  while (samples > 0) {
    n = samples < 1024 ? samples : 1024;
    av_audio_fifo_write(oa->fifo, (void **)planes, n);
    samples -= n;
    oa_encode(oa);
  }
}

void
opus_aac_packet ( opus_aac_t *oa, const uint8_t *d, size_t n, int64_t t48, int samples )
{
  int64_t gap;

  if (oa->running) {
    gap = t48 - oa->next;
    if (gap < 0)
      return;                   /* it is there already, or something in its place */
    if (gap > 0 && gap <= OA_GAP_MAX) {
      oa->errors++;
      oa_silence(oa, (int)gap);
    } else if (gap > 0) {
      oa->errors++;
      av_audio_fifo_reset(oa->fifo);
      oa->running = 0;
    }
  }
  if (!oa->running) {
    oa->fifo_t = t48;
    oa->running = 1;
  }
  oa->next = t48 + samples;

  oa->pkt->data = (uint8_t *)d;
  oa->pkt->size = (int)n;
  if (avcodec_send_packet(oa->dec, oa->pkt) < 0) {
    oa->errors++;
    oa->pkt->data = NULL;
    oa->pkt->size = 0;
    oa_silence(oa, samples);
    return;
  }
  oa->pkt->data = NULL;
  oa->pkt->size = 0;
  while (avcodec_receive_frame(oa->dec, oa->frame) == 0) {
    if (oa->frame->ch_layout.nb_channels == oa->channels &&
        oa->frame->format == AV_SAMPLE_FMT_FLTP)
      av_audio_fifo_write(oa->fifo, (void **)oa->frame->extended_data, oa->frame->nb_samples);
    else
      oa->errors++;
    av_frame_unref(oa->frame);
  }
  oa_encode(oa);
}
