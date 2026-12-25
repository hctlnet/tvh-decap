# Tests

`make check CASES=<file>` runs chains over captures and compares their
output, byte for byte, with what Tvheadend does today: the reference
programs `test/ref-*.c` call the same functions the way its sub-mux input
does. The cases file names the captures and the chains; the captures, and
the addresses in them, are not part of this project.

The other tests need no captures:

- `test/plugins.sh` checks the loader, the plugins, and what the stages do
  with streams made for a case (`test/mk*.py`: MPE, many groups, T2-MI, RTP
  audio, a pipe, DVB-NIP) and what they count of them, also of copies with a
  packet lost and a byte changed;
- `test/rtp-av.c` runs the TS side of `rtp-av` with a sender made for it,
  whose sources start again, stop, or tell wrong times, and checks the TS and
  how far picture and sound are apart. It has a stand-in for libavcodec, so it
  runs where that is missing (the plugin itself is checked by
  `test/plugins.sh` when it was built);
- `test/nip-parts.c` checks parts of `nip` that a stream reaches only after
  minutes or with many megabytes: MP4 fragments that point at the same bytes
  again and again, a guide of 200 files collected at once, a file exchanged
  while it is collected, a master playlist with 30 variants;
- `test/iq-source.c` checks the way of samples through packets, with their
  numbers across a retuning, a lost packet, and samples a host lost;
- the other `test/*.c` check the parsers and the GS source by themselves
  (`UNITS` in the Makefile).

## The cases file

```
<reference program> <capture> <its arguments> -- [<input>] <stage> [<address>] ...
side <capture> <arguments of ref-dab> -- [<input>] <stage> [<address>] ...
found <capture> <stage> <address> [<input>]
count <capture> <stage> <n> [<input>]
absent <capture> <stage> [<input>]
```

`<input>` are the options of `decap-run` that say what the capture is
(`--gs`, `--iq=<rate>:<Hz>`, `--via-ts`).

- The first form compares the output of a chain with that of the reference
  program.
- `side` compares what the last stage has beside its stream: the logos, file
  by file, and that there are some.
- `found` wants a find of the probe at an address that begins like the one
  given (`-`: at the single stream).
- `count` wants exactly n finds of the stage.
- `absent` wants none.
