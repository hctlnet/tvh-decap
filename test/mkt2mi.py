#!/usr/bin/env python3
"""mkt2mi.py <out.ts> <inner.ts> <pid> <plp> <matype-1, hex> <n> [mix] - a TS with T2-MI (TS 102 773) on
<pid>, for tests: <n> TS packets (PID 0x100, their number in the payload) written to <inner.ts>, and the
same in the BBFrames (normal mode, user packets of 188 bytes, each with the CRC-8 of the one before in place
of its sync byte) of PLP <plp> with that MATYPE-1, a frame in each T2-MI packet, each packet starting a TS
packet of <pid>. No L1 signalling: only the frames say what the signal is. With "mix" a packet of a second
T2-MI stream (t2mi_stream_id 1, its own count, the same PLP, TS packets of PID 0x200) follows each."""
import struct, sys
out, inner, pid, plp, matype, n = sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4]), int(sys.argv[5], 16), int(sys.argv[6])
mix = len(sys.argv) > 7 and sys.argv[7] == "mix"
DFL = 1500


def crc8(d):
    c = 0
    for b in d:
        c ^= b
        for _ in range(8):
            c = ((c << 1) ^ 0xd5) & 0xff if c & 0x80 else (c << 1) & 0xff
    return c


def crc32(d):
    c = 0xffffffff
    for b in d:
        c ^= b << 24
        for _ in range(8):
            c = ((c << 1) ^ 0x04c11db7) & 0xffffffff if c & 0x80000000 else (c << 1) & 0xffffffff
    return c


def user_packets(ts):
    # the user packets one after the other: the CRC-8 of the packet before, then 187 bytes
    ups, prev = bytearray(), b""
    for p in ts:
        ups += bytes([crc8(prev) if prev else 0]) + p[1:]
        prev = p[1:]
    return ups


ts = [bytes([0x47, 0x01, 0x00, 0x10 | (i & 15)]) + struct.pack(">I", i).ljust(184, b"\xff") for i in range(n)]
open(inner, "wb").write(b"".join(ts))
streams = [user_packets(ts)]
if mix:
    streams.append(user_packets([bytes([0x47, 0x02, 0x00, 0x10 | (i & 15)]) + bytes(184) for i in range(n)]))
cc, count, pos = 0, [0, 0], 0


def t2mi_packet(f, sid, ups, pos):
    global cc
    data = bytes(ups[pos:pos + DFL])
    syncd = (188 - pos % 188) % 188
    h = bytes([matype, plp if not matype & 0x20 else 0]) + struct.pack(">HHBH", 188 * 8, len(data) * 8, 0x47, syncd * 8)
    frame = h + bytes([crc8(h)]) + data
    pay = bytes([0, plp, 0]) + frame
    pkt = bytes([0x00, count[sid], 0, sid]) + struct.pack(">H", 8 * len(pay)) + pay
    pkt += struct.pack(">I", crc32(pkt))
    count[sid] = (count[sid] + 1) & 0xff
    data, first = b"\0" + pkt, True
    while data:
        chunk, data = data[:184], data[184:]
        f.write(bytes([0x47, (0x40 if first else 0) | (pid >> 8), pid & 0xff, 0x10 | cc]) + chunk.ljust(184, b"\xff"))
        cc, first = (cc + 1) & 15, False


with open(out, "wb") as f:
    while pos < len(streams[0]):
        for sid, ups in enumerate(streams):
            t2mi_packet(f, sid, ups, pos)
        pos += DFL
