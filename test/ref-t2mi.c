/* ref-t2mi <capture> <pid> <plp, -1 the first with a TS> [<isi>] - the TS of a PLP out
 * of the T2-MI of a PID as tvheadend's sub-mux input unpacks it today (main
 * d3142b13d): the packets of the PID that are not scrambled to t2mi_packet(), the
 * format detected. With an ISI the capture is one of BBFrames and the PID is in the
 * TS of that input stream (bbframe_split_ts). To stdout. */
#include <stdio.h>
#include <stdlib.h>
#include "bbframe.h"
#include "t2mi.h"

static int pid;
static t2mi_t tm;

static void ts_out(void *o, const uint8_t *ts) { (void)o; fwrite(ts, 1, 188, stdout); }
static void ts_packet(void *o, const uint8_t *ts)
{
  (void)o;
  if (ts[0] == 0x47 && (((ts[1] & 0x1f) << 8) | ts[2]) == pid && !(ts[3] & 0xc0))
    t2mi_packet(&tm, ts);
}

int main(int argc, char **argv)
{
  static uint8_t buf[188 * 512];
  static bbframe_split_t bs;
  FILE *f = argc >= 4 ? fopen(argv[1], "rb") : NULL;
  size_t n, o;

  if (f == NULL) return 2;
  pid = atoi(argv[2]);
  t2mi_init(&tm, T2MI_FORMAT_AUTO, atoi(argv[3]), ts_out, NULL);
  if (argc > 4) bbframe_split_init(&bs, atoi(argv[4]));
  while ((n = fread(buf, 1, sizeof(buf), f)) >= 188)
    for (o = 0; o + 188 <= n; o += 188) {
      if (argc <= 4)
        ts_packet(NULL, buf + o);
      else if (buf[o] == 0x47 && (((buf[o + 1] & 0x1f) << 8) | buf[o + 2]) == 0x10e)
        bbframe_split_ts(&bs, buf + o, ts_packet, NULL);
    }
  t2mi_done(&tm);
  fclose(f);
  return 0;
}
