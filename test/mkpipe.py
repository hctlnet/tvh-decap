#!/usr/bin/env python3
"""mkpipe.py <inner.ts> <carrier.ts> <pid> <out.ts> [<n>] - a TS piped in a PID (data
piping, EN 301 192), for tests: the bytes of the inner TS as the payload of packets of
<pid>, five of them after every packet of the carrier TS (whose own packets of that PID
are left out). With <n> every n-th packet of the PID is dropped: a lossy capture."""
import sys
inner = open(sys.argv[1], "rb").read(); carrier = open(sys.argv[2], "rb").read()
pid = int(sys.argv[3]); drop = int(sys.argv[5]) if len(sys.argv) > 5 else 0
out = open(sys.argv[4], "wb"); cc = 0; pos = 0; n = 0; k = 0
for o in range(0, len(carrier) - 187, 188):
    p = carrier[o:o + 188]
    if p[0] != 0x47 or (((p[1] & 0x1f) << 8) | p[2]) == pid: continue
    out.write(p)
    for _ in range(5):
        if pos + 184 > len(inner): break
        n += 1
        if not (drop and n % drop == 0):
            out.write(bytes([0x47, pid >> 8, pid & 0xff, 0x10 | cc]) + inner[pos:pos + 184]); k += 1
        cc = (cc + 1) & 15; pos += 184
    if pos + 184 > len(inner): break
print("%d packets of PID %d written (%d left out), %d bytes of the inner TS" % (k, pid, n - k, pos))
