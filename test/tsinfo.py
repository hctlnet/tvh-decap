#!/usr/bin/env python3
"""tsinfo.py <ts> [what] - what a transport stream made by a stage has, in a line a test compares:
  pids      the packets of each PID
  sdt       the service of its SDT: transport stream, network, service id, provider and name
  eit       its EIT schedule: the sections (by table and number) and the events - start, duration, per language
            name and text, the genre and per language the length of the long text
  pes       per PID the access units (PES packets begun), the first time stamp and whether one starts with an
            H.264 delimiter or an ADTS header
  marks     the first two payload bytes of the packets of PID 0x101 that differ in the first: which segments of
            mknip.py came through, and how many packets of each
A continuity error on a PID is told on a line of its own."""
import sys

d = open(sys.argv[1], "rb").read()
what = sys.argv[2] if len(sys.argv) > 2 else "pids"
pk = [d[i:i + 188] for i in range(0, len(d) - 187, 188)]
bad = [i for i, p in enumerate(pk) if p[0] != 0x47]
if bad:
    print("no sync at packet", bad[0])
pid_of = lambda p: ((p[1] & 0x1f) << 8) | p[2]
last = {}
for p in pk:
    if p[3] & 0x10:
        q = pid_of(p)
        if q in last and ((last[q] + 1) & 15) != (p[3] & 15):
            print("continuity error on PID 0x%x" % q)
        last[q] = p[3] & 15


def payload(p):
    o = 4
    if p[3] & 0x20:
        o += 1 + p[4]
    return p[o:] if p[3] & 0x10 else b""


def sections(pid):
    buf, out = None, []
    for p in pk:
        if pid_of(p) != pid:
            continue
        pl = payload(p)
        if p[1] & 0x40:
            ptr = pl[0]
            if buf is not None:
                buf += pl[1:1 + ptr]
            new = pl[1 + ptr:]
        else:
            new = None
            if buf is not None:
                buf += pl
        for b in ([buf] if new is None else [buf, bytearray(new)]):
            while b is not None and len(b) >= 3 and b[0] != 0xff:
                n = 3 + (((b[1] & 0x0f) << 8) | b[2])
                if len(b) < n:
                    break
                out.append(bytes(b[:n]))
                del b[:n]
        if new is not None:
            buf = b
    return out


def text(b):
    return b[1:].decode("utf-8") if b[:1] == b"\x15" else b.decode("latin1")


if what == "pids":
    c = {}
    for p in pk:
        c[pid_of(p)] = c.get(pid_of(p), 0) + 1
    print(" ".join("0x%x:%d" % (k, c[k]) for k in sorted(c)))
elif what == "sdt":
    for s in sections(0x11)[:1]:
        o = 11
        sid = (s[o] << 8) | s[o + 1]
        dd = s[o + 5:]
        pl, nl = dd[3], dd[4 + dd[3]]
        print("tsid %d onid 0x%x sid %d provider '%s' name '%s'" % ((s[3] << 8) | s[4], (s[8] << 8) | s[9], sid,
              text(dd[4:4 + pl]), text(dd[5 + pl:5 + pl + nl])))
elif what == "eit":
    seen, ev = {}, {}
    for s in sections(0x12):
        key = (s[0], s[6])
        if key in seen:
            continue
        seen[key] = (s[7], s[12], s[13], (s[3] << 8) | s[4], (s[8] << 8) | s[9], (s[10] << 8) | s[11])
        o = 14
        while o < len(s) - 4:
            eid = (s[o] << 8) | s[o + 1]
            mjd = (s[o + 2] << 8) | s[o + 3]
            ll = ((s[o + 10] & 0x0f) << 8) | s[o + 11]
            names, ext, genre = [], {}, ""
            q = o + 12
            while q < o + 12 + ll:
                tag, n = s[q], s[q + 1]
                b = s[q + 2:q + 2 + n]
                if tag == 0x4d:
                    names.append("%s:'%s' '%s'" % (b[:3].decode(), text(b[4:4 + b[3]]), text(b[5 + b[3]:5 + b[3] + b[4 + b[3]]])))
                elif tag == 0x4e:
                    ext[b[1:4].decode()] = ext.get(b[1:4].decode(), b"") + b[6:6 + b[5]][1:]
                elif tag == 0x54:
                    genre = " genre %02x" % b[0]
                q += 2 + n
            ev[(mjd, s[o + 4:o + 7].hex())] = "%d %s+%s %s%s long %s" % (
                mjd, s[o + 4:o + 7].hex(), s[o + 7:o + 10].hex(), " ".join(names), genre,
                " ".join("%s:%d" % (k, len(v.decode("utf-8"))) for k, v in sorted(ext.items())) or "-")
            o += 12 + ll
    k = sorted(seen)
    print("sections %s; last %s seg-last %s last-table %s; ids %s" % (
        " ".join("%x/%d" % x for x in k), sorted(set(seen[x][0] for x in k)), [seen[x][1] for x in k][:4],
        sorted(set("%x" % seen[x][2] for x in k)), sorted(set(seen[x][3:] for x in k))))
    for e in sorted(ev):
        print(ev[e])
elif what == "pes":
    info = {}
    for p in pk:
        q = pid_of(p)
        pl = payload(p)
        if (p[1] & 0x40) and pl[:3] == b"\0\0\1":
            st = info.setdefault(q, [0, None, None])
            st[0] += 1
            if st[1] is None and pl[7] & 0x80:
                b = pl[9:14]
                st[1] = ((b[0] >> 1) & 7) << 30 | b[1] << 22 | (b[2] >> 1) << 15 | b[3] << 7 | b[4] >> 1
                es = pl[9 + pl[8]:]
                st[2] = "h264" if es[:6] == b"\0\0\0\1\x09\xf0" else "adts" if es[:2] == b"\xff\xf1" else es[:6].hex()
    print("; ".join("0x%x: %d units, first pts %s, %s" % (q, v[0], v[1], v[2]) for q, v in sorted(info.items())))
elif what == "marks":
    c = {}
    for p in pk:
        if pid_of(p) == 0x101:
            c[p[4]] = c.get(p[4], 0) + 1
    print(" ".join("%d:%d" % (k, c[k]) for k in sorted(c)))
