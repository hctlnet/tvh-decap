/* ref-chain <capture of BBFrames> <pid> <a.b.c.d> <port> - the way tvheadend's
 * sub-mux input unpacks today (main d3142b13d), to compare the stages with:
 * the TS of the single stream out of the BBFrames (bbframe_split_ts), with
 * a PID its MPE datagrams (mpe_feed) and the TS of the group (ip_ts). With
 * pid 0 the TS out of the BBFrames itself. To stdout. */
#include <stdio.h>
#include <stdlib.h>
#include "bbframe.h"
#include "mpe.h"
#include "ip_ts.h"

static int pid;
static mpe_t *mpe;
static ip_ts_t *it;

static void ts_out(void *o, const uint8_t *ts, size_t len) { (void)o; fwrite(ts, 1, len, stdout); }
static void datagram(void *o, const mpe_datagram_t *d) { (void)o; if (d->ethertype == 0x0800) ip_ts_ipv4(it, d->data, d->len); }
static void ts_packet(void *o, const uint8_t *ts)
{
  (void)o;
  if (pid == 0) fwrite(ts, 1, 188, stdout);
  else mpe_feed(mpe, ts, 188, pid, datagram, NULL);
}

int main(int argc, char **argv)
{
  static uint8_t buf[188 * 512];
  static bbframe_split_t bs;
  FILE *f = fopen(argv[1], "rb");
  unsigned a, b, c, d;
  size_t n, o;

  if (argc < 5 || f == NULL) return 2;
  pid = atoi(argv[2]);
  sscanf(argv[3], "%u.%u.%u.%u", &a, &b, &c, &d);
  mpe = mpe_create();
  it = ip_ts_create((a << 24) | (b << 16) | (c << 8) | d, atoi(argv[4]), ts_out, NULL);
  bbframe_split_init(&bs, -1);
  while ((n = fread(buf, 1, sizeof(buf), f)) >= 188)
    for (o = 0; o + 188 <= n; o += 188)
      if (buf[o] == 0x47 && (((buf[o + 1] & 0x1f) << 8) | buf[o + 2]) == 0x10e)
        bbframe_split_ts(&bs, buf + o, ts_packet, NULL);
  ip_ts_destroy(it);
  mpe_destroy(mpe);
  fclose(f);
  return 0;
}
