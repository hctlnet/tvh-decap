/* ref-isi <capture of BBFrames> <isi> - the TS of an input stream as tvheadend's
 * sub-mux input unpacks it today (bbframe_split_ts). To stdout. */
#include <stdio.h>
#include <stdlib.h>
#include "bbframe.h"
static void ts_packet(void *o, const uint8_t *ts) { (void)o; fwrite(ts, 1, 188, stdout); }
int main(int argc, char **argv)
{
  static uint8_t buf[188 * 512];
  static bbframe_split_t bs;
  FILE *f = fopen(argv[1], "rb");
  size_t n, o;
  if (argc < 3 || f == NULL) return 2;
  bbframe_split_init(&bs, atoi(argv[2]));
  while ((n = fread(buf, 1, sizeof(buf), f)) >= 188)
    for (o = 0; o + 188 <= n; o += 188)
      if (buf[o] == 0x47 && (((buf[o + 1] & 0x1f) << 8) | buf[o + 2]) == 0x10e)
        bbframe_split_ts(&bs, buf + o, ts_packet, NULL);
  fclose(f);
  return 0;
}
