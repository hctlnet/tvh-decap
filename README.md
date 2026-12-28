# tvh-decap

tvh-decap unpacks broadcast streams that travel inside other streams, so that a
TV server can treat what it finds like any other multiplex. A **stage** turns one
kind of stream into another, for example:

- the baseband frames of a DVB-S2 transponder into the transport stream of one
  of its input streams;
- the MPE sections of a PID into IP datagrams;
- the datagrams of a multicast group into the transport stream they carry.

Stages form **chains** from what a tuner delivers to a transport stream:

```
bbf-ts stream=5 / t2mi pid=4096 / bbf-ts stream=0     # a T2-MI PLP inside an input stream
mpe pid=7021 / nip 225.80.232.177:50044                 # a service of a DVB-NIP stream
gse / udp-ts 239.1.2.3:1234                             # a TS in UDP in GSE
```

Every stage also has a **probe**, which finds what a stream holds: the input
streams of a transponder, the multicast groups in a PID, the services of a
DVB-NIP stream. A host uses the probes to discover chains, and the stages to
receive them. A probe can also tell carriers that a stream describes, such as
the NIP streams of a DVB-NIP network, for the host to tune.

tvh-decap was written for tvheadend-ng, a line of Tvheadend in which such streams
are sub-muxes. It does not depend on Tvheadend:

- the interface is a C header;
- a stage is plain computation (only `ext` starts a process);
- `decap-run` runs chains and probes over capture files from the command line.

## Stages

| Stage | From → to | For |
| --- | --- | --- |
| `bbf-ts` | GS → TS | input streams of multistream DVB-S2/S2X transponders; TS in normal and generic BBFrames |
| `gse` | GS → IP | Generic Stream Encapsulation, including GSE-HEM |
| `mpe` | TS → IP | multiprotocol encapsulation (DSM-CC datagram sections) |
| `udp-ts` | IP → TS | a TS in UDP multicast: plain, in RTP, or behind a header of the sender |
| `t2mi` ¹ | TS → GS | T2-MI, one stream per PLP |
| `pid-ts` ¹ | TS → TS | a TS piped in a PID (data piping, EN 301 192), optionally descrambled with a given BISS-1 key |
| `rtp-mpa` ¹ | IP → TS | MPEG audio or AAC in RTP, with RDS from UECP frames |
| `rtp-av` ¹ | IP → TS | H.264 video and Opus audio in RTP, each on a port of its own of a multicast group; the audio comes out as AAC-LC |
| `sap` ¹ | – | SAP/SDP announcements that name the streams of a sender |
| `dab-edi`, `dab-eti`, `dab-tsni` ¹ | IP/TS → TS | DAB ensembles as EDI, ETI-NA or TS NI, through [libdvbdab](https://github.com/hctlnet/libdvbdab); the option `aac=` chooses how DAB+ audio comes out |
| `ext` ¹ | IP → TS | an external command, for formats that only their maker's software decodes (such as MicroMPX) |
| `nip` ¹ | IP → TS | DVB-NIP (ETSI TS 103 876): HLS and MPEG-DASH services over FLUTE, with names, logos and an EIT schedule from the content guide; the carriers of its network information file |

¹ a plugin (a shared library in `plugins/`); the others are part of the library.

GS is a stream of baseband frames, TS a transport stream, IP a stream of IP
datagrams. A fourth kind, I/Q samples of a software defined radio, has its
receivers in a separate plugin:
[tvh-decap-air](https://github.com/hctlnet/tvh-decap-air) (DAB, FM, AM).

## Requirements

- a C compiler (C11 with GNU extensions) and GNU make; Linux with glibc or
  musl;
- [libdvbcsa](https://code.videolan.org/videolan/libdvbcsa), for the `t2mi`
  plugin (its `pid-ts` stage descrambles BISS);
- zlib, for `nip`;
- optional: [libdvbdab](https://github.com/hctlnet/libdvbdab) 2.9.1 or later,
  for the DAB plugin (2.11 or later for `aac=lc+latm`);
- optional: libavcodec with its Opus decoder and AAC encoder, for `rtp-av`;
- Python 3, for the tests.

## Building

```sh
make                                  # library, decap-run and plugins
make DVBDAB=/opt/dvbdab               # also the DAB plugin (the prefix libdvbdab is installed in)
make AV_LIBS="$(pkg-config --libs libavcodec libavutil)" AV_CFLAGS="$(pkg-config --cflags libavcodec)"  # also rtp-av
make CSA_PREFIX=/usr                  # libdvbcsa elsewhere than /usr/local
make check                            # the tests
make install PREFIX=/usr/local
```

`make install` puts these files under the prefix:

| Path | What |
| --- | --- |
| `lib/libtvhdecap.a` | the library: static, position independent |
| `include/tvh-decap/tvh_decap.h`, `tvh_decap_host.h` | the headers for stages and hosts |
| `lib/tvh-decap/plugins/*.so` | the plugins |
| `bin/decap-run` | the command line tool |
| `lib/pkgconfig/tvh-decap.pc` | `pkg-config --cflags --libs tvh-decap`, `pkg-config --variable=plugindir tvh-decap` |

`ext` looks for its commands in `<prefix>/libexec/tvh-decap/ext`, or in the
directory named by `TVH_DECAP_EXT_DIR`.

## decap-run

```sh
build/decap-run --plugins build/plugins --stages
build/decap-run --plugins build/plugins --gs --probe capture.ts
build/decap-run --gs capture.ts bbf-ts mpe pid=512 udp-ts 239.1.2.3:1234 > inner.ts
build/decap-run --side logos capture.ts dab-tsni pid=7031 > ensemble.ts
build/decap-run --plugins build/plugins --plugins <other plugins> --iq=2048000:223936000 --probe window.cu8
```

- **`--probe`** prints what the stages find, as a tree. Every find is opened,
  and its output goes to the probes of the stages that take it.
- **Without `--probe`**, the arguments after the file are a chain, and the
  output of its last stage goes to stdout. At the end, each stage prints what
  it counted. `--side <dir>` writes to files in that directory what the last
  stage has beside its stream, such as logos.
- **The input** is a TS file by default:
  - with `--gs`, a capture of the Neumo driver, with the BBFrames of a
    transponder in the packets of PID 0x10e;
  - with `--iq=<rate>:<Hz>`, a file of samples as `rtl_sdr` writes it, taken
    at that rate around that frequency. `--via-ts` then sends the samples
    through TS packets first, the way a host does.
- **`--plugins <dir>`** loads the plugins of a directory, and may be given more
  than once.

## Using it in a host

A host gets everything through `tvh_decap_host.h`:

- the registry of stages, built-in and from plugins (`decap_plugins_load()`);
- the GS source for the packets of the Neumo driver;
- the packer and source that carry I/Q samples through TS packets.

Stages and plugins are written against `tvh_decap.h`. The ABI is 4
(`TVH_DECAP_ABI`); a plugin built for another ABI is refused when it is loaded.
The version of the library is 0.10.0.

The rules of the interface are set out in [docs/interface.md](docs/interface.md):
- which calls may come from which thread, and what may block;
- the optional functions a stage may have: `signal()`, `stats()`, `side()`,
  `in_pids()`, `out_pids()`;
- options in an address, which change how a stream comes out and not which
  stream it is (`decap_stage_t.options`);
- carriers told by a probe (`DECAP_FOUND_CARRIER`);
- how plugins are loaded and checked.

## Documentation

- [docs/interface.md](docs/interface.md): the interface between stages and a
  host
- [docs/stages.md](docs/stages.md): each stage, its address and its probe; GS
  input from the Neumo driver; DAB; data piping and BISS; H.264 and Opus in
  RTP
- [docs/nip.md](docs/nip.md): DVB-NIP: what is read, how missing segments are
  handled, names, guide and logos
- [docs/ext.md](docs/ext.md): external commands and the formats that select
  them
- [docs/testing.md](docs/testing.md): the tests and the format of the cases
  file
- [docs/tested-streams.md](docs/tested-streams.md): the streams by satellite the
  stages were tested with (DVB-NIP, TS in UDP, TS piped in a PID, T2-MI, MicroMPX,
  audio in RTP); the DAB ensembles are listed in libdvbdab

## Limits

- `nip` reads HLS presentations with a master playlist, and of an MPEG-DASH
  presentation the first period. It does not read FLUTE sessions with a FEC
  code. When a segment of MP4 fragments is missing, no other variant takes
  its place.
- `pid-ts` was tested with streams made from real ones, not with a real
  carrier.
- Breaking a key is no part of this: BISS descrambling needs the key the
  operator shares.

## Where the code comes from

The parsers for BBFrames, GSE and MPE, and the parts of `rtp-mpa` and `t2mi`,
come from a [Tvheadend fork](https://github.com/hctlnet/tvheadend) (main
[`d3142b13d`](https://github.com/hctlnet/tvheadend/tree/d3142b13d)), where they had no Tvheadend
dependency, and so does the rule of `src/gs_source.c` that tells a frame
counter from input streams. They have changed since. `test/orig/` keeps the
original files for the reference programs of the tests.

New in this project:
- the headers;
- the stages (`src/stage_*.c`, `plugins/*/stage.c`);
- the registry and plugin loader (`src/registry.c`);
- the samples in packets (`src/iq_source.c`);
- `decap-run`.

## License

GPL-3.0-or-later, as Tvheadend. See [COPYING](COPYING).
