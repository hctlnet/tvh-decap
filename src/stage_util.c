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

#include "stage_util.h"

long
decap_addr_num ( const char *address, const char *key )
{
  const size_t k = strlen(key);
  char *end;
  long v;

  if (address == NULL || strncmp(address, key, k) || address[k] != '=')
    return -1;
  v = strtol(address + k + 1, &end, 10);
  return *end == '\0' && end != address + k + 1 && v >= 0 ? v : -1;
}

long
decap_addr_field ( const char *address, const char *key )
{
  const size_t k = strlen(key);
  const char *p = address;
  char *end;
  long v;

  while (p && *p) {
    if (!strncmp(p, key, k) && p[k] == '=') {
      v = strtol(p + k + 1, &end, 10);
      return end != p + k + 1 && (*end == '\0' || *end == ';') && v >= 0 ? v : -1;
    }
    p = strchr(p, ';');
    if (p)
      p++;
  }
  return -1;
}

int
decap_addr_text ( const char *address, const char *key, char *buf, size_t len )
{
  const size_t k = strlen(key);
  const char *p = address;
  size_t n;

  while (p && *p) {
    if (!strncmp(p, key, k) && p[k] == '=') {
      n = strcspn(p + k + 1, ";");
      if (n >= len)
        return 0;
      memcpy(buf, p + k + 1, n);
      buf[n] = '\0';
      return 1;
    }
    p = strchr(p, ';');
    if (p)
      p++;
  }
  return 0;
}

int
decap_addr_stream ( const char *address )
{
  long v;

  if (address == NULL || *address == '\0')
    return -1;
  v = decap_addr_num(address, "stream");
  return v >= 0 && v <= 255 ? (int)v : -2;
}

int
decap_addr_group ( const char *address, uint32_t *addr, uint16_t *port )
{
  unsigned a;
  unsigned b;
  unsigned c;
  unsigned d;
  unsigned p;
  char x;

  if (address == NULL || sscanf(address, "%u.%u.%u.%u:%u%c", &a, &b, &c, &d, &p, &x) != 5 ||
      a > 255 || b > 255 || c > 255 || d > 255 || p > 65535)
    return 0;
  *addr = (a << 24) | (b << 16) | (c << 8) | d;
  *port = (uint16_t)p;
  return 1;
}

void
decap_addr_format ( char *buf, size_t len, uint32_t addr, int port )
{
  if (port < 0)
    snprintf(buf, len, "%u.%u.%u.%u", (addr >> 24) & 0xff, (addr >> 16) & 0xff,
             (addr >> 8) & 0xff, addr & 0xff);
  else
    snprintf(buf, len, "%u.%u.%u.%u:%d", (addr >> 24) & 0xff, (addr >> 16) & 0xff,
             (addr >> 8) & 0xff, addr & 0xff, port);
}

int
decap_pid_in_pids ( long pid, uint16_t *pids, int max )
{
  if (pid < 0 || pid > 0x1fff || max < 1)
    return 0;
  pids[0] = (uint16_t)pid;
  return 1;
}

const uint8_t *
decap_udp_payload ( const uint8_t *d, size_t n, uint32_t addr, uint16_t port, size_t *ulen )
{
  const uint8_t *u;
  size_t ihl;
  size_t tot;

  if (n < 28 || (d[0] >> 4) != 4 || d[9] != 17)
    return NULL;
  ihl = 4 * (size_t)(d[0] & 0x0f);
  if (ihl < 20 || ihl + 8 > n)
    return NULL;
  if ((((uint32_t)d[16] << 24) | ((uint32_t)d[17] << 16) |
       ((uint32_t)d[18] << 8) | d[19]) != addr)
    return NULL;
  /* a fragment: the first one is no whole datagram, a later one has no UDP
   * header */
  if ((d[6] & 0x3f) || d[7])
    return NULL;
  u = d + ihl;
  if ((((uint16_t)u[2] << 8) | u[3]) != port)
    return NULL;
  tot = ((size_t)d[2] << 8) | d[3];
  if (tot < ihl + 8 || tot > n)
    tot = n;
  *ulen = ((size_t)u[4] << 8) | u[5];
  if (*ulen < 8 || ihl + *ulen > tot)
    return NULL;
  *ulen -= 8;
  return u + 8;
}

const uint8_t *
decap_udp_multicast ( const uint8_t *d, size_t n, uint32_t *addr, uint16_t *port, size_t *ulen )
{
  size_t ihl;

  if (n < 28 || (d[0] >> 4) != 4 || d[9] != 17 || (d[16] & 0xf0) != 0xe0)
    return NULL;
  ihl = 4 * (size_t)(d[0] & 0x0f);
  if (ihl < 20 || ihl + 8 > n)
    return NULL;
  *addr = ((uint32_t)d[16] << 24) | ((uint32_t)d[17] << 16) | ((uint32_t)d[18] << 8) | d[19];
  *port = (uint16_t)((d[ihl + 2] << 8) | d[ihl + 3]);
  return decap_udp_payload(d, n, *addr, *port, ulen);
}
