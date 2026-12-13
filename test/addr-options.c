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

/*
 * decap_addr_identity(): an address without the fields a stage names as its
 * options - what a host knows a stream by. The option of the DAB stages
 * ("aac=latm") in an address made a second sub-mux of the stream at the next
 * scan, whose probe tells the address without it.
 */

#include "tvh_decap_host.h"

#include <stdio.h>
#include <string.h>

static int fails;

static void
same ( const decap_stage_t *st, const char *address, const char *want )
{
  char buf[64];
  char tiny[4];
  const size_t n = decap_addr_identity(st, address, buf, sizeof(buf));

  if (strcmp(buf, want) || n != strlen(want)) {
    fprintf(stderr, "addr-options: \"%s\" is \"%s\" (%zu), expected \"%s\"\n", address ? address : "(null)", buf, n, want);
    fails++;
  }
  /* a buffer too small: the length is told, nothing is written beyond it */
  memset(tiny, 'x', sizeof(tiny));
  if (decap_addr_identity(st, address, tiny, 3) != strlen(want) || tiny[3] != 'x' || strlen(tiny) > 2) {
    fprintf(stderr, "addr-options: \"%s\" into a small buffer\n", address ? address : "(null)");
    fails++;
  }
}

int
main ( void )
{
  decap_stage_t st;
  decap_stage_t old;

  memset(&st, 0, sizeof(st));
  st.abi = TVH_DECAP_ABI;
  st.size = sizeof(st);
  st.options = "aac,deemph";
  same(&st, "pid=1234;pad=12;bit=0;inv=0;aac=latm", "pid=1234;pad=12;bit=0;inv=0");
  same(&st, "aac=latm;pid=1234", "pid=1234");
  same(&st, "pid=1234;aac=lc;bit=0", "pid=1234;bit=0");
  same(&st, "pid=1234;aac=lc+latm", "pid=1234");
  same(&st, "aac=adts", "");
  same(&st, "98.4;deemph=75;aac=lc", "98.4");
  same(&st, "239.1.2.3:1234", "239.1.2.3:1234");
  same(&st, "", "");
  same(&st, NULL, "");
  /* a key that only begins or ends like an option is none; a field without "=" neither */
  same(&st, "aacx=1;xaac=2;aac", "aacx=1;xaac=2;aac");
  /* a stage without options, one built before the field was there, no stage */
  st.options = NULL;
  same(&st, "pid=1;aac=latm", "pid=1;aac=latm");
  memset(&old, 0, sizeof(old));
  old.abi = TVH_DECAP_ABI;
  old.size = offsetof(decap_stage_t, options);
  old.options = "aac";
  same(&old, "pid=1;aac=latm", "pid=1;aac=latm");
  same(NULL, "pid=1;aac=latm", "pid=1;aac=latm");
  if (fails)
    return 1;
  printf("addr-options: ok\n");
  return 0;
}
