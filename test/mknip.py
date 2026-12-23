#!/usr/bin/env python3
"""mknip.py <out.ts> <pid> [lose] [lose-both] [late] [stall] [restart [reuse [prompt]]] [renumber] [count] [subdir] [same-audio] [same-segments] [jump] [empty-run] [usd [usd-two]] [dash | dash-both] [dash-time | dash-restart | dash-back | dash-long | dash-late] [reps=<n>] [cenc] [dash-first] [nif] [logo=<file>] [split [no-length] [room] [oversize]] - a TS with MPE sections on <pid> that carry a small DVB-NIP
stream (ETSI TS 103 876), for tests: files sent with FLUTE (RFC 6726, no FEC code) to multicast groups.

  224.0.23.14:3937   the announcement: a DVB-I service list of three services, the service information file (with
                     a note on the manifests of One and Two) and the manifest of the content guide; with "nif"
                     the network information file too (two NIP streams of the network - MPE in a service of a
                     TS, GSE in an input stream - and one of another network)
  225.0.0.1:5001     service "One": HLS with segments of a transport stream (tsid 7, service 3), eight of them
                     come; each has a packet on the PIDs of SDT and EIT, which a receiver leaves out
  225.0.0.1:5002     service "Two": HLS with MP4 fragments, video (H.264) and audio (AAC) in segments of their
                     own, three of each; the initialisation segments come in the same session. The service
                     list names another manifest for it: it has no name but the note, and no guide
  225.0.0.1:5003     service "Three": as One, its segments encrypted (EXT-X-KEY)
  225.0.0.2:5004     the logo of One (a PNG, or logo=<file>)
  225.0.0.2:5005     the content guide, TV-Anytime: three events of One over two days from today (one programme in two
                     languages, the French title in character references, genres of the scheme of DVB), one whose time is none and one whose programme
                     is not described; one of Two, which the list does not lead to - in symbols of 64 bytes, and sent
                     before the services start

A table lists a file before its symbols come, a media playlist a segment when it came whole - as the real
streams do it. "lose" leaves out one symbol of the fourth segment of the variant of One that is taken (the other
variant has it: it stands in), "lose-both" one of that segment in both variants; "late" holds a symbol of that
segment (of the variant taken) back until some 91000 other datagrams went by, as a carousel sends it again; "stall" sends neither the fourth
and fifth segment of the variant taken nor its playlist while they are due (the other variant goes on); "restart"
begins the presentation of One anew before its sixth segment (numbers from 1 again, other files - with "reuse" the
names of the first ones again; with "prompt" as well its media playlists come once more right behind each segment
from then on and list it, so that it goes out before a table lists the next one); "renumber"
numbers the tables of One from the first again before its sixth segment, as a sender does that started anew.
"jump" numbers the segments of One from the sixth on 2^40 higher (a sender whose numbers went far ahead).
"count": the other variant of One (320x180) numbers its segments 5000 higher than the one taken, at the same times
(variants need not count alike).
"empty-run": the second video segment of Two is a run of 2^32 - 1 samples that have no size (neither their own
nor one by default).
"subdir" puts the segments of Two and their initialisation each in a directory of their own beside its media
playlists ("v/v-1.m4s", "v/init.mp4"), as SES does it on 19.2E. "same-audio" names the media playlist of the
video of Two as the address of its audio rendition too, "same-segments" lists the segments of its video in the
playlist of its audio.

"dash-time" (with "dash") names the segments by their time ($Time$), 25000 a second for the video and 48000 for the
audio; "dash-restart" begins their numbers from 1 again before the sixth of eight, "dash-back" numbers them from 101
and then goes on from 51 - numbers it never used. "reps=<n>" (with "dash-both") has the MPD name n representations of
the video, whose segments come; "cenc" encrypts the video of the MPD (it says so; the bytes are the same);
"dash-first" sends the MPD of Two, then its segments, then the playlists of HLS.
"dash-long" (with "dash") sends 70 segments of Two before everything else, and the eight segments that follow are
numbered from 71; from then on every table of Two lists all video segments sent so far again, ahead of its own files:
more segments than a receiver keeps in its list. "dash-late" (with "dash") sends nothing of the fourth to seventh
segment when they are due; they come together with the eighth, in a table that lists the eighth first.

"dash" sends Two as MPEG-DASH instead: its MPD (http://dvb.gw/b/manifest.mpd, a representation "v" of the video and "a"
of the audio, segment templates with $RepresentationID$ and $Number$: "v/v-1.m4s", "v/vinit.mp4") and the
segments, no playlist; the service list names the MPD for Two. "dash-both" sends Two as both, HLS and DASH, the
same segments (as SES does it on 19.2E).

"usd" takes the note on the manifest of Two out of the service information and sends the service descriptions of 3GPP
to 225.0.0.2:5006, which have a name for it (in two languages), and another name for One. "usd-two" (with "usd") sends
a second file of that kind behind it, which describes a service that is not in the stream.

"split" is another stream, as another sender makes it:

  224.0.23.14:3937   the announcement: two service lists of a service each, which name the manifest as the text of
                     the delivery parameters and the guide by nothing but their identifier; the service
                     information; a manifest of the content guide that names the directory of its documents
  226.0.0.1:6000     the master playlist of "Four" - and nothing else
  226.0.0.1:6003     its media playlist and its segments
  226.0.0.2:6100     the master playlist of "Five", which first comes when its third segment does
  226.0.0.2:6103     its media playlist and its segments
  226.0.0.3:6300     the content guide: a document in that directory, sent with a gzip content encoding

Its packets have a TOI of 48 bits, its tables say neither the length of a symbol nor the code - every packet
of a file does (EXT_FTI) -, and a file goes in source blocks of at most three symbols of 200 bytes (RFC 5052,
9.1). "no-length" leaves the length of the packed guide out of its table (its packets say it). "room" lists three large segments of Four beside its fifth one (40, 48 and 48 MB, the first listed first)
and sends one packet of each, the first one last: there is not room for all three at once. "oversize" lists beside the
fifth segment of Four a segment of 40 MB and a packed playlist whose table does not say its length, and sends the first
symbol of the fifth segment, a packet of the large one, a packet of the playlist that says it has 60 MB (larger than a
playlist may be, and than there is room for beside the others), then the rest of the fifth segment."""
import base64, datetime, gzip, hashlib, struct, sys

out, pid = sys.argv[1], int(sys.argv[2])
lose = "lose" in sys.argv[3:]
lose_both = "lose-both" in sys.argv[3:]
late = "late" in sys.argv[3:]
stall = "stall" in sys.argv[3:]
restart = "restart" in sys.argv[3:]
renumber = "renumber" in sys.argv[3:]
subdir = "subdir" in sys.argv[3:]
dash = "dash" in sys.argv[3:]
dash_both = "dash-both" in sys.argv[3:]
logo = bytes.fromhex("89504e470d0a1a0a0000000d49484452000000400000002008060000001234") + bytes(range(64))
for a in sys.argv[3:]:
    if a.startswith("logo="):
        logo = open(a[5:], "rb").read()


def today(xml):
    """the days of a guide (2026-12-01 and after) moved to today, UTC: a schedule starts with the day that is today"""
    d0 = datetime.datetime.now(datetime.timezone.utc).date()
    for k in (2, 1, 0):
        xml = xml.replace(b"2026-12-0%d" % (k + 1), (d0 + datetime.timedelta(days=k)).isoformat().encode())
    return xml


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


ts_out = open(out, "wb")
cc = 0
ident = 0


def datagram(group, port, payload):
    """a UDP datagram to a group as an MPE section in packets of the PID"""
    global cc, ident
    g = bytes(int(x) for x in group.split("."))
    mac = bytes([0x01, 0x00, 0x5e, g[1] & 0x7f, g[2], g[3]])
    udp = struct.pack(">HHHH", 1234, port, 8 + len(payload), 0) + payload
    ip = struct.pack(">BBHHHBBH4s4s", 0x45, 0, 20 + len(udp), ident & 0xffff, 0x4000, 16, 17, 0, bytes([10, 0, 0, 1]), g)
    ident += 1
    ip = ip[:10] + struct.pack(">H", csum(ip)) + ip[12:] + udp
    body = bytes([mac[5], mac[4], 0xc1, 0, 0, mac[3], mac[2], mac[1], mac[0]]) + ip
    sec = bytes([0x3e]) + struct.pack(">H", 0xb000 | (len(body) + 4)) + body
    sec += struct.pack(">I", crc32(sec))
    data, first = b"\0" + sec, True
    while data:
        chunk, data = data[:184], data[184:]
        ts_out.write(bytes([0x47, (0x40 if first else 0) | (pid >> 8), pid & 0xff, 0x10 | cc]) + chunk.ljust(184, b"\xff"))
        cc, first = (cc + 1) & 15, False


class Session:
    """a FLUTE session: files are listed by an instance of its table, then sent. split: the other form - a TOI
    of 48 bits, tables that leave what a file is cut into to its packets, source blocks of at most block
    symbols"""

    def __init__(self, group, port, symbol=1024, split=False, block=65535):
        self.group, self.port, self.tsi, self.symbol = group, port, port & 0xffff, symbol
        self.split, self.block = split, block
        self.toi, self.inst = 100, 0
        self.listed = {}        # the File element of each file a table listed, by its location

    def lct(self, toi, ext, sbn, esi, data):
        if self.split:
            head = struct.pack(">BBBBIH", 0x10, 0x30, (16 + len(ext)) // 4, 0, 0, self.tsi) + toi.to_bytes(6, "big")
        else:
            head = struct.pack(">BBBBIHH", 0x10, 0x10, (12 + len(ext)) // 4, 0, 0, self.tsi, toi)
        datagram(self.group, self.port, head + ext + struct.pack(">HH", sbn, esi) + data)

    def table(self, files, no_length=(), again=(), order=None):
        """files: (location, type, data), or (location, type, data, sent) when the bytes sent are the data
        with a gzip content encoding - such a file in no_length (its location) without a Transfer-Length;
        again: locations of files of earlier tables that this table lists once more, ahead of its own;
        order: the order in which the table lists the files (their indices; the TOIs are assigned in the
        order of files); returns their TOIs"""
        x = '<?xml version="1.0" encoding="UTF-8"?><FDT-Instance Expires="4000000000" xmlns="urn:IETF:metadata:2005:FLUTE:FDT">'
        x += "".join(self.listed[loc] for loc in again)
        tois = []
        listed = []
        for f in files:
            loc, typ, data, sent = f[0], f[1], f[2], f[-1]
            self.toi += 1
            tois.append(self.toi)
            e = '<File Content-Length="%d" Content-Location="%s" Content-MD5="%s" Content-Type="%s" TOI="%d"' % (
                len(data), loc, base64.b64encode(hashlib.md5(sent).digest()).decode(), typ, self.toi)
            if len(f) > 3:
                e += ' Content-Encoding="gzip"' + ('' if "no-length" in sys.argv[3:] or loc in no_length else
                                                   ' Transfer-Length="%d"' % len(sent))
            elif not self.split:
                e += ' Transfer-Length="%d"' % len(data)
            if not self.split:
                e += (' FEC-OTI-Encoding-Symbol-Length="%d" FEC-OTI-FEC-Encoding-ID="0" '
                      'FEC-OTI-Maximum-Source-Block-Length="65535"' % self.symbol)
            listed.append(e + '/>')
            self.listed[loc] = e + '/>'
        x += "".join(listed[i] for i in (order if order is not None else range(len(listed))))
        x = (x + "</FDT-Instance>").encode()
        self.inst += 1
        for i in range(0, len(x), 1024):
            ext = struct.pack(">I", 0xc0100000 | self.inst) + struct.pack(">BBHIHHI", 64, 4, 0, len(x), 0, 1024, 0xffff)
            self.lct(0, ext, 0, i // 1024, x[i:i + 1024])
        return tois

    def data(self, toi, data, skip=None, part=None):
        """the symbols of a file, in source blocks as RFC 5052 (9.1) cuts it: the first ones the larger (part:
        those of these numbers only)"""
        total = -(-len(data) // self.symbol)
        blocks = -(-total // self.block)
        ext = struct.pack(">BBHIHHI", 64, 4, 0, len(data), 0, self.symbol, self.block) if self.split else b""
        i = 0
        for sbn in range(blocks):
            for esi in range(-(-total // blocks) if sbn < total % blocks else total // blocks):
                if (skip is None or i != skip) and (part is None or i in part):
                    self.lct(toi, ext, sbn, esi, data[i * self.symbol:(i + 1) * self.symbol])
                i += 1

    def send(self, files, **how):
        for toi, f in zip(self.table(files, **how), files):
            self.data(toi, f[-1])


# --- what the services send -------------------------------------------------------------------------------

def psi(table_id, ext, body):
    sec = bytes([table_id]) + struct.pack(">H", 0xb000 | (len(body) + 9)) + struct.pack(">HBBB", ext, 0xc1, 0, 0) + body
    return sec + struct.pack(">I", crc32(sec))


def ts_packet(p, payload, start=False, counter=0):
    return bytes([0x47, (0x40 if start else 0) | (p >> 8), p & 0xff, 0x10 | (counter & 15)]) + payload.ljust(184, b"\xff")


def ts_segment(number, packets=40):
    """PAT (tsid 7, service 3), PMT, a packet each on the PIDs of SDT and EIT, a PES packet with a time stamp on
    the PID 0x102, then packets of the PID 0x101 that say which segment they are of and count"""
    seg = ts_packet(0, b"\0" + psi(0, 7, struct.pack(">HH", 3, 0xe100)), True, number)
    seg += ts_packet(0x100, b"\0" + psi(2, 3, struct.pack(">HH", 0xe101, 0xf000) + bytes([0x1b]) + struct.pack(">HH", 0xe101, 0xf000)), True, number)
    seg += ts_packet(0x11, b"\0" + b"\xff" * 20, True, number) + ts_packet(0x12, b"\0" + b"\xff" * 20, True, number)
    # (a PES packet with the time the segment starts at - a second each, the same in every variant)
    pts = number * 90000
    seg += ts_packet(0x102, bytes([0, 0, 1, 0xe0, 0, 0, 0x80, 0x80, 5, 0x21 | ((pts >> 29) & 0x0e), (pts >> 22) & 0xff,
                                   0x01 | ((pts >> 14) & 0xfe), (pts >> 7) & 0xff, 0x01 | ((pts << 1) & 0xfe)]), True, number)
    for i in range(packets):
        seg += ts_packet(0x101, bytes([number, i]) + b"\x55" * 182, False, number * packets + i)
    return seg


def box(kind, body):
    return struct.pack(">I", 8 + len(body)) + kind + body


def mp4_init(video):
    if video:
        sps, pps = bytes([0x67, 0x42, 0xc0, 0x1e, 0xaa]), bytes([0x68, 0xce, 0x3c, 0x80])
        avcc = box(b"avcC", bytes([1, 0x42, 0xc0, 0x1e, 0xff, 0xe1]) + struct.pack(">H", len(sps)) + sps +
                   bytes([1]) + struct.pack(">H", len(pps)) + pps)
        entry = box(b"avc1", bytes(24) + struct.pack(">HH", 640, 360) + bytes(50) + avcc)
        scale = 25000
    else:
        esds = box(b"esds", bytes(4) + bytes([0x03, 25, 0, 1, 0, 0x04, 17, 0x40, 0x15]) + bytes(11) +
                   bytes([0x05, 2, 0x11, 0x90, 0x06, 1, 2]))
        entry = box(b"mp4a", bytes(28) + esds)
        scale = 48000
    stbl = box(b"stbl", box(b"stsd", struct.pack(">II", 0, 1) + entry))
    mdia = box(b"mdia", box(b"mdhd", struct.pack(">IIIII", 0, 0, 0, scale, 0) + bytes(4)) + box(b"minf", stbl))
    trak = box(b"trak", box(b"tkhd", struct.pack(">IIII", 0, 0, 0, 1) + bytes(68)) + mdia)
    return box(b"ftyp", b"iso6" + bytes(4)) + box(b"moov", trak + box(b"mvex", box(b"trex", struct.pack(">IIIIII", 0, 1, 1, 0, 0, 0))))


def mp4_segment(video, number):
    """a fragment of one second: 25 pictures, the first one to start at, or 47 frames of audio (the last one
    of the second is in the next)"""
    samples = []
    if video:
        for i in range(25):
            nal = bytes([0x65 if i == 0 else 0x41, number, i]) + b"\xaa" * 60
            samples.append((1000, struct.pack(">I", len(nal)) + nal, 0x02000000 if i == 0 else 0x01010000))
        base = number * 25000
    else:
        for i in range(47):
            samples.append((1024, bytes([0x21, number, i]) + b"\xbb" * 40, 0x02000000))
        base = number * 47 * 1024
    mdat = b"".join(s[1] for s in samples)
    empty = video and number == 2 and "empty-run" in sys.argv[3:]
    trun_len = 8 + 8 + 4 + (0 if empty else 12 * len(samples))
    tfhd = box(b"tfhd", struct.pack(">II", 0x020000, 1))
    tfdt = box(b"tfdt", struct.pack(">IQ", 0x01000000, base))
    moof_len = 8 + 16 + 8 + len(tfhd) + len(tfdt) + trun_len
    if empty:
        trun = box(b"trun", struct.pack(">IIi", 0x000001, 0xffffffff, moof_len + 8))
    else:
        trun = box(b"trun", struct.pack(">IIi", 0x000701, len(samples), moof_len + 8) +
                   b"".join(struct.pack(">III", d, len(s), f) for d, s, f in samples))
    return box(b"moof", box(b"mfhd", struct.pack(">II", 0, number)) + box(b"traf", tfhd + tfdt + trun)) + box(b"mdat", mdat)


def media(first, count, name, extra="", init=None):
    m = "#EXTM3U\n#EXT-X-VERSION:6\n#EXT-X-TARGETDURATION:1\n#EXT-X-MEDIA-SEQUENCE:%d\n" % first
    if init:
        m += '#EXT-X-MAP:URI="%s"\n' % init
    m += extra
    for i in range(first, first + count):
        m += "#EXTINF:1.000,\n" + name % i + "\n"
    return m.encode()


M3U = "application/vnd.apple.mpegurl"
DASHT = "application/dash+xml"
TS = "video/mp2t"
MP4 = "video/mp4"

# --- "split": the stream of another sender -------------------------------------------------------------------

if "split" in sys.argv[3:]:
    def one_list(uid, name, manifest):
        return ('<?xml version="1.0" encoding="UTF-8"?><ServiceList xmlns="urn:dvb:metadata:servicediscovery:2024" version="1">'
                '<Name>%s list</Name><ProviderName>Test</ProviderName><Service version="1">'
                '<UniqueIdentifier>%s</UniqueIdentifier><ServiceInstance priority="1">'
                '<IdentifierBasedDeliveryParameters contentType="%s">%s</IdentifierBasedDeliveryParameters>'
                '</ServiceInstance><ServiceName>%s</ServiceName><ProviderName>Split &amp; Co</ProviderName>'
                '<ContentGuideSourceRef>cg</ContentGuideSourceRef></Service></ServiceList>' % (name, uid, M3U, manifest, name)).encode()

    def one_event(crid, title, start):
        return ('<ProgramInformation programId="%s"><BasicDescription><Title type="main">%s</Title>'
                '<Synopsis length="medium">About %s.</Synopsis><Genre href="urn:tva:metadata:cs:ContentCS:2011:3.1" type="main"/>'
                '</BasicDescription></ProgramInformation>' % (crid, title, title),
                '<ScheduleEvent><Program crid="%s"/><PublishedStartTime>%s</PublishedStartTime>'
                '<PublishedDuration>PT30M</PublishedDuration></ScheduleEvent>' % (crid, start))

    lists = [("http://dvb.gw/x/main.xml", "application/vnd.dvb.dvbisl+xml", one_list("tag:test,2026:live:S4", "Four", "http://dvb.gw/p/four.m3u8")),
             ("http://dvb.gw/x/second.xml", "application/vnd.dvb.dvbisl+xml", one_list("tag:test,2026:live:S5", "Five", "http://dvb.gw/q/five.m3u8"))]
    sif = ('<?xml version="1.0" encoding="UTF-8"?><ServiceInformationFile xmlns="urn:dvb:metadata:nativeip:2023">'
           '<BroadcastMediaStream><NIPNetworkID>2</NIPNetworkID><BroadcastMedia><URI>http://dvb.gw/x/main.xml</URI>'
           '<URI>http://dvb.gw/x/second.xml</URI></BroadcastMedia></BroadcastMediaStream></ServiceInformationFile>').encode()
    cgm = ('<?xml version="1.0" encoding="UTF-8"?><NIPContentGuideManifest xmlns="urn:dvb:metadata:nativeip:2024">'
           '<GuideSchedule><GuideSession><TagRef dataSegmentation="CoreSet">http://dvb.gw/cg</TagRef>'
           '</GuideSession></GuideSchedule></NIPContentGuideManifest>').encode()
    ev = [one_event("crid://split/1", "Morning", "2026-12-01T06:00:00Z"), one_event("crid://split/2", "Noon", "2026-12-01T12:00:00Z"),
          one_event("crid://split/3", "Night", "2026-12-01T22:00:00Z")]
    cg = today(('<?xml version="1.0" encoding="UTF-8"?><TVAMain xmlns="urn:tva:metadata:2024"><ProgramDescription><ProgramInformationTable>' +
          "".join(e[0] for e in ev) + '</ProgramInformationTable><ProgramLocationTable>'
          '<Schedule serviceIDRef="tag:test,2026:live:S4" start="2026-12-01T00:00:00Z" end="2026-12-02T00:00:00Z">' + ev[0][1] + ev[1][1] +
          '</Schedule><Schedule serviceIDRef="tag:test,2026:live:S5" start="2026-12-01T00:00:00Z" end="2026-12-02T00:00:00Z">' + ev[2][1] +
          '</Schedule></ProgramLocationTable></ProgramDescription></TVAMain>').encode())
    new = lambda group, port: Session(group, port, symbol=200, split=True, block=3)
    ann, gd = new("224.0.23.14", 3937), new("226.0.0.3", 6300)
    m4, s4, m5, s5 = new("226.0.0.1", 6000), new("226.0.0.1", 6003), new("226.0.0.2", 6100), new("226.0.0.2", 6103)
    announce = lists + [("urn:dvb:metadata:nativeip:ServiceInformationFile", "application/xml+dvb-nip-sif", sif),
                        ("urn:dvb:metadata:nativeip:ContentGuide", "application/xml+dvb-nip-cgm", cgm)]
    master = '#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=2000000,RESOLUTION=1280x720\n%s/media.m3u8\n'
    for n in range(1, 10):
        ann.send(announce)
        gd.send([("http://dvb.gw/cg/tva_schedule_20261201_CoreSet.xml", "application/xml+dvb-nip-cg", cg, gzip.compress(cg, mtime=0))])
        m4.send([("http://dvb.gw/p/four.m3u8", M3U, (master % "four").encode())])
        if n >= 3:
            m5.send([("http://dvb.gw/q/five.m3u8", M3U, (master % "five").encode())])
        for s, base in ((s4, "http://dvb.gw/p/four/"), (s5, "http://dvb.gw/q/five/")):
            files = [(base + "media.m3u8", M3U, media(max(n - 2, 0), 2 if n > 1 else 1, "seg%d.ts"))]
            if n < 9:
                files.append((base + "seg%d.ts" % n, TS, ts_segment(n)))
            if "oversize" in sys.argv[3:] and n == 5 and s is s4:
                seg, big = files[1][2], bytes(40 << 20)
                pl = b"#EXTM3U\n"
                extra = (base + "extra.m3u8", M3U, pl, gzip.compress(pl, mtime=0))
                tois = s.table(files + [(base + "big.ts", TS, big), extra], no_length=(extra[0],))
                fti = lambda length: struct.pack(">BBHIHHI", 64, 4, 0, length, 0, s.symbol, s.block)
                s.data(tois[0], files[0][2])
                s.data(tois[1], seg, part=range(1))
                s.lct(tois[2], fti(len(big)), 0, 0, big[:s.symbol])
                # (what it holds does not matter: it never comes whole)
                s.lct(tois[3], fti(60 << 20), 0, 0, bytes(s.symbol))
                s.data(tois[1], seg, part=range(1, len(seg)))
            else:
                s.send(files)
            # (files whose bytes are not all there at once: the one listed first takes its shape last)
            if "room" in sys.argv[3:] and n == 5 and s is s4:
                big = [(base + "big%d.ts" % i, TS, bytes(size << 20)) for i, size in enumerate((40, 48, 48))]
                tois = s.table(big)
                for toi, f in list(zip(tois, big))[1:] + [(tois[0], big[0])]:
                    s.lct(toi, struct.pack(">BBHIHHI", 64, 4, 0, len(f[2]), 0, s.symbol, s.block), 0, 0, f[2][:s.symbol])
    ts_out.close()
    sys.exit(0)

# --- the announcement, the logo and the guide: before the services start ------------------------------------

def service(uid, name, manifest, guide, logo_url=None):
    s = '<Service version="1"><UniqueIdentifier>%s</UniqueIdentifier>' % uid
    s += ('<ServiceInstance priority="1"><OtherDeliveryParameters><UriBasedLocation contentType="%s">'
          '<URI>%s</URI></UriBasedLocation></OtherDeliveryParameters></ServiceInstance>' %
          (DASHT if manifest.endswith(".mpd") else M3U, manifest))
    s += '<ServiceName xml:lang="fr">%s (fr)</ServiceName><ServiceName xml:lang="en">%s</ServiceName>' % (name, name)
    s += '<ProviderName>Test &amp; Co</ProviderName>'
    if logo_url:
        s += ('<RelatedMaterial><HowRelated href="urn:dvb:metadata:cs:HowRelatedCS:2021:1001.2"/><MediaLocator>'
              '<MediaUri contentType="image/png">%s</MediaUri></MediaLocator></RelatedMaterial>' % logo_url)
    return s + '<ContentGuideServiceRef>%s</ContentGuideServiceRef></Service>' % guide


service_list = ('<?xml version="1.0" encoding="UTF-8"?><ServiceList xmlns="urn:dvb:metadata:servicediscovery:2024" version="1">'
                '<Name>Test</Name><ProviderName>Test</ProviderName>' +
                service("tag:test,2026:1", "One", "http://dvb.gw/a/index.m3u8", "tag:test,2026:one", "http://dvb.gw/logos/one.png") +
                service("tag:test,2026:2", "Two", "http://dvb.gw/b/manifest.mpd" if dash else "http://dvb.gw/old/two.m3u8",
                        "tag:test,2026:two") +
                service("tag:test,2026:3", "Three", "http://dvb.gw/c/index.m3u8", "tag:test,2026:three") +
                '</ServiceList>').encode()
# (the list has another manifest for Two than the one that is sent: the note of the service information on the
# one that is sent is all that names it)
sif = ('<?xml version="1.0" encoding="UTF-8"?><ServiceInformationFile xmlns="urn:dvb:metadata:nativeip:2023">'
       '<BroadcastMediaStream><NIPNetworkID>1</NIPNetworkID><BroadcastMedia>'
       '<URI>http://dvb.gw/a/index.m3u8</URI>\n<!-- First -->\n'
       '<URI>http://dvb.gw/b/index.m3u8</URI>\n' + ("" if "usd" in sys.argv[3:] else '<!-- Second one -->\n') +
       '<URI>http://dvb.gw/lists/test.xml</URI></BroadcastMedia></BroadcastMediaStream></ServiceInformationFile>').encode()
# the service descriptions of 3GPP (TS 26.346), all in one file of many parts, as Eutelsat sends them on 7W: one of One,
# which the service list names otherwise, one of Two, and an initialisation segment that is no text between them
def described(names, manifest):
    return ('<?xml version="1.0" encoding="UTF-8"?>\n<ns3:bundleDescription xmlns="urn:3GPP:metadata:2008:MBMS:userServiceDescription" '
            'xmlns:ns2="urn:3GPP:metadata:2013:MBMS:userServiceDescription" xmlns:ns3="urn:3GPP:metadata:2005:MBMS:userServiceDescription">'
            '<ns3:userServiceDescription serviceId="urn:test:1">' +
            "".join('<ns3:name lang="%s">%s</ns3:name>' % n for n in names) +
            '<ns2:appService appServiceDescriptionURI="%s" mimeType="application/vnd.apple.mpegurl"/>'
            '</ns3:userServiceDescription></ns3:bundleDescription>' % manifest).encode()


def parts(files, mark="----=_Part_1"):
    d = ('MIME-Version: 1.0\r\nContent-Type: multipart/related;boundary="%s";type="application/mbms-envelope+xml"\r\n\r\n' % mark).encode()
    for typ, data in files:
        d += b"--" + mark.encode() + b"\r\nContent-Type: " + typ.encode() + b"\r\nContent-Transfer-Encoding: 7bit\r\n\r\n" + data + b"\r\n"
    return d + b"--" + mark.encode() + b"--\r\n"


USD = "application/mbms-user-service-description+xml"
usd = parts([("application/mbms-envelope+xml", b"<metadataEnvelope/>"),
             (USD, described([("en", "One of 3GPP")], "http://dvb.gw/a/index.m3u8")),
             ("video/mp4", b"\0\0\0\x18ftyp<userServiceDescription>\n\n\xff\x00<name>"),
             (USD, described([("fr", "Deux &amp; plus"), ("en", "Two &amp; more")], "http://dvb.gw/b/index.m3u8"))])
# the network information: two NIP streams of the network (MPE in a service of a TS, GSE in an input stream with a
# scrambling sequence index), one of another network (west)
nif = ('<?xml version="1.0" encoding="UTF-8"?><NetworkInformationFile xmlns="urn:dvb:metadata:nativeip:2024">'
       '<NIFType>Physical Network</NIFType><ActualBroadcastNetwork><NetworkType>Satellite</NetworkType>'
       '<SatellitePosition><OrbitalPosition>19.2</OrbitalPosition><West_East_flag>East</West_East_flag>'
       '</SatellitePosition><NIPNetworkID>1</NIPNetworkID>'
       '<NIPStream><LinkLayerFormat>TS</LinkLayerFormat><NIPStreamProviderName>Test &amp; Co</NIPStreamProviderName>'
       '<NIPCarrierID>7</NIPCarrierID><NIPLinkID>0</NIPLinkID><NIPServiceID>3</NIPServiceID><DVBS2_NIPDeliveryParameters>'
       '<Frequency>1100000</Frequency><Polarization>vertical</Polarization><Modulation_Type>8PSK</Modulation_Type>'
       '<Roll_off>0.25</Roll_off><SymbolRate>27500</SymbolRate><FEC>3/4</FEC><input_stream_identifier>0</input_stream_identifier>'
       '</DVBS2_NIPDeliveryParameters></NIPStream>'
       '<NIPStream><LinkLayerFormat>GSE-Lite</LinkLayerFormat><NIPStreamProviderName>Test</NIPStreamProviderName>'
       '<NIPCarrierID>1102</NIPCarrierID><NIPLinkID>1</NIPLinkID><NIPServiceID>0</NIPServiceID><DVBS2X_NIPDeliveryParameters>'
       '<Frequency>1200000</Frequency><Polarization>horizontal</Polarization><Roll_off>0.05</Roll_off><SymbolRate>30000</SymbolRate>'
       '<scrambling_sequence_index>8</scrambling_sequence_index><input_stream_identifier>5</input_stream_identifier>'
       '</DVBS2X_NIPDeliveryParameters></NIPStream></ActualBroadcastNetwork>'
       '<OtherBroadcastNetwork><SatellitePosition><OrbitalPosition>5</OrbitalPosition><West_East_flag>West</West_East_flag>'
       '</SatellitePosition><NIPNetworkID>2</NIPNetworkID><NIPStream><LinkLayerFormat>GSE-Lite</LinkLayerFormat>'
       '<NIPCarrierID>9</NIPCarrierID><DVBS2X_NIPDeliveryParameters><Frequency>1150000</Frequency>'
       '<Polarization>vertical</Polarization><SymbolRate>20000</SymbolRate><input_stream_identifier>0</input_stream_identifier>'
       '</DVBS2X_NIPDeliveryParameters></NIPStream></OtherBroadcastNetwork></NetworkInformationFile>').encode()
guide_list = ('<?xml version="1.0" encoding="UTF-8"?><NIPContentGuideManifest xmlns="urn:dvb:metadata:nativeip:2024">'
              '<GuideSchedule><GuideSession><TagRef dataSegmentation="CoreSet">http://dvb.gw/guide/tva.xml</TagRef>'
              '</GuideSession></GuideSchedule></NIPContentGuideManifest>').encode()


def programme(crid, title, second, synopses, genre=None, more=""):
    p = ('<tva:ProgramInformation xmlns:tva="urn:tva:metadata:2024" programId="%s"><tva:BasicDescription>'
         '<tva:Title type="main" xml:lang="en">%s</tva:Title>' % (crid, title))
    if second:
        p += '<tva:Title type="secondary" xml:lang="en">%s</tva:Title>' % second
    for length, text in synopses:
        p += '<tva:Synopsis length="%s" xml:lang="en">%s</tva:Synopsis>' % (length, text)
    p += more
    if genre:
        p += '<tva:Genre href="%s" type="main"/>' % genre
    return p + '</tva:BasicDescription></tva:ProgramInformation>'


def event(crid, start, duration):
    return ('<ScheduleEvent><Program crid="%s"/><PublishedStartTime>%s</PublishedStartTime>'
            '<PublishedDuration>%s</PublishedDuration></ScheduleEvent>' % (crid, start, duration))


LONG = "A long synopsis. " * 40
guide = today(('<?xml version="1.0" encoding="UTF-8"?><TVAMain xmlns="urn:tva:metadata:2024" xml:lang="en"><ProgramDescription>'
         '<ProgramInformationTable>' +
         programme("crid://test/1", "News &amp; Weather", None, [("medium", "What happened.")],
                   "urn:dvb:metadata:cs:ContentSubject:2019:2.1",
                   '<tva:Title type="main" xml:lang="fr">Journal et m&#233;t&#xE9;o</tva:Title>'
                   '<tva:Synopsis length="medium" xml:lang="fr"/><tva:Synopsis length="short" xml:lang="fr">En bref.</tva:Synopsis>') +
         programme("crid://test/2", "The Film", "Part two", [("short", "A film."), ("long", LONG)],
                   "urn:dvb:metadata:cs:ContentSubject:2019:4.11") +
         programme("crid://test/9", "Elsewhere", None, [], "urn:tva:metadata:cs:ContentCS:2011:3.1") +
         '</ProgramInformationTable><ProgramLocationTable>'
         '<Schedule serviceIDRef="tag:test,2026:one " start="2026-12-01T00:00:00Z" end="2026-12-03T00:00:00Z">' +
         event("crid://test/1", "2026-12-01T01:00:00Z", "PT1H") + event("crid://test/2", "2026-12-01T02:00:00Z", "PT1H30M") +
         event("crid://test/1", "2026-12-02T13:30:00+00:00", "PT45M") +
         event("crid://test/1", "00-00-00T00:00", "PT1M") + event("crid://test/none", "2026-12-01T04:00:00Z", "PT1H") +
         '</Schedule><Schedule serviceIDRef="tag:test,2026:two" start="2026-12-01T00:00:00Z" end="2026-12-02T00:00:00Z">' +
         event("crid://test/9", "2026-12-01T05:00:00Z", "PT2H") +
         '</Schedule></ProgramLocationTable></ProgramDescription></TVAMain>').encode())

ann = Session("224.0.23.14", 3937)
ann.send([("http://dvb.gw/lists/test.xml", "application/vnd.dvb.dvbisl+xml", service_list),
          ("urn:dvb:metadata:nativeip:ServiceInformationFile", "application/xml+dvb-nip-sif", sif),
          ("urn:dvb:metadata:nativeip:ContentGuide", "application/xml+dvb-nip-cgm", guide_list)] +
         ([("urn:dvb:metadata:nativeip:NetworkInformationFile", "application/xml+dvb-nip-nif", nif)]
          if "nif" in sys.argv[3:] else []))
if "usd" in sys.argv[3:]:
    sa = Session("225.0.0.2", 5006)
    sa.send([("container.bin", "multipart/related", usd)])
    if "usd-two" in sys.argv[3:]:
        sa.send([("elsewhere.bin", "multipart/related",
                  parts([(USD, described([("en", "Elsewhere")], "http://dvb.gw/x/index.m3u8"))]))])
lg = Session("225.0.0.2", 5004)
gd = Session("225.0.0.2", 5005, symbol=64)
gd_toi = gd.table([("http://dvb.gw/guide/tva.xml", "application/gzip+dvb-i-rm", guide)])[0]
gd.data(gd_toi, guide)

# --- the services, a second at a time ----------------------------------------------------------------------

a = Session("225.0.0.1", 5001)
b = Session("225.0.0.1", 5002)
c = Session("225.0.0.1", 5003)
a_master = ('#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=500000,RESOLUTION=320x180\nlow/media.m3u8\n'
            '#EXT-X-STREAM-INF:BANDWIDTH=2000000,RESOLUTION=1280x720\nv/media.m3u8\n').encode()
b_master = ('#EXTM3U\n#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="aud",NAME="English",LANGUAGE="en",DEFAULT=YES,URI="a.m3u8"\n'
            '#EXT-X-STREAM-INF:BANDWIDTH=1500000,RESOLUTION=640x360,AUDIO="aud"\nv.m3u8\n').encode()
if "same-audio" in sys.argv[3:]:
    b_master = b_master.replace(b'URI="a.m3u8"', b'URI="v.m3u8"')
c_master = '#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1000000,RESOLUTION=640x360\nmedia.m3u8\n'.encode()
d_time = "dash-time" in sys.argv[3:]
d_again = {"dash-restart": (0, 0), "dash-back": (100, 50)}.get(next((x for x in sys.argv[3:] if x in ("dash-restart", "dash-back")), ""))
d_reps = int(next((x[5:] for x in sys.argv[3:] if x.startswith("reps=")), "1"))
d_long = 70 if "dash-long" in sys.argv[3:] else 0
d_late = "dash-late" in sys.argv[3:]
TMPL = ('media="$RepresentationID$/$RepresentationID$-' + ("$Time$" if d_time else "$Number$") +
        '.m4s" initialization="$RepresentationID$/$RepresentationID$init.mp4"')
b_mpd = ('<?xml version="1.0" encoding="UTF-8"?><MPD xmlns="urn:mpeg:dash:schema:mpd:2011" type="dynamic" '
         'profiles="urn:dvb:dash:profile:dvb-dash:2014" minimumUpdatePeriod="PT1S"><Period id="0" start="PT0S">'
         '<AdaptationSet contentType="video" mimeType="video/mp4"><SegmentTemplate %s startNumber="1" duration="25000" '
         'timescale="25000"/><Representation id="v" bandwidth="1500000" width="640" height="360" codecs="avc1.42c01e"/>'
         '</AdaptationSet><AdaptationSet contentType="audio" mimeType="audio/mp4" lang="en">'
         '<Role schemeIdUri="urn:mpeg:dash:role:2011" value="main"/><SegmentTemplate %s startNumber="1" '
         'duration="48128" timescale="48000"/><Representation id="a" bandwidth="128000" codecs="mp4a.40.2"/>'
         '</AdaptationSet></Period></MPD>' % (TMPL, TMPL)).encode()
V_REP = b'<Representation id="v" bandwidth="1500000" width="640" height="360" codecs="avc1.42c01e"/>'
b_mpd = b_mpd.replace(V_REP, V_REP + b"".join(V_REP.replace(b'"v"', b'"v%d"' % i).replace(b"1500000", b"%d" % (1500000 - i * 100000))
                                              for i in range(1, d_reps)))
if "cenc" in sys.argv[3:]:
    b_mpd = b_mpd.replace(V_REP, b'<ContentProtection schemeIdUri="urn:mpeg:dash:mp4protection:2011" value="cenc"/>' + V_REP)
KEY = '#EXT-X-KEY:METHOD=SAMPLE-AES,URI="data:text/plain;base64,AAAA",KEYID=0x00000000000000000000000000000001\n'

# (dash-long: the segments of Two that were sent before the others start, each with the MPD and the
# initialisation segments as in the rounds below)
for i in range(1, d_long + 1):
    b.send([("http://dvb.gw/b/manifest.mpd", DASHT, b_mpd), ("http://dvb.gw/b/v/vinit.mp4", MP4, mp4_init(True)),
            ("http://dvb.gw/b/a/ainit.mp4", MP4, mp4_init(False)),
            ("http://dvb.gw/b/v/v-%d.m4s" % i, MP4, mp4_segment(True, i)),
            ("http://dvb.gw/b/a/a-%d.m4s" % i, MP4, mp4_segment(False, i))])

for n in range(1, 10):
    ann.send([("http://dvb.gw/lists/test.xml", "application/vnd.dvb.dvbisl+xml", service_list),
              ("urn:dvb:metadata:nativeip:ServiceInformationFile", "application/xml+dvb-nip-sif", sif),
              ("urn:dvb:metadata:nativeip:ContentGuide", "application/xml+dvb-nip-cgm", guide_list)])
    lg.send([("http://dvb.gw/logos/one.png", "image/png", logo)])
    # (a sender that started anew: the tables of One are numbered from the first again, their content is new)
    if renumber and n == 6:
        a.inst = 0
    # One: the playlist lists the segment before (which came whole), the next segment comes
    C = 5000 if "count" in sys.argv[3:] else 0
    files = [("http://dvb.gw/a/index.m3u8", M3U, a_master),
             ("http://dvb.gw/a/v/media.m3u8", M3U, media(max(n - 2, 0), 2 if n > 1 else 1, "seg%d.ts")),
             ("http://dvb.gw/a/low/media.m3u8", M3U, media(max(n - 2, 0) + C, 2 if n > 1 else 1, "seg%d.ts"))]
    if n < 9:
        files.append(("http://dvb.gw/a/v/seg%d.ts" % n, TS, ts_segment(n)))
        files.append(("http://dvb.gw/a/low/seg%d.ts" % (n + C), TS, ts_segment(n, 5)))
    # (a sender whose media playlist of the lower variant comes before that of the higher one)
    if "low-first" in sys.argv[3:]:
        files[1], files[2] = files[2], files[1]
    # (a sender whose numbers jump far ahead from the sixth segment on: a playlist lists one side of that only)
    if "jump" in sys.argv[3:] and n >= 6:
        J = 1 << 40
        if n >= 7:
            first = max(n - 2, 6)
            files[1:3] = [(u, M3U, media(first + J, n - first, "seg%d.ts")) for u in
                          ("http://dvb.gw/a/v/media.m3u8", "http://dvb.gw/a/low/media.m3u8")]
        if n < 9:
            files[3:] = [("http://dvb.gw/a/v/seg%d.ts" % (n + J), TS, ts_segment(n)),
                         ("http://dvb.gw/a/low/seg%d.ts" % (n + J), TS, ts_segment(n, 5))]
    # (a sender that leaves out the variant taken for a while: neither its segments nor its playlist come)
    if stall:
        files = [f for f in files if "/v/" not in f[0] or
                 (f[0].endswith(".ts") and n not in (4, 5)) or (f[0].endswith(".m3u8") and n not in (5, 6))]
    # (a sender that starts the presentation anew: the numbers of the segments begin again)
    if restart and n >= 6:
        rname = "seg%d.ts" if "reuse" in sys.argv[3:] else "r%d.ts"
        files = [("http://dvb.gw/a/index.m3u8", M3U, a_master),
                 ("http://dvb.gw/a/v/media.m3u8", M3U, media(max(n - 7, 0), 2 if n > 6 else 1, rname)),
                 ("http://dvb.gw/a/low/media.m3u8", M3U, media(max(n - 7, 0), 2 if n > 6 else 1, rname))]
        if n < 9:
            files.append(("http://dvb.gw/a/v/" + rname % (n - 5), TS, ts_segment(20 + n)))
            files.append(("http://dvb.gw/a/low/" + rname % (n - 5), TS, ts_segment(20 + n, 5)))
    held = None
    for toi, f in zip(a.table(files), files):
        a.data(toi, f[2], skip=1 if ((lose or late) and f[0].endswith("/v/seg4.ts")) or (lose_both and f[0].endswith("/seg4.ts")) else None)
        if late and f[0].endswith("/v/seg4.ts"):
            held = (toi, f[2])
    # (the symbol held back comes when many other datagrams went by: to a group of nothing, one TS packet each)
    if held:
        for i in range(91000):
            datagram("239.9.9.9", 9, b"")
        a.lct(held[0], b"", 0, 1, held[1][a.symbol:2 * a.symbol])
    # (and its media playlists once more, right behind the segment they list now)
    if restart and "prompt" in sys.argv[3:] and 6 <= n < 9:
        a.send([(u, M3U, media(n - 6, 2, rname)) for u in ("http://dvb.gw/a/v/media.m3u8", "http://dvb.gw/a/low/media.m3u8")])
    # Two: video and audio beside each other; what their initialisation says comes with them
    vd, ad = ("v/", "a/") if subdir or dash or dash_both else ("", "")
    files = [("http://dvb.gw/b/index.m3u8", M3U, b_master),
             ("http://dvb.gw/b/v.m3u8", M3U, media(max(n - 2, 0), 2 if n > 1 else 1, vd + "v-%d.m4s", init=vd + "vinit.mp4")),
             ("http://dvb.gw/b/a.m3u8", M3U, media(max(n - 2, 0), 2 if n > 1 else 1,
                                                    (vd + "v-%d.m4s") if "same-segments" in sys.argv[3:] else (ad + "a-%d.m4s"),
                                                    init=ad + "ainit.mp4")),
             ("http://dvb.gw/b/" + vd + "vinit.mp4", MP4, mp4_init(True)), ("http://dvb.gw/b/" + ad + "ainit.mp4", MP4, mp4_init(False))]
    if dash:
        files = files[3:]
    if dash or dash_both:
        files.insert(0, ("http://dvb.gw/b/manifest.mpd", DASHT, b_mpd))
    # (the numbers of DASH: by time, each in its own time base; or begun anew before the sixth segment)
    vn = an = n
    if d_time:
        vn, an = n * 25000, n * 48128
    elif d_again:
        vn = an = n + d_again[0] if n < 6 else n - 5 + d_again[1]
    elif d_long:
        vn = an = n + d_long
    order = None
    if d_late:
        # (the eighth table has the segments 4 to 8, the files in their order, and lists the eighth first)
        if n == 8:
            order = list(range(len(files))) + [len(files) + 8, len(files) + 9] + list(range(len(files), len(files) + 8))
            for i in range(4, 9):
                files += [("http://dvb.gw/b/" + vd + "v-%d.m4s" % i, MP4, mp4_segment(True, i)),
                          ("http://dvb.gw/b/" + ad + "a-%d.m4s" % i, MP4, mp4_segment(False, i))]
        elif n < 4:
            files += [("http://dvb.gw/b/" + vd + "v-%d.m4s" % n, MP4, mp4_segment(True, n)),
                      ("http://dvb.gw/b/" + ad + "a-%d.m4s" % n, MP4, mp4_segment(False, n))]
    elif n < (9 if d_again or d_long else 4):
        files += [("http://dvb.gw/b/" + vd + "v-%d.m4s" % vn, MP4, mp4_segment(True, n + d_long)),
                  ("http://dvb.gw/b/" + ad + "a-%d.m4s" % an, MP4, mp4_segment(False, n + d_long))]
        files += [("http://dvb.gw/b/v%d/v%d-%d.m4s" % (i, i, n), MP4, mp4_segment(True, n)) for i in range(1, d_reps)]
    # (the MPD first, then the segments it leads to, the playlists of HLS behind them)
    if "dash-first" in sys.argv[3:]:
        for part in (".mpd", (".m4s", ".mp4"), ".m3u8"):
            b.send([f for f in files if f[0].endswith(part)])
    else:
        # (dash-long: all video segments of Two so far once more)
        again = ["http://dvb.gw/b/v/v-%d.m4s" % i for i in range(1, n + d_long)] if d_long else ()
        b.send(files, again=again, order=order)
    # Three: encrypted
    files = [("http://dvb.gw/c/index.m3u8", M3U, c_master),
             ("http://dvb.gw/c/media.m3u8", M3U, media(max(n - 2, 0), 2 if n > 1 else 1, "seg%d.ts", extra=KEY))]
    if n < 5:
        files.append(("http://dvb.gw/c/seg%d.ts" % n, TS, ts_segment(n)))
    c.send(files)
ts_out.close()
