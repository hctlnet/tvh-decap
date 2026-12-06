#!/usr/bin/env python3
"""mkrtpaac.py <out.ts> <pid> <group> <port> <n> <step> [latm] - a TS with MPE sections (EN 301 192) on <pid>, for tests:
<n> RTP packets (payload type 99) to the IPv4 multicast group and port, each one ADTS frame (AAC-LC, 48 kHz,
stereo, 107 bytes), their time stamps <step> apart (1024: the clock is the sampling frequency). Each has the
header extension 0x5685 with three elements, the last the serial data: a piece of it is sent in five packets
in a row. The pieces: a UECP frame for every encoder in two pieces, one for site 2, one for every encoder with
a wrong CRC, the second half of one whose first piece is left out (its number too), one for every encoder.
With "rfc2250" the payload type is 14 and each frame has the header of RFC 2250 (4 zero bytes) before it.
With "latm" the frame is one of an audio sync stream of LATM (107 bytes too), every fourth with a configuration
(AAC-LC, 48 kHz, stereo), the others with that of the frame before."""
import struct, sys
out, pid, group, port, n, step = sys.argv[1], int(sys.argv[2]), sys.argv[3], int(sys.argv[4]), int(sys.argv[5]), int(sys.argv[6])
g = bytes(int(x) for x in group.split("."))


def crc32(d):
    c = 0xffffffff
    for b in d:
        c ^= b << 24
        for _ in range(8):
            c = ((c << 1) ^ 0x04c11db7) & 0xffffffff if c & 0x80000000 else (c << 1) & 0xffffffff
    return c


def csum(h):
    s = sum(struct.unpack(">%dH" % (len(h) // 2), h))
    while s >> 16:
        s = (s & 0xffff) + (s >> 16)
    return ~s & 0xffff


def crc16(d):
    c = 0xffff
    for x in d:
        c = ((c >> 8) | (c << 8)) & 0xffff
        c ^= x
        c ^= (c & 0xff) >> 4
        c ^= (c << 12) & 0xffff
        c ^= ((c & 0xff) << 5) & 0xffff
    return c ^ 0xffff


def uecp(addr, text, bad=False):
    """a RadioText message (MEC 0x0a) as a frame; a byte from 0xfd on is two"""
    msg = bytes([0x0a, 0, 0, len(text) + 1, 5]) + text
    u = struct.pack(">HBB", addr, 0, len(msg)) + msg
    u += struct.pack(">H", crc16(u) ^ (1 if bad else 0))
    return b"\xfe" + b"".join(bytes([0xfd, x - 0xfd]) if x >= 0xfd else bytes([x]) for x in u) + b"\xff"


a = uecp(0, b"FIRST \xfe TEXT")
e = uecp(0, b"NEVER WHOLE")
pieces = [(1, a[:9]), (2, a[9:]), (3, uecp(2 << 6 | 2, b"OTHER SITE")), (4, uecp(0, b"BROKEN", True)),
          (6, e[len(e) // 2:]), (7, uecp(0, b"SECOND TEXT"))]
mac = bytes([0x01, 0x00, 0x5e, g[1] & 0x7f, g[2], g[3]])
flen = 107
latm = len(sys.argv) > 7 and sys.argv[7] == "latm"
# "rfc2250": the payload type 14 of MPEG audio, the header of RFC 2250 (zero) before each ADTS frame
rfc2250 = len(sys.argv) > 7 and sys.argv[7] == "rfc2250"
adts = bytes([0xff, 0xf1, 0x4c, 0x80 | (flen >> 11), (flen >> 3) & 0xff, ((flen & 7) << 5) | 0x1f, 0xfc]).ljust(flen, b"\0")
loas = lambda cfg: (bytes([0x56, 0xe0 | ((flen - 3) >> 8), (flen - 3) & 0xff]) + (bytes([0x20, 0x00, 0x11, 0x90]) if cfg else b"\xff")).ljust(flen, b"\0")
cc = 0
with open(out, "wb") as f:
    for i in range(n):
        num, data = pieces[min(i // 5, len(pieces) - 1)]
        x = struct.pack(">I", 3) + bytes([0, 8]) + bytes(8) + bytes([2, 5]) + bytes(5)
        x += bytes([1, 5 + len(data), num]) + struct.pack(">HH", len(data), 0) + data
        x += bytes(-len(x) % 4)
        rtp = struct.pack(">BBHII", 0x90, 14 if rfc2250 else 99, i & 0xffff, (5000 + i * step) & 0xffffffff, 0x12345678)
        frame = loas(i % 4 == 2) if latm else (bytes(4) + adts if rfc2250 else adts)
        rtp += struct.pack(">HH", 0x5685, len(x) // 4) + x + frame
        udp = struct.pack(">HHHH", 1234, port, 8 + len(rtp), 0) + rtp
        ip = struct.pack(">BBHHHBBH4s4s", 0x45, 0, 20 + len(udp), i & 0xffff, 0x4000, 16, 17, 0, bytes([10, 0, 0, 1]), g)
        ip = ip[:10] + struct.pack(">H", csum(ip)) + ip[12:] + udp
        body = bytes([mac[5], mac[4], 0xc1, 0, 0, mac[3], mac[2], mac[1], mac[0]]) + ip
        sec = bytes([0x3e]) + struct.pack(">H", 0xb000 | (len(body) + 4)) + body
        sec += struct.pack(">I", crc32(sec))
        data, first = b"\0" + sec, True
        while data:
            chunk, data = data[:184], data[184:]
            f.write(bytes([0x47, (0x40 if first else 0) | (pid >> 8), pid & 0xff, 0x10 | cc]) + chunk.ljust(184, b"\xff"))
            cc, first = (cc + 1) & 15, False
