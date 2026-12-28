# nip: a service of a DVB-NIP stream

DVB-NIP (ETSI TS 103 876) sends files to multicast groups with FLUTE
(RFC 6726): the playlists and segments of HLS presentations or the manifests
(MPD) and segments of MPEG-DASH ones, a DVB-I service list that names them,
their logos, and a content guide. `nip` takes the IP of
such a stream (the datagrams of the MPE PID or the GSE stream it is in) and
gives one service as a transport stream. A service is the FLUTE session its
segments come in, and its address is the group and port of that session:
`mpe pid=600 / nip 225.0.0.1:5001`.

## Segments

Segments of a TS go out as they are, by their numbers. MP4 fragments (H.264,
HEVC, AAC; video and audio in segments of their own, or both in the same
ones) become PES with the times of the fragments, in a TS with a PAT and a
PMT of its own. Pictures that are shown in another order than they are
decoded in have both a presentation time and a decoding time.

Of several variants, the stage takes the one it can make the most of (if there
are more than 16, only those with the highest rates count). Picture and sound
together come before the picture alone, and that before the sound alone,
according to the codecs the master playlist names and to what the
initialisation segment turned out to hold. Among equal ones it takes the one
with the highest rate, of those that have come by the time the first segment
goes out. From then on it keeps that variant, unless the master playlist no
longer names it and its own playlist stands still while that of another
variant goes on. The service then goes on with the other one.

A segment goes out when it arrived complete and its playlist lists it. Its
playlist also says whether it is encrypted: `EXT-X-KEY` applies to the
segments after it, and `METHOD=NONE` ends that. A service whose segments are
encrypted is found and reported, but nothing is made of them, as there is no
key to be had here. When the sender goes back to segments that are not
encrypted, the service goes on with the first of those.

## A segment that does not come

A sender may leave out the segments of one variant for a while. This was
seen with the highest variant of three, for up to 45 seconds, its playlist
standing still for part of that time while the lower ones went on.

With segments of a TS, the segment of the same number from another variant
then goes out in its place, the next lower variant first. The variants show
the same at the same time, in segments that start alike, so the stream goes
on without a gap, only in another picture size for those seconds.

- The choice is made when a later segment of any variant has arrived (the
  sender is past that number), so it is one segment late. The segment taken
  must start where the one before ended.
- A service also begins with another variant when that one has two segments
  and none of the chosen variant has come.
- The playlists of two variants need not count alike. How far apart their
  numbers are is learnt from segments of both that start at the same time.
- The continuity counters of the output are written anew, one per PID, so
  they run on across a change of variant.
- A number that no variant has is lost: it is counted and reported with what
  became of it, and the continuity counters jump, so that a receiver sees
  the gap. Numbers that jump ahead (no playlist has those in between) are
  one such gap.
- A file that does not come whole, or that no playlist lists, is given up
  after 90,000 datagrams of the stream (half a minute at 24 Mbit/s).
- MP4 fragments have no such replacement yet: one that does not come is a
  gap, marked by the continuity counters as well.

If the sound of MP4 fragments has a playlist of its own, its segments are
matched with those of the picture by their numbers. Where these do not fit,
because the sender numbers the two separately, the segment that starts with
the picture is taken, within half of its length.

## A sender that starts anew

A presentation that starts anew goes on with the first segment that is there,
and with the parameter sets of its new initialisation segment. The numbers of
its playlist begin again then, but a playlist that ends before the one read
last may also be an old edition that is sent once more. It is taken for a new
start when

- it has another name for a number that is known already, or
- its newest segment never went out, or came once more as another file, or
- the next edition goes on from it.

This also covers a sender that uses a few file names in turn: a segment is
identified by its name together with the file that came for it (its TOI and
its MD5, or its length). A playlist without segments says nothing, and the
service waits for the next one.

## Names

The SDT the stage writes has the name and the provider of the entry of the
service list whose manifest is the one of the session. A service the list
has no such entry for is named by the comment that follows the address of
its manifest in the service information file of the stream, where the
operator wrote one, else by its service description of 3GPP (TS 26.346: a
`multipart/related` file with a name for each manifest, the English one of
several), else by the directory of its manifest. Nothing is matched by the
likeness of names. A stream may send several files of service descriptions:
their names are kept side by side, and a newer description of a manifest
replaces an older one.

A name the host gives the stream (`info()`, "name") goes before all of
these; provider, logo and guide are still those of the service list.

## Guide

The content guide (TV-Anytime, named by the content guide manifest of the
stream) is written as an EIT schedule of the service (PID 0x12, actual TS).
It may be one document or many, for example one for each day or group of
services, and the manifest names them one by one or by their directory:

- the events of its `serviceIDRef`, in each language a programme is
  described in (four at most);
- with the short and the long synopsis, and the genre where it is of the
  DVB scheme (`urn:dvb:metadata:cs:ContentSubject`, the two nibbles of the
  content descriptor);
- events of a programme its document does not describe, or that has no title
  there, are left out;
- where events of two documents overlap, the one from the newer document
  counts;
- the schedule starts today (UTC; its first segment is the first three hours
  of today, as TS 101 211 has it). Events that ended before are left out,
  and the sections are made anew when the day changes.

The guide is large, and its carousel is slow (20 minutes a round where it was
measured). Its documents are put together from their symbols across all
receivers of the plugin in the process, also beyond the life of one of them,
and once one is complete it serves every service of the stream at once. When
the sender exchanges the guide, the old edition stays until something of the
new one was read. A document that came whole and cannot be read (parts of two
editions under one name) is collected anew.

Up to 256 documents of 16 MiB each are kept, 64 MiB of them at most for all
receivers. A document that has to wait gets room as soon as another one is no
longer used. One that nobody asked for in a day is dropped.

## Logo

The picture the service list names for the service goes to the host through
`side()`, when the service is known and once more some segments later (a
host may not have had the service the first time).

## MPEG-DASH

An MPD (ISO/IEC 23009-1, the DVB profile of ETSI TS 103 285) is read as a
master playlist: the video representations of its first period are its
variants (the audio ones, when it has no video), the audio representations
its audio renditions, each known by the address of the MPD with `#` and its
id behind it. Over FLUTE the segments come as files and are not asked for, so
the list of a representation is what the file delivery tables told so far:
a file whose address the segment template of a representation makes
(`$RepresentationID$`, `$Bandwidth$`, `$Number$` or `$Time$`) is one of its
segments, and the number (or time) in the address is its place. From there
on a representation goes the way of a media playlist of HLS.

The audio of a video segment is the segment of the same number. With
`$Time$` there are no numbers, and each representation counts in its own
time base: it is the one that starts nearest, within half a segment.

Nothing tells that a sender began its numbers anew. It is taken to have
done so when a table lists another file for a segment that was listed
already (by its Content-MD5, else its length), when a number is far behind
all that are known, or when segments before the newest one come one after
the other: two whose files are younger than that of the newest one, four
otherwise. The segments until then are lost. Any representation of the MPD
can show this, not only the one the service plays.

A table that lists old segments again is not a restart. The list of a
representation keeps 64 segments, and the 128 before them are remembered by
their files: the same file under its number changes nothing, another file
is a restart. A segment that a table lists late is not a restart either,
when both its number and its file (by the TOI) lie between those of two
segments that are known. A table that lists more than 192 segments of a
representation is beyond this.

A service that comes as both, HLS and DASH of the same segments in one
session (SES on 19.2E sends each of its services so), is one service: a probe
tells it as HLS and says that it comes as DASH too, and a run takes HLS -
with the option `format=dash` in the address (`nip 224.0.48.21:48021;format=dash`)
it takes DASH. Which of the two is seen first is by chance: the kind asked
for takes the place of the other one as long as nothing went out.

## Probe

A service is found as soon as its master playlist (or MPD) and a media
playlist with segments (or a segment of a representation) have come, and
found again when its name changes.

A probe also tells the carriers the network information file of the stream
describes (ETSI TS 103 876 8.4.2: the NIP streams of the network, with their
delivery parameters - those of DVB-S2, DVB-S2X and DVB-T2), each as a find
with `DECAP_FOUND_CARRIER` that is told only, and again when it is described
otherwise: `carrier=12441000V` with the line "DVB-NIP carrier: DVB-S2X
12441.000 MHz V 27.5 MS/s, GSE in input stream 0". A stream in MPE gives the
ids of its transport stream and its service (`carrier=12206980H:17702`), one
of another network than the stream's own says so. The service list
comes every few seconds, later than the playlists, and a host ends a probe
that finds nothing new for a while.

## File delivery tables

An instance of a file delivery table is sent many times and read once. It is
known again by its number together with the files it lists, not by its
number alone: a sender that starts anew gives numbers it used before to other
tables. (Its time of expiry changes with every sending, and is not looked
at.)

## Senders differ

Two senders were seen, and both are read:

- The master playlist of a presentation comes in the session of its
  segments, or in a session of its own. A presentation is its master
  playlist and the media playlists that names, wherever they come, and the
  address of the service is the session with the segments of the variant
  taken.
- A file delivery table says how a file is cut (`FEC-OTI-...`), or leaves
  that to the packets of the file (`EXT_FTI`), as it does the length of a
  compressed file it gives no `Transfer-Length` for.
- A file is one source block, or several (RFC 5052, 9.1).
- The TOI has 16 bits or 48.
- A stream has one service list or several. A list gives the manifest of a
  service in a `URI` element, or as the text of its
  `IdentifierBasedDeliveryParameters`.
- The schedules of the guide refer to a service by its
  `ContentGuideServiceRef`, or by its `UniqueIdentifier` where it has none.
- The content guide manifest names a document, or the directory its
  documents are in (and a document may be sent with a gzip content
  encoding).

## What the stream cannot tell

FLUTE numbers the symbols of a file, not the files of a session, and the IP
identification of the sender is no counter: a file that is never sent leaves
no gap in any number. Whether something was lost on the way to the stage,
the `mpe` stage counts (the continuity of the PID, the CRC-32 of each
section); that a segment is missing, the playlist tells.

## Limits

- No presentation without a master playlist (a media playlist alone as the
  manifest).
- Of DASH, the first period and segment templates only (no SegmentList, no
  SegmentBase); no subtitles (of HLS or of DASH).
- No FLUTE session with a FEC code.
- Sound in transport stream segments of its own (an audio rendition of HLS)
  is not put into the transport stream of the picture. The log says so.
- Of MP4 fragments, no codecs other than H.264, HEVC and AAC. A service with
  another audio codec goes out without sound, and one with another video codec
  as a radio service.
- A service whose list entry names another manifest than the one that is
  sent is not linked to that entry (no logo, no guide).

## The code

`plugins/nip` needs zlib (for a FLUTE content encoding) and nothing else. Its
parts stand on their own: `flute.c` the receiver, `hls.c` the playlists,
`dash.c` the MPD, `mp4.c` the fragments, `guide.c` TV-Anytime and the EIT,
`nipstore.c` the files kept for all receivers.

For the tests, `test/mknip.py` makes a small stream of all of that and
`test/mknipcase.py` streams with one irregularity each: a sender that starts
anew in the middle, an empty playlist, segments that are encrypted for a
while, a guide in many documents. Both are built from `test/niplib.py`, which
sends files by FLUTE and makes TS segments and MP4 fragments.
`test/nip-parts.c` checks the reader of the fragments, the file store and the
playlists by themselves.
