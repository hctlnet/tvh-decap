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

#ifndef DECAP_CRC32_H
#define DECAP_CRC32_H

#include <stddef.h>
#include <stdint.h>

/* the CRC-32 of MPEG-2 over n bytes, going on from crc (0xffffffff at the
 * start; a block with its CRC at the end gives 0). Nothing but libc: a
 * plugin compiles crc32.c in */
uint32_t decap_crc32_mpeg ( uint32_t crc, const uint8_t *d, size_t n );

#endif /* DECAP_CRC32_H */
