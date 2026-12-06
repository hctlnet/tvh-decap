#!/usr/bin/env python3
"""mkrtp.py <out.ts> <pid> <group> <port> <n> <jump> - a TS with MPE sections (EN 301 192) on <pid>, for tests:
<n> RTP packets (RFC 2250, payload type 14) to the IPv4 multicast group and port, each with one frame of MPEG-1
Layer II (192 kbit/s, 48 kHz, 576 bytes of silence), their time stamps 24 ms apart (90 kHz) - from packet <jump>
on starting again from 0, under the same SSRC: a sender that started again."""
import struct, sys
out, pid, group, port, n, jump = sys.argv[1], int(sys.argv[2]), sys.argv[3], int(sys.argv[4]), int(sys.argv[5]), int(sys.argv[6])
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


mac = bytes([0x01, 0x00, 0x5e, g[1] & 0x7f, g[2], g[3]])
frame = bytes([0xff, 0xfd, 0xa4, 0x00]).ljust(576, b"\0")
cc = 0
with open(out, "wb") as f:
    for i in range(n):
        ts = (i if i < jump else i - jump) * 2160 + (1000000 if i < jump else 0)
        rtp = struct.pack(">BBHII", 0x80, 14, i & 0xffff, ts & 0xffffffff, 0x12345678) + bytes(4) + frame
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
