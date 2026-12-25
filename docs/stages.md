# The stages

What each stage takes and gives, the address it is opened with, and what its
probe finds. How stages and a host work together is described in
[interface.md](interface.md). `ext` and `nip` have pages of their own:
[ext.md](ext.md) and [nip.md](nip.md).

| Stage | Turns | Address | Its probe finds |
| --- | --- | --- | --- |
| `bbf-ts` | GS into TS | `stream=<n>`, empty for a single stream | the streams whose frames carry TS packets |
| `gse` | GS into IP | `stream=<n>`, empty for a single stream | the streams that carry GSE, and what is in them |
| `mpe` | TS into IP | `pid=<n>` | the PIDs with datagram sections, and what is in them |
| `udp-ts` | IP into TS | `<group>:<port>` | the IPv4 multicast groups that carry a TS: plain, after RTP, or after a header of the sender (this takes two datagrams in a row with a header of the same length: a single one may be a piece of a TS file sent in pieces) |
| `rtp-mpa` (plugin) | IP into TS | `<group>:<port>` | the groups with MPEG audio in RTP (payload type 14), or with AAC in RTP, as ADTS frames or as an LATM audio sync stream (with a dynamic payload type, and time stamps at the sampling frequency or at 90 kHz) |
| `rtp-av` (plugin) | IP into TS | `<group>` | the groups with a port that carries H.264 or Opus in RTP, and what each of their ports is (see below) |
| `sap` (plugin) | names only | - | session announcements (SAP with an SDP description) beside the streams of a sender of radio feeds, each naming a stream by its PID (`a=X-PID:`), group and port (see below). Nothing is unpacked: the probe passes the name to the host (`DECAP_FOUND_NAME`), the host gives it to the sub-mux of that stream and passes it to the stage that makes it (`info()`, `"name"`), and `rtp-mpa` and `rtp-av` name the service of their TS with it |
| `t2mi` (plugin) | TS into GS | `pid=<n>` | the PIDs with T2-MI packets; each frame belongs to the stream of its PLP (with one PLP, to the single stream, as its MATYPE says) |
| `pid-ts` (plugin) | TS into TS | `pid=<n>[;biss=<key>]` | the PIDs whose payload is another TS, 256 of its packets in a row; `biss` descrambles the PID first (see below) |
| `dab-edi` (plugin) | IP into TS | `<group>:<port>` | the groups with a DAB ensemble (EDI), with its label and services |
| `dab-eti` (plugin) | TS into TS | `pid=<n>;pad=<n>;bit=<n>;inv=<0\|1>` | the PIDs with a DAB ensemble as ETI-NA, and how it sits in them |
| `dab-tsni` (plugin) | TS into TS | `pid=<n>` | the PIDs with a DAB ensemble as TS NI |
| `ext` (plugin) | IP into TS | `<group>:<port>;cmd=<name>` | the groups whose datagrams match the format of a command ([ext.md](ext.md)) |
| `nip` (plugin) | IP into TS | `<group>:<port>` | the services of a DVB-NIP stream: the FLUTE sessions with an HLS or MPEG-DASH presentation, each named as the service list of the stream names it (option `format=dash`: DASH of a service that comes as both); the carriers its network information file describes, told only (`DECAP_FOUND_CARRIER`) |

## Chains

`t2mi` leads from a PID back to GS, and a `bbf-ts` after it gives the TS of a
PLP. It is the same stage as for an input stream of a multistream
transponder. Where the T2-MI is carried in such an input stream, the chain
has three stages: `bbf-ts stream=5 / t2mi pid=4096 / bbf-ts stream=0`.

## GS input: frames, gaps and the Neumo driver

A source of GS must say when a frame was lost, with `DECAP_UNIT_GAP` on the
next frame of that stream. `bbf-ts` then drops the user packet it had begun,
and `gse` a GSE-HEM packet. Without this, one of the comparison tests
([testing.md](testing.md)) differed by one packet.

`src/gs_source.c` is such a source, for a host to use. It takes the packets
of the Neumo driver and gives the frames as units, each with its stream and
that flag.

- The packets of a frame are numbered from 1. A packet that does not follow
  the one before ends the frame begun: that frame goes out cut short at the
  loss (what arrived of it is intact) and is not joined to the next frame.
  The continuity counter of the PID is no help, because the driver sends it
  out of order.
- The frame cut short counts as the frame lost, which the gap on the next
  frame reports. A stage counts that gap and no error for the cut frame
  besides: `bbf-ts` skips it, and `gse` takes the complete packets in it and
  looks for no checksum of the frame at its end.
- A single stream gets a gap after any loss, also after a frame of which
  only later packets came, or whose first packet came with a broken header.

The source also knows the carriers that signal multistream but whose stream
number counts the frames: some generic continuous ACM carriers, where the
number goes up with every frame, by one, or by six where only the most
robust frames decode. Such a carrier has no input streams. The source tells
it from the first 256 steps from frame to frame: nearly all forward, 64
different values or more, and back once at most. A real multistream repeats
its few streams instead, or steps back with each round through them. From
then on the source gives the frames as those of a single stream; without
this a probe finds 256 streams in such a carrier, or 128. Both kinds are
among the test cases.

One rule, `bbframe_kind()`, decides whether a frame carries TS packets or
GSE, for the probes and the stages alike. In normal mode `bbf-ts` checks the
CRC-8 of each user packet of a packetized stream (it is in the first byte of
the next one): a packet waits for it, and gets the transport error indicator
when it is wrong. Such a packet is part of the output of `bbf-ts`, not of its
errors: a host counts it as it counts TEI.

## GSE frames with a checksum of their own

A sender may end the data field of every frame with a CRC-32 of what stands
before it in the data field (CRC-32/MPEG-2, as that of a GSE PDU). The
standard has no such checksum; a hub with ACM on 36E uses one (11520.8 H).

`gse` checks the last four bytes of each data field against the rest, and
cuts them off where they are that checksum. Once eight frames in a row had
it, the stream is taken to have it: a frame whose checksum is wrong is then
dropped and counted as an error. After 32 wrong ones in a row the stream is
taken not to have it any more. The stage reports such a stream once in the
log of the host. A stream without such checksums is read as usual.

## Datagrams in GSE PDUs of type 0x0002

The hubs of some VSAT networks send their IP traffic in PDUs of the type
0x0002 - not what the registry of the types means by that number (a
concatenation of TS packets). Such a PDU begins with a header of 3 bytes;
then comes an IPv4 datagram, either as it is or in an Ethernet frame, and
2 more bytes. This is how carriers on 36E, 19.2E and 0.8W showed it
(December 2026); what the 3 and the 2 bytes mean is not known.

`gse` gives the datagram of such a PDU when it is one by its content: the
checksum of the IPv4 header is right and its total length is, with the 2
bytes, exactly what is left of the PDU (in an Ethernet frame after the two
addresses and the type of IPv4). Other PDUs of that type are left out as
before. The info of a find names the type as `type 0x0002 with IPv4` then,
and its datagrams count for the IP traffic and for the share of IPv4.

A PDU of that type in two fragments is not read. On the carrier on 36E
the second fragment of each such PDU came with the fragment ID after that
of the first one, not with the same, so the two are not put together; the
lengths do not add up as the standard has them either, and the last bytes
of the second fragment are no CRC-32 as it defines one.

## What a find of `gse` and `mpe` says

The info of a find of `gse` or `mpe` is the line Tvheadend shows as the
content of a carrier: the multicast groups by what they carry, broadcast,
unicast by protocol, and the other protocol types of GSE, for example
`multicast 2.2 Mbit/s, 2 groups (2 edi)`. Rates need a clock of the host
(`now_us`); without one, as in `decap-run`, the line gives amounts.

A stream of DVB-NIP says what it is: its NIP Actual Carrier Information
(ETSI TS 103 876 8.7, the header extension EXT_NACI of the LCT packets of TSI
1 to the announcement channel) - the line begins with it,
`DVB-NIP SES: network 1, carrier 1045, link 1, service 0; multicast ...`
(with MPE the network is the original network id, the carrier the transport
stream id, the service the one with the MPE).

A PID whose sections are scrambled, or whose datagrams are no IP, is a find
too, with that as its info: there is nothing below it, and the user sees
why.

## mpe: sections with a wrong CRC-32

A datagram section that says it has a CRC-32 (section syntax indicator 1)
must carry it right (EN 301 192 7.1 by ISO/IEC 13818-6; TR 101 202 annex B:
"present and correct"); one whose CRC-32 is wrong is dropped. It is taken
all the same when it carries a whole UDP datagram whose checksums hold:
IPv4 that is not fragmented, with its header checksum, or IPv6 without
extension headers, and a UDP checksum that is present and right - it covers
the whole datagram with its addresses. One sender (10.0E 11221 V, PID 701,
the EDI of a DAB ensemble) writes a wrong CRC-32 into every section while
each datagram in them holds. A datagram without a UDP checksum (0 in IPv4),
a fragment or another protocol stays dropped. The stage says so once in the
log of the host, and the info of a find of the PID ends with "CRC-32 wrong,
taken by the UDP checksum".

## pid-ts: a TS piped in a PID, and BISS

`pid-ts` unpacks a TS piped in a PID (data piping, EN 301 192), which
Tvheadend handles with its T2-MI type. No carrier with such a stream was at
hand, so the stage is tested with streams that `test/mkpipe.py` made from
real ones, a clean and a lossy one. Its probe wants many packets in a row,
because a TS in UDP in the MPE sections of a PID has seven in a row in every
datagram.

A stream whose PMT entry has the data broadcast id of data piping (0x0001) is
assigned to the stage from the PMT, whatever its stream type: a host looks at
a scrambled one through its service, which is where the key is. Hispasat 30W
12631 V does not set that id.

A `biss=<key>` field descrambles the PID before it is unpacked. Hispasat 30W
12631 V carries three such services (BISS, CAID 0x2600, stream type 0x90).

- BISS-1 is DVB-CSA with a static key and no ECM. The operator of the feed
  shares the key, and the stage is given it: the 12 hex digits of the
  session word (the check bytes are computed), or the 16 of the whole
  control word.
- The probe never finds a scrambled PID, since it has no key. The host opens
  the stage with the key for a service whose key it knows.
- Descrambling uses libdvbcsa, built with the plugin. The key is never
  logged.
- Breaking a key is no part of this.

## DAB

The three DAB stages are one plugin, `plugins/dab`, built on libdvbdab with
`make DVBDAB=<the prefix libdvbdab is installed in>`. Apart from libdvbdab it
needs nothing but libc. The TS of an ensemble is what libdvbdab makes of it,
and its services are the services of that TS.

The probe of `dab-eti` and `dab-tsni` is the scanner of the library. To find
the same in a capture however fast it is read, it needs a scanner that works
without a clock (libdvbdab 2.9.1 or later, `DVBDAB_HAVE_SCANNER_NO_CLOCK`).
With an older library the plugin still builds, but may miss an ensemble.
Before 2.9.1 the library also read the padding of an ETI-NA stream wrong at
some of the places where a stream can start; the tests here found that.

DAB+ audio has 960 samples a frame. ADTS cannot say that (a player then
plays it 6.7 % too slow), and few players decode it right from LATM.

- Where libdvbdab was built with its transcoder, the DAB stages turn it into
  AAC-LC, for the services someone takes (the host tells them with
  `out_pids()`). Where it was not, they leave it in ADTS and tell the host
  once.
- A field of the address, `aac=adts`, `aac=latm` or `aac=lc`, can choose.
  `aac=lc+latm` (libdvbdab 2.11 or later) gives both: AAC-LC as the audio
  of a service, and the frames as they came, in LATM, as a second audio
  stream after it - for a host that turns them into something without loss
  (FLAC for its clients, say), while players that take the first audio
  stream play AAC-LC.
  It is an option of the stage (`decap_stage_t.options`), not part of what
  the stream is: a probe reports the address without it, and a host
  identifies the stream by its address without such fields
  (`decap_addr_identity()`). A chain that got the field stays the sub-mux it
  was, and a scan makes no second one beside it.

What libdvbdab logs, its errors and warnings, goes to the log of the host.

The DAB stages take their counters from libdvbdab
(`dvbdab_streamer_get_stats()`, 2.5.0 or later; without it they have no
`stats()`).

## Announcements: names for streams

The label `sap` tells for a stream is the session name of the description
(`s=`) and its information line (`i=`), "First · Radio One", or one of them
where the other is missing or the same. A session name of `-` means
that the session has no name (RFC 8866, 5.3).

A description is written in UTF-8 unless it names another character set
(`a=charset`, RFC 8866, 6.10). ISO-8859-1 is the one `sap` converts. In
all other cases a `?` replaces each byte that is not UTF-8, as the announcement
does not say which character it was meant to be.

A session names

- the stream that is its only audio or its only video, at its group and port
  (`pid=1001 229.0.0.1:10001`);
- its group without a port (`pid=1001 229.0.0.1`), when it has a video, audio
  in Opus or several streams: `rtp-av` takes such a session by its group. All
  its streams have to be at that group and in the same PID. Of several
  sessions at one group, the one announced first names it.

## H.264 and Opus in RTP

`rtp-av` takes the ports of one IPv4 multicast group as one service: the
video as it is, the audio as AAC-LC, because receivers know no Opus in a TS.
It is built with `make AV_LIBS=<how to link libavcodec> AV_CFLAGS=<its
headers>`. With a libavcodec without the Opus decoder the stage finds nothing
and does not open.

Nothing announces what a port carries. The payload types are dynamic ones, so
a port counts as H.264 or Opus only when its packets keep to the rules of that
payload format, one after the other (`plugins/rtp-av/rtp_av.h`). A video shows
its size only with a parameter set, which some senders repeat every 10 s; the
stage waits up to 12 s for it.

How the streams are timed:

- The TS starts when each stream had a sender report (RTCP), 8 s after the
  first stream at the latest. The reports put picture and sound exactly beside
  each other.
- Without a report, or with one that has no wall clock or a wall clock more
  than 5 s off that of the other stream, a stream is timed by when its packets
  come. A usable report that comes later corrects it.
- A sender that starts again goes on in the TS after the last packet of the
  one before, or where the other streams are by then, and its next report
  corrects that. The times in the TS never go back.
- The PCR is with the first audio stream, or with the video when there is no
  audio. When that stream ends, the PCR goes to one that is still there, with a
  new version of the PMT.
- The PCR is 0.7 s before the packets of its stream. A stream that arrives
  later than that one (pictures that come some time after their sound) would
  have its packets behind the PCR. The PCR is then held back until it is 0.2 s
  before the packets of that stream too, by 5 s at most, and stays there as
  long as the stream needs it. Nothing is buffered: a player that follows the
  PCR plays such a TS later by that much.
- When no stream has needed the PCR that far back for a minute, it goes back
  to 0.7 s slowly: it runs 0.5 % fast until it is there, or until a stream is
  within 0.3 s of it again.

One video and four audio streams go into the TS, at most. Audio nobody takes
(`out_pids()`) is not coded, but for the stream that has the PCR.
