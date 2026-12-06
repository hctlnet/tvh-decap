#!/usr/bin/env python3
"""mkgroups.py <out.ts> <pid> <others> <ts groups> <rounds> [frag] - a TS with MPE sections (EN 301 192)
on <pid> with the datagrams of many IPv4 multicast groups, for tests. Each round sends one datagram to
each of <others> groups that carry no TS (239.2.x.y:5000, 64 bytes), then one to each of <ts groups>
groups with seven TS packets each (239.3.0.n:1234). With "frag" the others are one group whose
datagrams come in two fragments, the second of them with other bytes each time."""
import struct, sys
out, pid, others, tsg, rounds = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4]), int(sys.argv[5])
frag = len(sys.argv) > 6 and sys.argv[6] == "frag"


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


def ip(group, ident, flags, payload):
    h = struct.pack(">BBHHHBBH4s4s", 0x45, 0, 20 + len(payload), ident & 0xffff, flags, 16, 17, 0,
                    bytes([10, 0, 0, 1]), bytes(group))
    return h[:10] + struct.pack(">H", csum(h)) + h[12:] + payload


cc = 0


def section(f, group, datagram):
    global cc
    body = bytes([group[3], group[2], 0xc1, 0, 0, group[1] & 0x7f, 0x5e, 0x00, 0x01]) + datagram
    sec = bytes([0x3e]) + struct.pack(">H", 0xb000 | (len(body) + 4)) + body
    sec += struct.pack(">I", crc32(sec))
    data, first = b"\0" + sec, True
    while data:
        chunk, data = data[:184], data[184:]
        f.write(bytes([0x47, (0x40 if first else 0) | (pid >> 8), pid & 0xff, 0x10 | cc]) + chunk.ljust(184, b"\xff"))
        cc, first = (cc + 1) & 15, False


ident = 0
with open(out, "wb") as f:
    for r in range(rounds):
        for k in range(others):
            ident += 1
            if frag:
                # a datagram of 100 bytes of UDP payload in two fragments: 64 bytes, then 44
                g = [239, 2, 0, 1]
                udp = struct.pack(">HHHH", 1234, 5000, 108, 0) + bytes((ident + i) & 0xff for i in range(100))
                section(f, g, ip(g, ident, 0x2000, udp[:64]))
                section(f, g, ip(g, ident, 64 // 8, udp[64:]))
            else:
                g = [239, 2, k >> 8, k & 0xff]
                pay = struct.pack(">I", r).ljust(64, b"\0")
                section(f, g, ip(g, ident, 0x4000, struct.pack(">HHHH", 1234, 5000, 8 + len(pay), 0) + pay))
        for k in range(tsg):
            ident += 1
            g = [239, 3, 0, k + 1]
            pay = b"".join(bytes([0x47, 0x01, 0x00, 0x10 | (i & 15)]).ljust(188, b"\xff") for i in range(7))
            section(f, g, ip(g, ident, 0x4000, struct.pack(">HHHH", 1234, 1234, 8 + len(pay), 0) + pay))
