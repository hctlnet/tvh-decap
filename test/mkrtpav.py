#!/usr/bin/env python3
"""mkrtpav.py <out.ts> <pid> <group> <port> <seconds> [<again>] - a TS with MPE sections (EN 301 192) on <pid>, for
tests: to the IPv4 multicast group H.264 in RTP (RFC 6184) on <port>, 25 pictures a second, each a NAL unit of its own
behind a parameter set every second, and Opus (RFC 7587, 20 ms, stereo, silence) on <port> + 2, a sender report every
second beside each, on the port after it. From second <again> on the sound is of another source, its time stamps and
numbers from 0: a sender that started again."""
import struct, sys
out, pid, group, port, secs = sys.argv[1], int(sys.argv[2]), sys.argv[3], int(sys.argv[4]), int(sys.argv[5])
again = int(sys.argv[6]) if len(sys.argv) > 6 else secs
g = bytes(int(x) for x in group.split("."))
TABLE = []
for i in range(256):
    c = i << 24
    for _ in range(8):
        c = ((c << 1) ^ 0x04c11db7) & 0xffffffff if c & 0x80000000 else (c << 1) & 0xffffffff
    TABLE.append(c)


def crc32(d):
    c = 0xffffffff
    for b in d:
        c = ((c << 8) & 0xffffffff) ^ TABLE[(c >> 24) ^ b]
    return c


def csum(h):
    s = sum(struct.unpack(">%dH" % (len(h) // 2), h))
    while s >> 16:
        s = (s & 0xffff) + (s >> 16)
    return ~s & 0xffff


mac = bytes([0x01, 0x00, 0x5e, g[1] & 0x7f, g[2], g[3]])
cc = 0


def send(f, to, data):
    global cc
    udp = struct.pack(">HHHH", 1234, to, 8 + len(data), 0) + data
    ip = struct.pack(">BBHHHBBH4s4s", 0x45, 0, 20 + len(udp), 0, 0x4000, 16, 17, 0, bytes([10, 0, 0, 1]), g)
    ip = ip[:10] + struct.pack(">H", csum(ip)) + ip[12:] + udp
    body = bytes([mac[5], mac[4], 0xc1, 0, 0, mac[3], mac[2], mac[1], mac[0]]) + ip
    sec = bytes([0x3e]) + struct.pack(">H", 0xb000 | (len(body) + 4)) + body
    sec += struct.pack(">I", crc32(sec))
    data, first = b"\0" + sec, True
    while data:
        chunk, data = data[:184], data[184:]
        f.write(bytes([0x47, (0x40 if first else 0) | (pid >> 8), pid & 0xff, 0x10 | cc]) + chunk.ljust(184, b"\xff"))
        cc, first = (cc + 1) & 15, False


SPS = bytes.fromhex("6764001facd9405005bb011000000300100000030320f1831960")      # High, 1280x720
vseq = 0
with open(out, "wb") as f:
    for i in range(secs * 50):
        a, ssrc = (i, 0xaaaa) if i < again * 50 else (i - again * 50, 0xcccc)
        ats = (a * 960 + (3000000000 if i < again * 50 else 0)) & 0xffffffff
        vts = 1000000 + i * 1800
        send(f, port + 2, struct.pack(">BBHII", 0x80, 111, a & 0xffff, ats, ssrc) + b"\xfc\xff\xfe")
        if i % 2 == 0:
            if i % 50 == 0:
                send(f, port, struct.pack(">BBHII", 0x80, 96, vseq & 0xffff, vts, 0xbbbb) + SPS)
                vseq += 1
            nal = (b"\x65" if i % 50 == 0 else b"\x41") + bytes([0x55]) * 60
            send(f, port, struct.pack(">BBHII", 0x80, 0x80 | 96, vseq & 0xffff, vts, 0xbbbb) + nal)
            vseq += 1
        if i % 50 == 20:
            sec, frac = 3900000000 + i // 50, (i % 50) * 0x100000000 // 50
            send(f, port + 3, struct.pack(">BBHIIIIII", 0x80, 200, 6, ssrc, sec, frac, ats, 0, 0))
            send(f, port + 1, struct.pack(">BBHIIIIII", 0x80, 200, 6, 0xbbbb, sec, frac, vts, 0, 0))
