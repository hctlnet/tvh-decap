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

#ifndef DECAP_STAGE_UTIL_H
#define DECAP_STAGE_UTIL_H

#include "tvh_decap.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * What the stages share, built-in ones and plugins: reading their
 * addresses, the UDP payload of a multicast group, the clock of the host.
 * Nothing but libc: a plugin compiles this file in.
 */

#define DECAP_STAGE_HEAD(n, t, i, o) \
  .abi = TVH_DECAP_ABI, .size = sizeof(decap_stage_t), .name = n, .title = t, .in = i, .out = o

/* "<key>=<number>" as the whole address; -1: it is not that */
long decap_addr_num ( const char *address, const char *key );

/* the number of <key> in an address of fields "<key>=<number>;...": -1 none */
long decap_addr_field ( const char *address, const char *key );

/* the text of <key> in an address of fields "<key>=<text>;...", up to the
 * next ';', into buf (len bytes with the 0); 1 when it is there and fits */
int decap_addr_text ( const char *address, const char *key, char *buf, size_t len );

/* the stream of a GS address: "" the single one (-1), "stream=<n>"; -2: neither */
int decap_addr_stream ( const char *address );

/* "a.b.c.d:port", an IPv4 group (host byte order) and port; 0: it is not that */
int decap_addr_group ( const char *address, uint32_t *addr, uint16_t *port );

/* an IPv4 address (host byte order) as "a.b.c.d:port", "a.b.c.d" with a
 * port less than 0 */
void decap_addr_format ( char *buf, size_t len, uint32_t addr, int port );

/* in_pids() of a stage at a PID (a number of its address, -1 none): it,
 * when it is one */
int decap_pid_in_pids ( long pid, uint16_t *pids, int max );

/* the UDP payload (*ulen bytes) of an IPv4 packet (n bytes) that is a whole
 * datagram for the group and port; NULL else */
const uint8_t *decap_udp_payload ( const uint8_t *d, size_t n, uint32_t addr,
                                   uint16_t port, size_t *ulen );

/* the UDP payload (*ulen bytes) of an IPv4 packet that is a whole datagram
 * for a multicast group: the group (host byte order) and port; NULL else */
const uint8_t *decap_udp_multicast ( const uint8_t *d, size_t n, uint32_t *addr,
                                     uint16_t *port, size_t *ulen );

/* the clock of the host for rates, 0 when it has none */
static inline int64_t decap_now ( const decap_host_t *h )
{
  return h && h->now_us ? h->now_us(h->ctx) : 0;
}

#endif /* DECAP_STAGE_UTIL_H */
