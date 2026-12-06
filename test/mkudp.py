#!/usr/bin/env python3
"""mkudp.py <out.ts> <pid> <group> <port> header|chance - a TS with MPE sections on <pid>: 16 UDP datagrams to an
IPv4 multicast group, for tests of what tells a TS in UDP.
  header   each is a header of the sender of 12 bytes and seven TS packets: a TS behind a header
  chance   a file of TS packets in pieces of 1024 bytes, each behind 16 other bytes - as FLUTE sends a segment:
           the end of one file (its 45th to 47th piece and the last one, of four packets), then the start of the
           next. A piece starts anywhere in a packet - but for the one after 47 whole ones, which starts with a
           packet: the last piece alone looks like a TS behind a header of 16 bytes"""
import struct, sys
out, pid, group, port, mode = sys.argv[1], int(sys.argv[2]), sys.argv[3], int(sys.argv[4]), sys.argv[5]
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
packet = lambda i: bytes([0x47, 0x01, 0x00, 0x10 | (i & 15)]) + bytes([i & 0xff]) * 184
if mode == "header":
    payloads = [bytes([0xa5]) * 12 + b"".join(packet(7 * n + i) for i in range(7)) for n in range(16)]
else:
    ts = b"".join(packet(i) for i in range(260))            # 47 pieces of 1024 bytes and one of 752
    piece = lambda n: bytes([0x10, 0x10, 0x03, 0x00]) + bytes(8) + struct.pack(">HH", 0, n) + ts[1024 * n:1024 * (n + 1)]
    payloads = [piece(n) for n in (44, 45, 46, 47)] + [piece(n) for n in range(12)]
cc = 0
with open(out, "wb") as f:
    for i, payload in enumerate(payloads):
        udp = struct.pack(">HHHH", 1234, port, 8 + len(payload), 0) + payload
        ip = struct.pack(">BBHHHBBH4s4s", 0x45, 0, 20 + len(udp), i, 0x4000, 16, 17, 0, bytes([10, 0, 0, 1]), g)
        ip = ip[:10] + struct.pack(">H", csum(ip)) + ip[12:] + udp
        body = bytes([mac[5], mac[4], 0xc1, 0, 0, mac[3], mac[2], mac[1], mac[0]]) + ip
        sec = bytes([0x3e]) + struct.pack(">H", 0xb000 | (len(body) + 4)) + body
        sec += struct.pack(">I", crc32(sec))
        data, first = b"\0" + sec, True
        while data:
            chunk, data = data[:184], data[184:]
            f.write(bytes([0x47, (0x40 if first else 0) | (pid >> 8), pid & 0xff, 0x10 | cc]) + chunk.ljust(184, b"\xff"))
            cc, first = (cc + 1) & 15, False
