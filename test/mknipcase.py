#!/usr/bin/env python3
"""mknipcase.py <out.ts> <pid> <case> - a TS with MPE sections on <pid> that carry a DVB-NIP stream of one service with one
irregularity, for tests: things that senders do and that the plain streams of mknip.py do not have. Each case is a
function below, which says what its stream has.

The service is HLS (MPEG-DASH in one case) and comes to 225.0.0.1:5001, with a round for each second of its programme:
a file table with the master playlist, the media playlists of its renditions (as a rule with the last three segments
that were sent) and a segment of each. The segment of round n is that of second n, and its content says which second it
is (niplib.py: the first byte of the packets of PID 0x101, the second byte of an access unit). The variant with the
highest rate sends 40 such packets a second, a lower one five."""
import datetime, gzip, sys
sys.dont_write_bytecode = True
from niplib import *

A = "http://dvb.gw/a/"
stream = Stream(sys.argv[1], int(sys.argv[2]))
a = Session(stream, "225.0.0.1", 5001)


class Rendition:
    """what one media playlist lists. It counts its segments from number on, whatever the second is"""

    def __init__(self, where, number=1, name="seg%d.ts", window=3, packets=40, init=None):
        self.where, self.number, self.name, self.window, self.packets, self.init = where, number, name, window, packets, init
        self.sent = []

    def list(self):
        """its playlist, as a file"""
        last = self.sent[-self.window:]
        return (A + self.where + "media.m3u8", M3U,
                playlist(last[0][0] if last else self.number, [x[1] for x in last], init=self.init))

    def segment(self, data, before=""):
        """the next segment, as a file; before: a line the playlist has ahead of it"""
        name = self.name % self.number if "%" in self.name else self.name
        self.sent.append((self.number, (before, name) if before else name))
        self.number += 1
        return A + self.where + name, TS if name.endswith(".ts") else MP4, data

    def anew(self, number, name):
        self.sent, self.number, self.name = [], number, name


def master(variants, audio=None):
    """the master playlist, as a file: variants (address, rate, attributes after it); audio: (group, address) of the
    audio renditions"""
    m = "#EXTM3U\n"
    for group, url in audio or ():
        m += '#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="%s",NAME="English",LANGUAGE="en",DEFAULT=YES,URI="%s"\n' % (group, url)
    for url, rate, more in variants:
        m += "#EXT-X-STREAM-INF:BANDWIDTH=%d,%s\n%s\n" % (rate, more, url)
    return A + "index.m3u8", M3U, m.encode()


def lists(*renditions):
    """the playlists of those that have sent something"""
    return [r.list() for r in renditions if r.sent]


ONE = master([("v/media.m3u8", 2000000, "RESOLUTION=1280x720")])
TWO = master([("low/media.m3u8", 500000, "RESOLUTION=320x180"), ("v/media.m3u8", 2000000, "RESOLUTION=1280x720")])


# --- segments of a transport stream ------------------------------------------------------------------------

def own_restart():
    """the variant taken stays away in the sixth round, and counts from 0 again after it; the other one goes on"""
    v, low = Rendition("v/", 500), Rendition("low/", 700, packets=5)
    for t in range(1, 15):
        if t == 7:
            v.anew(0, "again%d.ts")
        now = [low] if t == 6 else [v, low]
        a.send([TWO] + lists(*now) + [r.segment(ts_segment(t, r.packets)) for r in now])


def empty_list():
    """the presentation starts anew with the sixth round, from 0; its first playlist has no segments yet"""
    v = Rendition("v/", 500)
    for t in range(1, 15):
        if t == 6:
            v.anew(0, "again%d.ts")
        a.send([ONE] + ([v.list()] if t > 1 else []) + [v.segment(ts_segment(t))])


def step_back():
    """another sender goes on from the tenth round: its numbers are three behind, and its playlist lists the twenty
    segments it has from before"""
    v = Rendition("v/", 100, window=20)
    for t in range(1, 20):
        if t == 10:
            v.number, v.name = v.number - 3, "other%d.ts"
            v.sent = [(i, v.name % i) for i in range(v.number - 20, v.number)]
        a.send([ONE] + lists(v) + [v.segment(ts_segment(t))])


def key():
    """the segments of the sixth to the ninth round are encrypted, those after them are not"""
    v = Rendition("v/")
    for t in range(1, 15):
        n = [s[0] for s in v.sent[-v.window:]]
        # (EXT-X-KEY applies to the segments after it: it stands at the first encrypted one, or at the start of the list)
        p = playlist(n[0], [('#EXT-X-KEY:METHOD=SAMPLE-AES,URI="data:text/plain;base64,AAAA"\n' if i == 6 or (6 <= i <= 9 and i == n[0]) else
                             "#EXT-X-KEY:METHOD=NONE\n" if i == 10 else "", "seg%d.ts" % i) for i in n]) if n else None
        a.send([ONE] + ([(A + "v/media.m3u8", M3U, p)] if n else []) + [v.segment(ts_segment(t))])


def in_turn():
    """ten file names are used in turn, the numbers go on"""
    v = Rendition("v/", packets=4)
    for t in range(1, 41):
        v.name = "s%d.ts" % (t % 10)
        a.send([ONE] + lists(v) + [v.segment(ts_segment(t, 4))])


def many():
    """ten variants; the playlists come in the order of their rates, that of the lowest one first"""
    r = [Rendition("v%d/" % i, packets=4 * i) for i in range(1, 11)]
    m = master([(x.where + "media.m3u8", 500000 * (i + 1), "RESOLUTION=%dx%d" % (320 * (i + 1), 180 * (i + 1))) for i, x in enumerate(r)])
    for t in range(1, 11):
        a.send([m] + lists(*r) + [x.segment(ts_segment(t, x.packets)) for x in r])


def late_variant():
    """no segment of the highest variant comes before the tenth round, only an old playlist of it does; the lower one
    comes from the start"""
    v, low = Rendition("v/", 100), Rendition("low/", 100, packets=5)
    old = v.sent = [(i, "seg%d.ts" % i) for i in (97, 98, 99)]
    for t in range(1, 20):
        if t < 10:
            files = [TWO, v.list()] + lists(low) + [low.segment(ts_segment(t, 5))]
            v.number += 1
        else:
            if v.sent == old:
                v.sent = []
            files = [TWO] + lists(v, low) + [v.segment(ts_segment(t)), low.segment(ts_segment(t, 5))]
        a.send(files)


def ts_audio():
    """the variant names an audio rendition, which has transport stream segments of its own"""
    v, s = Rendition("v/"), Rendition("sound/", packets=2)
    m = master([("v/media.m3u8", 2000000, 'RESOLUTION=1280x720,AUDIO="a"')], [("a", "sound/media.m3u8")])
    for t in range(1, 11):
        a.send([m] + lists(v, s) + [v.segment(ts_segment(t)), s.segment(ts_segment(t, 2))])


def renamed():
    """from the eighth round on the master playlist names the variants under other addresses, and their numbers begin with 1
    there; nothing comes to the old addresses any more"""
    v, low = Rendition("v/", 100), Rendition("low/", 100, packets=5)
    m = TWO
    for t in range(1, 17):
        if t == 8:
            m = master([("new/low/media.m3u8", 500000, "RESOLUTION=320x180"), ("new/v/media.m3u8", 2000000, "RESOLUTION=1280x720")])
            v, low = Rendition("new/v/"), Rendition("new/low/", packets=5)
        a.send([m] + lists(v, low) + [v.segment(ts_segment(t)), low.segment(ts_segment(t, 5))])


# --- MP4 fragments -----------------------------------------------------------------------------------------

AVC = 'RESOLUTION=640x360,CODECS="avc1.42c01e,mp4a.40.2"'


def fragments(rounds, m, video=("v",), audio=("a",), shown=None, off=0, ext="m4s", ec3=(), anew=None, lose=None):
    """a service of MP4 fragments, all its files in one directory: renditions of the video and of the audio (in ec3:
    those that are E-AC-3); off: by how much the audio counts higher; anew: (round, time scale, parameter set) from which
    the numbers begin again and the initialisation is another one under its name; lose: the round whose first video segment
    does not come whole"""
    r = [(x, True, Rendition("", 1, x + "-%d." + ext, init=x + "init.mp4")) for x in video]
    r += [(x, False, Rendition("", 1 + off, x + "-%d." + ext, init=x + "init.mp4")) for x in audio]
    scale, sps = 25000, SPS
    for t in range(1, rounds + 1):
        if anew and t == anew[0]:
            scale, sps = anew[1:]
            for x, _, s in r:
                s.anew(1, s.name)
        files = [m]
        for x, vid, s in r:
            if s.sent:
                files.append((A + x + ".m3u8",) + s.list()[1:])
            files.append((A + x + "init.mp4", MP4, mp4_init(mp4_track(vid, scale if vid else None, sps, "ec3" if x in ec3 else "aac"))))
        for x, vid, s in r:
            files.append(s.segment(mp4_fragment(t, mp4_samples(vid, t, scale, shown), shown=bool(shown and vid))))
        for toi, f in zip(a.table(files), files):
            a.data(toi, f[-1], skip=1 if t == lose and "/v-" in f[0] else None)


SOUND = [("aud", "a.m3u8")]
VIDEO = master([("v.m3u8", 1500000, AVC + ',AUDIO="aud"')], SOUND)


def b_pictures():
    """pictures in the order I P B B; some have a presentation time before their decoding time, some after it"""
    fragments(10, VIDEO, shown=(0, 2, -1, -1))


def new_init():
    """the presentation starts anew with the eighth round, its numbers from 1 again: the initialisation segment has the
    name it had before, but another time scale and other parameter sets"""
    fragments(14, VIDEO, anew=(8, 50000, bytes([0x67, 0x64, 0x00, 0x28, 0xbb])))


def codecs():
    """two variants of the same picture: the one of the higher rate has its sound as E-AC-3, the other one as AAC"""
    fragments(10, master([("v.m3u8", 1500000, AVC + ',AUDIO="aud"'),
                          ("v.m3u8", 1700000, 'RESOLUTION=640x360,CODECS="avc1.42c01e,ec-3",AUDIO="ec3"')],
                         SOUND + [("ec3", "e.m3u8")]), audio=("a", "e"), ec3=("e",))


def radio():
    """no picture: the variant is the sound"""
    fragments(10, master([("a.m3u8", 128000, 'CODECS="mp4a.40.2"')]), video=())


def beside():
    """three variants of the video, whose segments lie in one directory with those of the audio"""
    fragments(24, master([("v.m3u8", 1500000, AVC + ',AUDIO="aud"'), ("v2.m3u8", 900000, AVC + ',AUDIO="aud"'),
                          ("v3.m3u8", 500000, AVC + ',AUDIO="aud"')], SOUND), video=("v", "v2", "v3"))


def audio_count():
    """the numbers of the audio segments are 1000 higher than those of the video segments that start at the same time"""
    fragments(10, VIDEO, off=1000)


def mp4_names():
    """the segments are called .mp4, not .m4s"""
    fragments(10, VIDEO, ext="mp4")


def mp4_lose():
    """a video segment does not come whole"""
    fragments(14, VIDEO, lose=6)


def one_file():
    """video and audio are two tracks of one file"""
    v = Rendition("", name="v-%d.m4s", init="init.mp4")
    m = master([("media.m3u8", 1500000, AVC)])
    init = (A + "init.mp4", MP4, mp4_init(mp4_track(True, number=1), mp4_track(False, number=2)))
    for t in range(1, 11):
        a.send([m] + lists(v) + [init, v.segment(mp4_fragment(t, mp4_samples(True, t), mp4_samples(False, t)))])


def dash_anew():
    """MPEG-DASH with two representations of the video: the numbers begin anew with the tenth round, and the tables list
    the segments of the representation that is not taken first"""
    where = 'media="$RepresentationID$-$Number$.m4s" initialization="$RepresentationID$init.mp4"'
    mpd = ('<?xml version="1.0"?><MPD xmlns="urn:mpeg:dash:schema:mpd:2011" type="dynamic"><Period id="0">'
           '<AdaptationSet contentType="video" mimeType="video/mp4"><SegmentTemplate %s startNumber="1" duration="1" timescale="1"/>'
           '<Representation id="v" bandwidth="1500000" width="640" height="360" codecs="avc1.42c01e"/>'
           '<Representation id="low" bandwidth="500000" width="320" height="180" codecs="avc1.42c01e"/></AdaptationSet>'
           '</Period></MPD>' % where).encode()
    for t in range(1, 21):
        n = 100 + t if t < 10 else t - 9
        a.send([(A + "manifest.mpd", DASHT, mpd)] + [(A + r + "init.mp4", MP4, mp4_init(mp4_track(True))) for r in ("low", "v")] +
               [(A + "%s-%d.m4s" % (r, n), MP4, mp4_fragment(t, mp4_samples(True, t))) for r in ("low", "v")])


# --- the content guide -------------------------------------------------------------------------------------

def document(name, day, hours, title, minutes=60, tell=True, pad=0):
    """a document of the guide, as a file: events of the service at these hours of a day from today"""
    d = (datetime.datetime.now(datetime.timezone.utc).date() + datetime.timedelta(days=day)).isoformat()
    x = '<?xml version="1.0"?><TVAMain><!--' + "x" * pad + '--><ProgramDescription><ProgramInformationTable>'
    for h in hours if tell else ():
        x += ('<ProgramInformation programId="crid://test/%d-%d"><BasicDescription><Title>%s %d</Title></BasicDescription>'
              '</ProgramInformation>' % (day, h, title, h))
    x += '</ProgramInformationTable><ProgramLocationTable><Schedule serviceIDRef="tag:test,2026:1">'
    for h in hours:
        x += ('<ScheduleEvent><Program crid="crid://test/%d-%d"/><PublishedStartTime>%sT%02d:00:00Z</PublishedStartTime>'
              '<PublishedDuration>PT%dM</PublishedDuration></ScheduleEvent>' % (day, h, d, h, minutes))
    return ("http://dvb.gw/guide/" + name, "application/xml+dvb-nip-cg",
            (x + '</Schedule></ProgramLocationTable></ProgramDescription></TVAMain>').encode())


def guide(rounds, carousel, sums=True):
    """a service "One" with a content guide: the documents of the directory http://dvb.gw/guide, which carousel(t, session)
    sends in the round t (symbols of 64 bytes)"""
    ann = Session(stream, "224.0.23.14", 3937)
    g = Session(stream, "225.0.0.2", 5005, symbol=64, sums=sums)
    announce = [("http://dvb.gw/lists/test.xml", "application/vnd.dvb.dvbisl+xml", (
        '<?xml version="1.0"?><ServiceList xmlns="urn:dvb:metadata:servicediscovery:2024" version="1"><Name>Test</Name><Service version="1">'
        '<UniqueIdentifier>tag:test,2026:1</UniqueIdentifier><ServiceInstance><OtherDeliveryParameters><UriBasedLocation contentType="%s">'
        '<URI>%sindex.m3u8</URI></UriBasedLocation></OtherDeliveryParameters></ServiceInstance><ServiceName>One</ServiceName>'
        '</Service></ServiceList>' % (M3U, A)).encode()),
        ("urn:dvb:metadata:nativeip:ContentGuide", "application/xml+dvb-nip-cgm",
         b'<?xml version="1.0"?><NIPContentGuideManifest><GuideSchedule><GuideSession><TagRef dataSegmentation="CoreSet">'
         b'http://dvb.gw/guide</TagRef></GuideSession></GuideSchedule></NIPContentGuideManifest>')]
    v = Rendition("v/", packets=4)
    for t in range(1, rounds + 1):
        ann.send(announce)
        carousel(t, g)
        a.send([ONE] + lists(v) + [v.segment(ts_segment(t, 4))])


def symbols(f):
    """how many symbols of 64 bytes a file has"""
    return -(-len(f[-1]) // 64)


def guide_days():
    """the guide is seven documents, one for each day; a symbol of each comes in turn, so that all are collected at
    the same time"""
    docs = [document("day%d.xml" % k, k, (20, 21, 22), "Day %d at" % k) for k in range(7)]

    def carousel(t, g):
        toi = g.table(docs)
        for i in range(max(symbols(d) for d in docs)):
            for n, d in zip(toi, docs):
                g.data(n, d[-1], part={i})
    guide(12, carousel)


def guide_edition():
    """another edition of the first of two documents is listed from the eighth round on; its last symbol only comes in the
    fourteenth"""
    docs = [document("day%d.xml" % k, k, (20, 21, 22), "Day %d at" % k) for k in range(2)]
    new = document("day0.xml", 0, (20, 22), "New", pad=100)
    toi = []

    def carousel(t, g):
        if t < 8:
            g.send(docs)
        elif t == 8:
            toi.extend(g.table([new, docs[1]]))
            g.data(toi[0], new[-1], part=range(symbols(new) - 1))
        elif t == 14:
            g.data(toi[0], new[-1], part={symbols(new) - 1})
    guide(30, carousel)


def guide_overlap():
    """a second document comes later and differs from the first one about the hours from 19 to 22; a third one lists
    hours whose programmes it does not describe"""
    old = document("a.xml", 0, (18, 19, 20, 21, 22), "Old")
    more = [document("b.xml", 0, (19, 20), "New", 90), document("c.xml", 0, (18, 22), "Not told", tell=False)]
    guide(26, lambda t, g: g.send([old] if t < 12 else [old] + more))


def guide_exchange():
    """a document is exchanged for another one of the same length while it is collected, and nothing says so. Both are
    packed: what is collected is the first half of one and the second half of the other"""
    old, new = [d + (gzip.compress(d[-1], 9, mtime=0),) for d in (document("day.xml", 0, (20, 21, 22), x, pad=900) for x in ("Old", "New"))]
    # (what follows the end of a gzip stream does not count: both get the length of the longer one)
    size = max(len(old[-1]), len(new[-1]))
    old, new = [d[:3] + (d[3].ljust(size, b"\0"),) for d in (old, new)]
    half = symbols(old) // 2

    def carousel(t, g):
        if t < 4:
            g.data(g.table([old])[0], old[-1], part=range(half))
        elif t == 4:
            g.data(g.table([new])[0], new[-1], part=range(half, symbols(new)))
        else:
            g.send([new])
    guide(14, carousel, sums=False)


def guide_cut():
    """a document is cut into symbols of 16 bytes from the sixth round on; of those of 64 bytes the last one never came"""
    doc = document("day.xml", 0, (20, 21, 22), "Day")

    def carousel(t, g):
        if t < 6:
            g.data(g.table([doc])[0], doc[-1], part=range(symbols(doc) - 1))
        else:
            g.symbol = 16
            g.send([doc])
    guide(14, carousel)


CASES = [own_restart, empty_list, step_back, key, in_turn, many, late_variant, ts_audio, renamed, b_pictures, new_init, codecs, radio, beside,
         audio_count, mp4_names, mp4_lose, one_file, dash_anew, guide_days, guide_edition, guide_overlap, guide_exchange, guide_cut]
{f.__name__.replace("_", "-"): f for f in CASES}[sys.argv[3]]()
stream.close()
