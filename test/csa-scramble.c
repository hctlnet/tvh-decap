/* csa-scramble <in.ts> <pid> <hexword> <out.ts> - for tests: scramble the
 * payload of the packets of <pid> with DVB-CSA under a BISS session word
 * (12 or 16 hex), set the even scrambling bits. Not part of the library. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <dvbcsa/dvbcsa.h>

int main(int argc, char **argv)
{
  if (argc != 5) { fprintf(stderr, "usage: %s in pid word out\n", argv[0]); return 2; }
  int pid = (int)strtol(argv[2], NULL, 0);
  const char *w = argv[3]; size_t n = strlen(w);
  dvbcsa_cw_t cw; uint8_t b[8]; size_t i;
  for (i = 0; i < n / 2; i++) { char h[3] = { w[2*i], w[2*i+1], 0 }; b[i] = (uint8_t)strtoul(h, NULL, 16); }
  if (n == 12) { cw[0]=b[0];cw[1]=b[1];cw[2]=b[2];cw[3]=b[0]+b[1]+b[2];cw[4]=b[3];cw[5]=b[4];cw[6]=b[5];cw[7]=b[3]+b[4]+b[5]; }
  else { memcpy(cw, b, 8); }
  struct dvbcsa_key_s *k = dvbcsa_key_alloc(); dvbcsa_key_set(cw, k);
  FILE *in = fopen(argv[1], "rb"), *out = fopen(argv[4], "wb");
  if (!in || !out) { perror("open"); return 1; }
  uint8_t p[188];
  while (fread(p, 1, 188, in) == 188) {
    int pp = ((p[1] & 0x1f) << 8) | p[2];
    if (p[0] == 0x47 && pp == pid && !(p[1] & 0x80)) {
      size_t off = 4 + ((p[3] & 0x20) ? (size_t)1 + p[4] : 0);
      if (off < 188) dvbcsa_encrypt(k, p + off, (unsigned)(188 - off));
      p[3] = (p[3] & 0x3f) | 0x80;      /* even */
    }
    fwrite(p, 1, 188, out);
  }
  dvbcsa_key_free(k); fclose(in); fclose(out); return 0;
}
