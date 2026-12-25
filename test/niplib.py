"""niplib.py - what the test streams of a DVB-NIP sender are made of (mknip.py, mknipcase.py): datagrams as MPE sections
in the packets of a PID, files sent with FLUTE (RFC 6726, no FEC code), segments of a transport stream and of MP4,
playlists."""
import base64, datetime, hashlib, struct

M3U = "application/vnd.apple.mpegurl"
DASHT = "application/dash+xml"
TS = "video/mp2t"
MP4 = "video/mp4"


def today(xml):
    """the days of a guide (2026-12-01 and after) moved to today, UTC: a schedule starts with the day that is today"""
    d0 = datetime.datetime.now(datetime.timezone.utc).date()
    for k in (2, 1, 0):
        xml = xml.replace(b"2026-12-0%d" % (k + 1), (d0 + datetime.timedelta(days=k)).isoformat().encode())
    return xml


def _crc_table():
    t = []
    for i in range(256):
        c = i << 24
        for _ in range(8):
            c = ((c << 1) ^ 0x04c11db7) & 0xffffffff if c & 0x80000000 else (c << 1) & 0xffffffff
        t.append(c)
    return t


CRC = _crc_table()


def crc32(d):
    c = 0xffffffff
    for b in d:
        c = ((c << 8) & 0xffffffff) ^ CRC[(c >> 24) ^ b]
    return c


def csum(h):
    s = sum(struct.unpack(">%dH" % (len(h) // 2), h))
    while s >> 16:
        s = (s & 0xffff) + (s >> 16)
    return ~s & 0xffff


class Stream:
    """the transport stream that is written: the packets of one PID"""

    def __init__(self, path, pid):
        self.file, self.pid, self.cc, self.ident = open(path, "wb"), pid, 0, 0

    def datagram(self, group, port, payload):
        """a UDP datagram to a group as an MPE section in packets of the PID"""
        g = bytes(int(x) for x in group.split("."))
        mac = bytes([0x01, 0x00, 0x5e, g[1] & 0x7f, g[2], g[3]])
        udp = struct.pack(">HHHH", 1234, port, 8 + len(payload), 0) + payload
        ip = struct.pack(">BBHHHBBH4s4s", 0x45, 0, 20 + len(udp), self.ident & 0xffff, 0x4000, 16, 17, 0, bytes([10, 0, 0, 1]), g)
        self.ident += 1
        ip = ip[:10] + struct.pack(">H", csum(ip)) + ip[12:] + udp
        body = bytes([mac[5], mac[4], 0xc1, 0, 0, mac[3], mac[2], mac[1], mac[0]]) + ip
        sec = bytes([0x3e]) + struct.pack(">H", 0xb000 | (len(body) + 4)) + body
        sec += struct.pack(">I", crc32(sec))
        data, first = b"\0" + sec, True
        while data:
            chunk, data = data[:184], data[184:]
            self.file.write(bytes([0x47, (0x40 if first else 0) | (self.pid >> 8), self.pid & 0xff, 0x10 | self.cc]) +
                            chunk.ljust(184, b"\xff"))
            self.cc, first = (self.cc + 1) & 15, False

    def close(self):
        self.file.close()


class Session:
    """a FLUTE session: files are listed by an instance of its table, then sent. split: the other form - a TOI
    of 48 bits, tables that leave what a file is cut into to its packets, source blocks of at most block
    symbols. sums: whether the tables give the MD5 of a file"""

    def __init__(self, stream, group, port, symbol=1024, split=False, block=65535, sums=True):
        self.stream, self.group, self.port, self.tsi, self.symbol = stream, group, port, port & 0xffff, symbol
        self.split, self.block, self.sums = split, block, sums
        self.toi, self.inst = 100, 0
        self.listed = {}        # the File element of each file a table listed, by its location

    def lct(self, toi, ext, sbn, esi, data):
        if self.split:
            head = struct.pack(">BBBBIH", 0x10, 0x30, (16 + len(ext)) // 4, 0, 0, self.tsi) + toi.to_bytes(6, "big")
        else:
            head = struct.pack(">BBBBIHH", 0x10, 0x10, (12 + len(ext)) // 4, 0, 0, self.tsi, toi)
        self.stream.datagram(self.group, self.port, head + ext + struct.pack(">HH", sbn, esi) + data)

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
            e = '<File Content-Length="%d" Content-Location="%s"' % (len(data), loc)
            if self.sums:
                e += ' Content-MD5="%s"' % base64.b64encode(hashlib.md5(sent).digest()).decode()
            e += ' Content-Type="%s" TOI="%d"' % (typ, self.toi)
            if len(f) > 3:
                e += ' Content-Encoding="gzip"' + ('' if loc in no_length else ' Transfer-Length="%d"' % len(sent))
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
        """the symbols of a file, in source blocks as RFC 5052 (9.1) cuts it: the first ones the larger (skip: all
        but the one of this number; part: those of these numbers only)"""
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


# --- segments of a transport stream ------------------------------------------------------------------------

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


# --- MP4 fragments -----------------------------------------------------------------------------------------

SPS = bytes([0x67, 0x42, 0xc0, 0x1e, 0xaa])
PPS = bytes([0x68, 0xce, 0x3c, 0x80])


def box(kind, body):
    return struct.pack(">I", 8 + len(body)) + kind + body


def mp4_track(video, scale=None, sps=SPS, codec="aac", number=1):
    """the trak box of a track: H.264, AAC (48 kHz, stereo) or codec="ec3" """
    if video:
        avcc = box(b"avcC", bytes([1, 0x42, 0xc0, 0x1e, 0xff, 0xe1]) + struct.pack(">H", len(sps)) + sps +
                   bytes([1]) + struct.pack(">H", len(PPS)) + PPS)
        entry = box(b"avc1", bytes(24) + struct.pack(">HH", 640, 360) + bytes(50) + avcc)
    elif codec == "ec3":
        entry = box(b"ec-3", bytes(28) + box(b"dec3", bytes([0x07, 0xc0, 0x20, 0x0f, 0x00])))
    else:
        esds = box(b"esds", bytes(4) + bytes([0x03, 25, 0, 1, 0, 0x04, 17, 0x40, 0x15]) + bytes(11) +
                   bytes([0x05, 2, 0x11, 0x90, 0x06, 1, 2]))
        entry = box(b"mp4a", bytes(28) + esds)
    stbl = box(b"stbl", box(b"stsd", struct.pack(">II", 0, 1) + entry))
    mdhd = box(b"mdhd", struct.pack(">IIIII", 0, 0, 0, scale or (25000 if video else 48000), 0) + bytes(4))
    return box(b"trak", box(b"tkhd", struct.pack(">IIII", 0, 0, 0, number) + bytes(68)) + box(b"mdia", mdhd + box(b"minf", stbl)))


def mp4_init(*tracks):
    """an initialisation segment of these tracks (mp4_track), numbered from 1"""
    trex = b"".join(box(b"trex", struct.pack(">IIIIII", 0, i, 1, 0, 0, 0)) for i in range(1, len(tracks) + 1))
    return box(b"ftyp", b"iso6" + bytes(4)) + box(b"moov", b"".join(tracks) + box(b"mvex", trex))


def mp4_samples(video, number, scale=25000, shown=None):
    """the samples of a second: 25 pictures, the first one a point to start at, or 47 frames of audio (the last one of
    the second is in the next). For each: (duration, bytes, flags, how much later it is shown than decoded); and when
    the first one is decoded. shown: that delay for the pictures in turn, counted in pictures"""
    if video:
        d = scale // 25
        nal = [bytes([0x65 if i == 0 else 0x41, number, i]) + b"\xaa" * 60 for i in range(25)]
        return [(d, struct.pack(">I", len(x)) + x, 0x01010000 if i else 0x02000000, shown[i % len(shown)] * d if shown else 0)
                for i, x in enumerate(nal)], number * scale
    return [(1024, bytes([0x21, number, i]) + b"\xbb" * 40, 0x02000000, 0) for i in range(47)], number * 47 * 1024


def mp4_fragment(number, *tracks, shown=False, empty=False):
    """a fragment of these tracks (mp4_samples, numbered from 1), their samples one behind the other; shown: the runs
    say when a picture is shown (signed, version 1); empty: a run is 2^32 - 1 samples without a size instead"""
    def moof(at):
        trafs = b""
        for i, (samples, base) in enumerate(tracks):
            if empty:
                run = struct.pack(">IIi", 0x000001, 0xffffffff, at)
            elif shown:
                run = struct.pack(">IIi", 0x01000f01, len(samples), at) + b"".join(struct.pack(">IIIi", d, len(s), f, c) for d, s, f, c in samples)
            else:
                run = struct.pack(">IIi", 0x000701, len(samples), at) + b"".join(struct.pack(">III", d, len(s), f) for d, s, f, _ in samples)
            trafs += box(b"traf", box(b"tfhd", struct.pack(">II", 0x020000, i + 1)) +
                         box(b"tfdt", struct.pack(">IQ", 0x01000000, base)) + box(b"trun", run))
            at += sum(len(s[1]) for s in samples)
        return box(b"moof", box(b"mfhd", struct.pack(">II", 0, number)) + trafs)

    return moof(len(moof(0)) + 8) + box(b"mdat", b"".join(s[1] for samples, _ in tracks for s in samples))


# --- playlists ---------------------------------------------------------------------------------------------

def playlist(first, names, extra="", init=None):
    """a media playlist: segments of a second each, the first one with the number first. A name may be a pair:
    a line that goes before it, and the name"""
    m = "#EXTM3U\n#EXT-X-VERSION:6\n#EXT-X-TARGETDURATION:1\n#EXT-X-MEDIA-SEQUENCE:%d\n" % first
    if init:
        m += '#EXT-X-MAP:URI="%s"\n' % init
    m += extra
    for n in names:
        before, name = n if isinstance(n, tuple) else ("", n)
        m += before + "#EXTINF:1.000,\n" + name + "\n"
    return m.encode()
