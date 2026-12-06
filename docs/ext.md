# ext: an external command

Some streams can only be decoded by software of their maker, such as an FM
multiplex signal in MicroMPX. `ext` hands the UDP datagrams of one multicast
group to a command and takes the transport stream the command makes of them.

## Commands

The commands are the executable files of one directory: the one named by the
environment variable `TVH_DECAP_EXT_DIR`, or else
`<prefix>/libexec/tvh-decap/ext`. Nothing in a signal decides what is run:
the name in an address is made of letters, digits, `_` and `-`, and names a
file in that directory.

- **Arguments and environment.** The command is started with the group and
  the port as its arguments. Its environment has what is known of the
  stream: `TVH_DECAP_SERVICE`, the name of the service the stream belongs to
  (where the host knows it), and `TVH_DECAP_PROVIDER`, a provider for the
  services the command makes. That is the provider of this service where its
  mux names one, else the one its format gives. Both may come from a signal,
  so a command quotes them. A command that makes its TS with ffmpeg passes
  them on as `service_name` and `service_provider`, and the host reads them
  like those of any service.
- **Input and output.** The command reads the datagrams from its standard
  input, each after two bytes with its length (high byte first), and writes
  the transport stream to its standard output. Its packets go out as long as
  they are in step; bytes between them that are no packets are skipped
  (counted as a resync in `stats()`). Out of step, at the start and after
  such bytes, a packet only counts when the next one follows it: the first
  packet of a command goes out when its second one is there, and a line of
  text before it is not taken for a packet.
- **Error output and signals.** The error output of the command goes
  nowhere: a command that wants a log writes one. Its signals are as a shell
  sets them (none blocked or ignored), whatever the threads of the host have.
- **Start.** The command is started with the first datagram of its group, by
  the thread that feeds the stage, and gets SIGTERM when that thread ends. A
  host that ends or dies without closing the stage takes the command with
  it.
- **End.** Nothing the host has open is passed on to the command. When the
  stage closes, the input of the command ends and its process group gets
  SIGTERM, and SIGKILL two seconds later if anything of it is left (a host
  that ends waits that long). What the command writes after its input ended
  is not taken: a stage gives nothing from `close()`. A command that ends by
  itself is started again with the next datagram, but not sooner than five
  seconds after its last start.
- **Speed.** A command that does not read fast enough loses whole datagrams,
  never parts of one. How many it lost is reported when it stops.

## Formats

A **format** is a kind of stream and the name of the command that decodes
it. A few lines describe it:

    info FM multiplex in MicroMPX
    provider MPX
    0 03
    8 7f80

- `info` is what a find of the format is called.
- `provider` is the provider of what comes out, where the service the stream
  belongs to has none.
- Each line with a number gives the bytes (in hex) every datagram has at
  that offset of its UDP payload.

A group whose first 16 datagrams all have these bytes is found as
`<group>:<port>;cmd=<name>`.

The formats come from two places:

- The formats the stage knows by itself are the entries of one table
  (`ext_builtin` in `plugins/ext/stage.c`), in these lines. One more kind of
  stream is one more entry there. MicroMPX is the first.
- A file `<name>.match` in the directory of the commands, with the same
  lines, describes a format the stage does not know, or takes the place of
  the built-in entry of that name. Blanks at the end of a line and a `#`
  comment after its bytes are ignored. A file with any other line is left
  out, and the host is told once. The files are read in alphabetical order:
  a group that matches two formats takes the first (and the host is told).

Where the command of a format is not installed, its groups are only reported
(`DECAP_FOUND_TOLD`): the find says what the stream is and that nothing
decodes it, and a host lists it but makes no mux of it. So a format may be
there just to name a kind of stream.
