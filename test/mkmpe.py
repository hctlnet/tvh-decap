#!/usr/bin/env python3
"""mkmpe.py <out.ts> <pid> <group> <port> <n> [<hex>] - a TS with MPE sections (EN 301 192) on <pid>, for tests:
<n> UDP datagrams to the IPv4 multicast group and port, each 64 bytes - the bytes of <hex> first, then the number
of the datagram (four bytes), then zeros - one section a datagram, each starting a packet. <pid> may be a range
<first>-<last>: the datagrams then go in each PID of it in turn."""
import struct, sys
out, group, port, n = sys.argv[1], sys.argv[3], int(sys.argv[4]), int(sys.argv[5])
first, _, last = sys.argv[2].partition("-")
pids = list(range(int(first), int(last or first) + 1))
head = bytes.fromhex(sys.argv[6]) if len(sys.argv) > 6 else b""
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
cc = {}
with open(out, "wb") as f:
    for i in range(n):
        for pid in pids:
            pay = (head + struct.pack(">I", i)).ljust(64, b"\0")
            udp = struct.pack(">HHHH", 1234, port, 8 + len(pay), 0) + pay
            ip = struct.pack(">BBHHHBBH4s4s", 0x45, 0, 20 + len(udp), i & 0xffff, 0x4000, 16, 17, 0, bytes([10, 0, 0, 1]), g)
            ip = ip[:10] + struct.pack(">H", csum(ip)) + ip[12:] + udp
            body = bytes([mac[5], mac[4], 0xc1, 0, 0, mac[3], mac[2], mac[1], mac[0]]) + ip
            sec = bytes([0x3e]) + struct.pack(">H", 0xb000 | (len(body) + 4)) + body
            sec += struct.pack(">I", crc32(sec))
            data = b"\0" + sec
            first = True
            while data:
                chunk, data = data[:184], data[184:]
                c = cc.get(pid, 0)
                f.write(bytes([0x47, (0x40 if first else 0) | (pid >> 8), pid & 0xff, 0x10 | c]) + chunk.ljust(184, b"\xff"))
                cc[pid] = (c + 1) & 15
                first = False
