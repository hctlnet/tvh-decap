#!/usr/bin/env python3
"""mksap.py <out.ts> <pid> - a TS with MPE sections (EN 301 192) on <pid>, for tests: session announcements (SAP
with a description in SDP) to 224.2.127.254:9875, as a sender of radio feeds has them beside its streams:
  1  "First" at 239.1.2.6:5006, in PID 500, with an information line "Radio One"
  2  the same again
  3  a session without an information line at 239.1.2.7:5007, in PID 501: "Second é"
  4  one without the PID of its stream
  5  a deletion of a session with all of it
  6  one for 239.1.2.6:5006 in PID 500 again, now "Radio Uno", with the type of the payload left out
  7  one with two streams
  8  one at 239.1.2.11:5011 in PID 504 whose information line is its session name: "Same"
  9  one at 239.1.2.12:5012 in PID 505 with a session name and an information line of 40 characters each
 10  a datagram to that port that is no announcement"""
import struct, sys
out, pid = sys.argv[1], int(sys.argv[2])
g = bytes([224, 2, 127, 254])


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


def sdp(name, info, group, port, xpid, media=1):
    s = "v=0\r\no=- 1 1 IN IP4 10.0.0.1\r\ns=%s\r\n" % name
    if info:
        s += "i=%s\r\n" % info
    s += "t=0 0\r\n"
    if xpid:
        s += "a=X-PID:%d\r\n" % xpid
    s += "m=audio %d RTP/AVP 97\r\nc=IN IP4 %s\r\na=rtpmap:97 MP4A-LATM/48000/2\r\n" % (port, group) * media
    return s.encode()


def sap(body, flags=0x20, typ=True):
    return bytes([flags, 0]) + struct.pack(">H", 7) + bytes([10, 0, 0, 1]) + (b"application/sdp\0" if typ else b"") + body


msgs = [sap(sdp("First", "Radio One", "239.1.2.6", 5006, 500)),
        sap(sdp("First", "Radio One", "239.1.2.6", 5006, 500)),
        sap(sdp("Second é", None, "239.1.2.7", 5007, 501)),
        sap(sdp("Nowhere", None, "239.1.2.8", 5008, 0)),
        sap(sdp("Gone", None, "239.1.2.9", 5009, 502), flags=0x24),
        sap(sdp("First", "Radio Uno", "239.1.2.6", 5006, 500), typ=False),
        sap(sdp("Two", None, "239.1.2.10", 5010, 503, media=2)),
        sap(sdp("Same", "Same", "239.1.2.11", 5011, 504)),
        sap(sdp("S" * 40, "I" * 40, "239.1.2.12", 5012, 505)),
        b"no announcement at all"]
mac = bytes([0x01, 0x00, 0x5e, g[1] & 0x7f, g[2], g[3]])
cc = 0
with open(out, "wb") as f:
    for i, m in enumerate(msgs):
        m = m if isinstance(m, bytes) else m
        udp = struct.pack(">HHHH", 9875, 9875, 8 + len(m), 0) + m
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
