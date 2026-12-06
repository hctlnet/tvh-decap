/* ref-gse <capture of BBFrames> <isi, -1 all> <a.b.c.d> <port> - the way tvheadend's
 * sub-mux input unpacks a TS in IP in GSE today (main d3142b13d): the PDUs of
 * the GSE stream (gse_bbframes), the TS of the group (ip_ts). To stdout. */
#include <stdio.h>
#include <stdlib.h>
#include "gse_bbframes.h"
#include "ip_ts.h"

static ip_ts_t *it;
static void ts_out(void *o, const uint8_t *ts, size_t len) { (void)o; fwrite(ts, 1, len, stdout); }
static void pdu(void *o, const gse_pdu_t *p) { (void)o; if (p->protocol_type == 0x0800) ip_ts_ipv4(it, p->data, p->len); }

int main(int argc, char **argv)
{
  static uint8_t buf[188 * 512];
  FILE *f = fopen(argv[1], "rb");
  gse_bbframes_t *gb;
  unsigned a, b, c, d;
  size_t n;

  if (argc < 5 || f == NULL) return 2;
  sscanf(argv[3], "%u.%u.%u.%u", &a, &b, &c, &d);
  it = ip_ts_create((a << 24) | (b << 16) | (c << 8) | d, atoi(argv[4]), ts_out, NULL);
  gb = gse_bbframes_create(atoi(argv[2]), pdu, NULL);
  while ((n = fread(buf, 1, sizeof(buf), f)) >= 188)
    gse_bbframes_feed(gb, buf, n - n % 188, 0x10e);
  gse_bbframes_destroy(gb);
  ip_ts_destroy(it);
  fclose(f);
  return 0;
}
