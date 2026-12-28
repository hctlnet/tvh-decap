# The interface

How a stage and its host work together: the two headers, the kinds of
streams, the optional functions a stage may have, and how plugins are loaded.
The stages themselves are described in [stages.md](stages.md).

## Overview

Stages are written against one header, `include/tvh_decap.h`. It uses no
Tvheadend types: a stage is plain computation.

The calls to one instance never overlap, but they need not all come from the
same thread. A host may open and close an instance on another thread than the
one that feeds it, and may hold its own locks while doing so. Therefore:

- `open()` and `close()` do not block;
- `close()` produces no output: `out()` is only ever called from within
  `feed()`.

The host structure a stage is opened with stays valid until the stage is
closed.

A host gets the stages through `include/tvh_decap_host.h`: those built into
the library and those of plugins.

## The kinds of streams

| Kind | What a unit is |
| --- | --- |
| `DECAP_TS` | transport stream packets, a multiple of 188 bytes |
| `DECAP_GS` | one baseband frame, header first, with the number of its stream |
| `DECAP_IP` | one IP datagram |
| `DECAP_IQ` | a piece of any length of the I/Q samples of a window of the spectrum, with a description: the centre frequency, the sample rate, the number format |

### I/Q samples

IQ is the kind for what a software defined radio delivers: the samples of a
window of the spectrum. No stage of this library takes IQ. The receivers are
a separate plugin, tvh-decap-air (a DAB block as ETI frames in a TS, FM and
AM stations). The kind, and the way it travels through a host, are part of
the interface all the same.

Each unit carries a `decap_iq_t` that says:

- where in the spectrum the window is, so that a station in a window with
  several can be addressed by its frequency;
- the number of its first sample, counted from the start of the stream
  across all windows, lost samples included. A stage that receives
  `DECAP_UNIT_GAP` can tell from it how long the gap was; audio, for
  example, can go on with silence of that length.

A host that passes streams around as TS packets, as Tvheadend does, carries
the samples in them with `src/iq_source.c`: a packer on the side of the
radio, a source on the side of the stages, and the packets of PID 0x10f
(`DECAP_IQ_PID`) between them.

- Every 64th packet begins with a header of 24 bytes that describes the
  samples and gives the number of the first one; it holds 160 bytes of
  samples, the other packets 184.
- The continuity counter shows lost packets, and the number in the next
  header how many samples are missing. The first unit after a loss has
  `DECAP_UNIT_GAP`.
- Samples a host loses before the packer (the buffer of a receiver ran
  over) it reports with `decap_iq_packer_skip()`. They are counted, and the
  next packet starts a block with a header, so that the jump reaches the
  stage.

## What a stage reports besides its stream

### Reception: `signal()`

A stage that demodulates reports its reception with `signal()`, an optional
function (`decap_signal_t`): whether it is locked to a signal, the signal to
noise ratio, the code bits received and corrected, the blocks received and
lost. These are the figures a tuner gives about its signal. A host asks from
time to time and shows them as it shows those of a tuner; `decap-run` prints
them at the end of a chain.

### Counters: `stats()`

With `stats()`, also optional, a host asks a stage what it has counted at its
address since `open()` (`decap_stats_t`). The host asks from time to time,
from the thread that feeds the stage:

- `in` and `out`: the units taken and given;
- `lost`: units the stage knows were lost before it. A host may take these as
  a measure of the reception;
- `errors`: units it dropped itself, because they were broken or because it
  could not hand them on;
- `resyncs`: the times it lost its framing and found it again.

A host shows these beside the errors of a stream; `decap-run` prints them for
each stage at the end of a chain. Each stage counts in units of its own:

| Stage | in | out | lost | errors | resyncs |
| --- | --- | --- | --- | --- | --- |
| `bbf-ts` | frames of its stream | TS packets | gaps reported by its input after its first frame (one each: the input does not say how many frames) | frames with a bad header, a data field longer than the frame, or an invalid user packet length | its user packets back in step |
| `gse` | GSE frames of its stream | IP datagrams | gaps, as `bbf-ts` | PDUs with a wrong CRC-32, far longer than their total length or without room for their fragments; data that was no GSE packet; frames dropped for a wrong checksum of their own ([stages.md](stages.md#gse-frames-with-a-checksum-of-their-own)) | GSE-HEM: its packets found again at SYNCD |
| `mpe` | datagram sections | IP datagrams | sections cut short by a continuity error (or by a pointer field beyond the payload) | sections with a wrong CRC-32 or a length that does not fit | - |
| `udp-ts` | datagrams of its group | TS packets | - | datagrams of its group without TS packets | - |
| `t2mi` | T2-MI packets (the good ones of the selected stream, and those with a wrong CRC) | BBFrames | T2-MI packets missing by their counter | T2-MI packets with a wrong CRC | the start of a packet found again |
| `pid-ts` | packets of its PID (not scrambled, without TEI) | TS packets of the pipe | packets of its PID missing by the continuity counter (those it dropped for TEI included) | - | the TS of the pipe found again by its sync bytes |
| `dab-*` | ETI frames (dropped ones included) | TS packets | frames missing by their counter; EDI frames with lost fragments | frames with a wrong CRC of the header or the data | ETI-NA: frame sync searched for anew |
| `rtp-mpa` | datagrams of its group | TS packets | - | incomplete UECP frames in the serial data | - |
| `rtp-av` | datagrams of its group | TS packets | RTP packets missing by their sequence numbers | pictures' parts left out because a fragment is missing, audio packets the decoder refused, gaps in the audio | - |
| `sap` | - | - | - | - | - |
| `ext` | datagrams of its group | TS packets | - | datagrams that reached no command, because none was running or it did not read fast enough | the packets of the command found again after bytes that were no packets |
| `nip` | FLUTE packets of the stream (all its sessions) | TS packets | segments of its service that did not arrive complete; files given up for lack of room | FLUTE packets whose header or place in their file does not fit | - |

### Data beside the stream: `side()`

What a stage has beside its stream reaches the host through `side()`, an
optional function like `in_pids()`. The host calls it once after `open()` and
then receives each item once, and again whenever it changes.

For now the only item is the logo of a service of the TS the stage makes
(`DECAP_SIDE_SERVICE_LOGO`: the service id, the image file as it was sent,
its type and size). The DAB stages provide it, from the programme guide of
the ensemble. A host that does not call `side()` gets nothing, and the
library then keeps no images. The slides of a DAB station need no such path:
they are in the RDS stream of its service.

Functions such as `side()` were added to `decap_stage_t` over time.
`DECAP_STAGE_HAS(stage, side)` tells whether a stage has one, also when its
plugin was built before the function was added.

### Made-up ids, start time, wrappers

A stage that builds its TS writes a PAT and an SDT, and so needs ids that
the signal does not provide. It says which ones it made up in `made`
(`DECAP_MADE_TSID`, `DECAP_MADE_ONID`), and a host shows such an id as
absent. The DAB stages make up the original network id only: the transport
stream id of their TS is the id of the ensemble.

A stage may also unpack nothing at all. The probe of `sap` tells the names of
other streams, and its `open()` takes no address. Such a stage has
`DECAP_MADE_NOTHING` in `made`: a host lets it probe, but does not offer it as
a part of a chain.

A stage that does not deliver at once says in `start_ms` how long it may take
from its first input to its first packet: a receiver that has to find its
signal, or a program started for the stream (`ext`: 30 s). A host that checks
whether anything arrives at all, such as a scan, waits that long before it
concludes that nothing does.

A find may carry `DECAP_FOUND_WRAP`: the TS the stage gives there only wraps
what a stage after it unpacks, such as the frames of a DAB ensemble that a
receiver hands on. A host keeps looking inside it, but makes no mux of that
find alone: the ensemble is found at the chain of both stages.

A find with `DECAP_FOUND_CARRIER` is no stream of the input but a carrier of
the broadcast network as the input describes it - the network information
file of DVB-NIP (ETSI TS 103 876 8.4.2) does it as a NIT does. Its field
`carrier` (`decap_carrier_t`) says what a tuner needs: the system, the
position of the satellite, frequency, polarisation, symbol rate, modulation,
code rate, roll-off, the input stream, the scrambling sequence index, and
for a stream in MPE the ids of the transport stream and of the service. Its
address is a key of the carrier that no stage opens (`carrier=12441000V`),
its label the provider. It always carries `DECAP_FOUND_TOLD` as well, so a
host built before carriers were told lists it and makes nothing of it; a
host reads `carrier` only with the flag (a plugin built before it was added
does not have the field). What a host makes of it is its own: tvheadend
treats it as an entry of a NIT - a new mux when the network discovers muxes
and the position is the one of the network.

### Options in an address

A field of an address may be an option of the stage rather than part of what
the stream is (`decap_stage_t.options`; the `aac=` of the DAB stages and the `format=` of
`nip` are such).
A probe reports addresses without such fields, and a host identifies a
stream by its address without them (`decap_addr_identity()`). A chain that
was given an option therefore stays the same sub-mux. See
[stages.md](stages.md#dab).

## Plugins

A plugin is a shared library that exports `tvh_decap_stages()`. A host loads
the libraries of a directory in alphabetical order (`decap_plugins_load()`)
and gets their stages beside the built-in ones.

The ABI is 4 (`TVH_DECAP_ABI`). Version 4 gave an IQ unit the number of its
first sample, and a stage `stats()`. A stage is refused when:

- it was built for another ABI (a plugin built for 3 has to be rebuilt);
- it lacks a function every stage must have;
- its name cannot be stored in a chain: anything but lower case letters,
  digits and `-` (no blank, no tab, no `/`, not empty);
- a stage of that name is already there. A plugin replaces nothing, and the
  log line of the library says where the other stage comes from.

The host gets one log line per library, with the number of stages it added
and every reason a stage was not added. Its level is as in syslog: 6 when all
stages of the library were added; 4, a warning, when the library did not load
(for example because a library it needs is gone after an update) or a stage
of it was refused.

The plugins of this project are the directories in `plugins/`: `dab` (three
stages), `ext`, `nip`, `rtp-av`, `rtp-mpa`, `sap` and `t2mi` (two stages:
`t2mi` and `pid-ts`). In each, `stage.c` has the stages and the other files
what only they need: how MPEG audio is carried in RTP is known in
`plugins/rtp-mpa` and nowhere else. From the library a plugin takes
`src/stage_util.c` (addresses, the UDP payload of a group, the clock of the
host; it needs nothing but libc), `src/crc32.c` and what its entry in the
Makefile names (`PLUGIN_SRC`: the writer of a TS, `src/tsmux.c`, for `nip` and
`rtp-av`; RTP, `src/rtp.c`, for `rtp-av`); the link fails when a symbol is
missing. Nothing of a plugin is visible but `tvh_decap_stages()`
(`plugins/plugin.map`), also nothing of a library linked in statically.

A plugin may as well be a project of its own, built against the installed
headers and installed into the plugin directory, as tvh-decap-air is.

## Building a host against it

`make install PREFIX=<prefix>` installs the library (static, position
independent), `tvh_decap.h` and `tvh_decap_host.h`, the plugins, `decap-run`
and a pkg-config file. `pkg-config --cflags --libs tvh-decap` gives what a
host needs to build, and `pkg-config --variable=plugindir tvh-decap` the
directory of the plugins built with it.

A host takes the stages from `tvh_decap_host.h`. The same header has the GS
source for the packets of the Neumo driver, and the packer and source for
I/Q samples.
