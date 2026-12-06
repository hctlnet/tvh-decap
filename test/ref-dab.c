/* ref-dab <capture> <mode> ... - a DAB ensemble as tvheadend's sub-mux input makes its
 * TS today (main d3142b13d, dab_stream.c), with the same libdvbdab:
 *   mpe  <pid> <a.b.c.d> <port>          the datagrams of the MPE PID to a streamer of IPv4
 *   gse  <isi> <a.b.c.d> <port> <eid>    the PDUs of the GSE stream (a capture of BBFrames)
 *   eti  <pid> <pad> <bit> <inv> [<isi>] ETI-NA in a PID (with an ISI: of that input stream)
 *   tsni <pid>                           TS NI in a PID
 * The services start when the streamer is ready, looked at after every feed. To stdout. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dvbdab/dvbdab_c.h>
#include "bbframe.h"
#include "mpe.h"
#include "gse_bbframes.h"

static dvbdab_streamer_t *st;
static int started, pid;
static mpe_t *mpe;

static void ts_out(void *o, const uint8_t *d, size_t len) { (void)o; if (d && len) fwrite(d, 1, len, stdout); }
/* with LOGOS=<dir> in the environment: the logos, named as decap-run --side names them */
static void logo(void *o, const dvbdab_logo_t *l)
{
  char path[512];
  FILE *f;
  if (!l->data || !l->len || !l->mime_type) return;
  snprintf(path, sizeof(path), "%s/logo-%u-%dx%d.%s", (const char *)o, (unsigned)l->sid, l->width, l->height,
           !strcmp(l->mime_type, "image/jpeg") ? "jpg" : "png");
  if ((f = fopen(path, "wb")) != NULL) { fwrite(l->data, 1, l->len, f); fclose(f); }
}
static void ready(void) { if (!started && dvbdab_streamer_is_basic_ready(st)) { dvbdab_streamer_start_all(st); started = 1; } }
static void feed(const uint8_t *d, size_t len) { dvbdab_streamer_feed(st, d, len); ready(); }
static void datagram(void *o, const mpe_datagram_t *d) { (void)o; if (d->ethertype == 0x0800) feed(d->data, d->len); }
static void pdu(void *o, const gse_pdu_t *p) { (void)o; if (p->protocol_type == 0x0800) feed(p->data, p->len); }
static void ts_packet(void *o, const uint8_t *ts) { (void)o; feed(ts, 188); }
static uint32_t ip(const char *s) { unsigned a, b, c, d; sscanf(s, "%u.%u.%u.%u", &a, &b, &c, &d); return (a << 24) | (b << 16) | (c << 8) | d; }

int main(int argc, char **argv)
{
  static uint8_t buf[188 * 512];
  static bbframe_split_t bs;
  dvbdab_streamer_config_t cfg;
  gse_bbframes_t *gb = NULL;
  const char *mode = argc > 3 ? argv[2] : "";
  FILE *f = argc > 3 ? fopen(argv[1], "rb") : NULL;
  int isi = -1;
  size_t n, o;

  if (f == NULL) return 2;
  memset(&cfg, 0, sizeof(cfg));
  dvbdab_set_log_level(DVBDAB_LOG_ERROR);
  if (!strcmp(mode, "mpe") && argc == 6) {
    cfg.format = DVBDAB_FORMAT_IPV4; cfg.pid = pid = atoi(argv[3]);
    cfg.filter_ip = ip(argv[4]); cfg.filter_port = atoi(argv[5]);
    mpe = mpe_create();
  } else if (!strcmp(mode, "gse") && argc == 7) {
    cfg.format = DVBDAB_FORMAT_IPV4; cfg.pid = 0x10e;
    cfg.filter_ip = ip(argv[4]); cfg.filter_port = atoi(argv[5]); cfg.eid = strtol(argv[6], NULL, 0);
    gb = gse_bbframes_create(atoi(argv[3]), pdu, NULL);
  } else if (!strcmp(mode, "eti") && argc >= 7) {
    cfg.format = DVBDAB_FORMAT_ETI_NA; cfg.pid = atoi(argv[3]);
    cfg.eti_padding = atoi(argv[4]); cfg.eti_bit_offset = atoi(argv[5]); cfg.eti_inverted = atoi(argv[6]);
    if (argc > 7) isi = atoi(argv[7]);
  } else if (!strcmp(mode, "tsni") && argc == 4) {
    cfg.format = DVBDAB_FORMAT_TSNI; cfg.pid = atoi(argv[3]);
  } else return 2;
  st = dvbdab_streamer_create(&cfg);
  if (st == NULL) return 1;
  dvbdab_streamer_set_output(st, ts_out, NULL);
  if (getenv("LOGOS")) dvbdab_streamer_set_logo_callback(st, logo, getenv("LOGOS"));
  if (isi >= 0) bbframe_split_init(&bs, isi);
  while ((n = fread(buf, 1, sizeof(buf), f)) >= 188) {
    n -= n % 188;
    if (gb) gse_bbframes_feed(gb, buf, n, 0x10e);
    else if (mpe) mpe_feed(mpe, buf, n, pid, datagram, NULL);
    else if (isi < 0) feed(buf, n);
    else
      for (o = 0; o < n; o += 188)
        if (buf[o] == 0x47 && (((buf[o + 1] & 0x1f) << 8) | buf[o + 2]) == 0x10e)
          bbframe_split_ts(&bs, buf + o, ts_packet, NULL);
  }
  dvbdab_streamer_destroy(st);
  gse_bbframes_destroy(gb);
  if (mpe) mpe_destroy(mpe);
  fclose(f);
  return 0;
}
