/*
 *  tvh_decap.h - stages that unpack one kind of stream into another
 *
 *  Copyright (C) 2026 L-S-D
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#ifndef TVH_DECAP_H
#define TVH_DECAP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * A stage turns one kind of stream into another: the BBFrames of a
 * transponder into the TS of one of its input streams, the MPE sections of a
 * PID into IP datagrams, the datagrams of a multicast group into the TS they
 * carry, the samples of a receiver into the TS of a radio station. A chain of stages leads from what a tuner delivers to a transport
 * stream. No tvheadend headers, no locks: a stage is plain computation.
 *
 * The calls of one instance come one after the other, never at once, but
 * not all from one thread: a host may open and close an instance on another
 * thread than the one that feeds it, and with its own locks held - open()
 * and close() do not block (a stage that starts a program does so in
 * feed()). The host given to open() or probe_open() is valid until the
 * close() or probe_close() of that instance, not beyond it (a host may give
 * each instance one of its own); what a callback gets is valid during the
 * call only.
 */

#define TVH_DECAP_ABI 4

typedef enum {
  DECAP_TS = 1,           /* transport stream packets, 188 bytes each */
  DECAP_GS = 2,           /* baseband frames, header first, one a unit */
  DECAP_IP = 3,           /* IP datagrams, one a unit */
  DECAP_IQ = 4,           /* I/Q samples of a window of the spectrum, as a
                           * receiver takes them; a unit is a piece of any
                           * size, whole samples */
} decap_kind_t;

/* what the samples of an IQ unit are of */
typedef struct decap_iq {
  uint64_t centre_hz;     /* the frequency in the middle of the window */
  uint32_t rate;          /* samples a second: the width of the window */
  int      format;        /* DECAP_IQ_CU8 */
  uint64_t sample;        /* the number of the first sample of the unit,
                           * counted from the start of the stream (its first
                           * window: the window changes do not reset it), the
                           * samples lost before it counted too: a stage sees
                           * from it how long a gap was */
} decap_iq_t;

#define DECAP_IQ_CU8 1    /* I and Q in turn, an unsigned byte each (127.5 is 0):
                           * a sample is 2 bytes */

#define DECAP_UNIT_GAP 1  /* something was lost before this unit */
#define DECAP_UNIT_PLP 2  /* GS: the stream of the frame is a PLP of a DVB-T2
                           * signal, not an input stream of a transponder */

typedef struct decap_unit {
  const uint8_t *data;    /* valid during the call only */
  size_t         len;     /* TS: a multiple of 188 */
  int            stream;  /* GS: the ISI or PLP of the frame, -1 a single stream */
  uint32_t       flags;
  const decap_iq_t *iq;   /* IQ: what the samples are of (it may change from
                           * unit to unit: the receiver was retuned); NULL else */
} decap_unit_t;

#define DECAP_FOUND_TOLD 1 /* told only: the stage knows what it is, and open()
                            * would not make anything of it here (ext: no
                            * command for it is installed). A host lists
                            * it and makes no mux of it */

#define DECAP_FOUND_WRAP 2 /* what the stage gives at this address is a TS
                            * only as a wrapper for what a stage after it
                            * unpacks (the frames of a DAB ensemble a receiver
                            * hands on): a host goes on looking in it, and
                            * makes no mux of the find alone */

#define DECAP_FOUND_NAME 4 /* no stream: a name that the input gives another
                            * stream of the mux it is in (an announcement
                            * beside the streams, as a table of a TS names its
                            * services). address: the addresses of the stages
                            * that lead to that stream from the mux down, a
                            * space between ("pid=1001 229.0.0.1:10001");
                            * label: the name. The host calls what it makes of
                            * that stream so, and tells the stage that makes
                            * it (info(), "name"). Told again when the name is
                            * another */

#define DECAP_FOUND_CONTENT 8 /* the field content is there: a host reads it
                               * only then (a plugin built before it was
                               * added does not have it) */

#define DECAP_FOUND_CARRIER 16 /* no stream of the input: a carrier of the
                                * broadcast network, as the input describes it
                                * (the NIF of DVB-NIP, ETSI TS 103 876 8.4.2,
                                * as a NIT does it) - the field carrier says
                                * it, and a host reads it only then. Always
                                * with DECAP_FOUND_TOLD: a host built before it
                                * lists it and makes nothing of it. address: a
                                * key of the carrier, no stage opens it
                                * ("carrier=12441000V", "-<stream>" behind it
                                * for an input stream, ":<sid>" for a service
                                * with MPE); label: its provider */

/* a carrier a stage tells (DECAP_FOUND_CARRIER): what a tuner needs for it,
 * as far as the input says it */
typedef struct decap_carrier {
  const char *system;     /* "DVB-S", "DVB-S2", "DVB-S2X", "DVB-T2" */
  int         orbital;    /* satellite: tenths of a degree, east positive;
                           * DECAP_ORBITAL_NONE not said */
  uint32_t    frequency;  /* kHz */
  char        polarisation; /* 'H', 'V', 'L', 'R'; 0 not said */
  uint32_t    symbol_rate;  /* symbols a second; 0 not said */
  const char *modulation; /* "QPSK", "8PSK", "16APSK", "32APSK"; NULL not said */
  const char *fec;        /* "3/4", "9/10"; NULL not said */
  int         rolloff;    /* percent: 5, 10, 15, 20, 25, 35; 0 not said */
  int         stream;     /* the input stream (ISI) or PLP; -1 none (a single one) */
  int         pls_code;   /* the scrambling sequence index (gold code); -1 not said */
  int         ts_ids;     /* onid, tsid and sid are those of a transport stream:
                           * the stream is MPE in a service of it */
  uint16_t    onid;
  uint16_t    tsid;
  uint16_t    sid;
  int         actual;     /* of the network the input is part of; 0 another
                           * network it names */
} decap_carrier_t;

#define DECAP_ORBITAL_NONE (-32768)

/* what a probe found in its input */
typedef struct decap_found {
  const char *address;    /* for open(): "pid=512", "stream=1", "239.1.2.3:1234";
                           * never NULL ("" for the single stream), no "/" in it:
                           * a host stores a chain as "<name> <address>/..." */
  const char *label;      /* for the name of a mux: "ISI 1", an ensemble, the address */
  const char *info;       /* one line on what it carries, NULL none */
  uint32_t    flags;      /* DECAP_FOUND_... */
  /* with DECAP_FOUND_CONTENT: what the stream carries for the most part, as
   * one word in lower case - for the type column beside the title of the
   * stage ("MPE · TelliCast"); NULL not known. Of IP: "ts", "rtp",
   * "rtp-ts", "edi", "rtcp", "tellicast"; "dvb-nip": a DVB-NIP stream (it
   * has the announcement channel of ETSI TS 103 876, whatever its share) */
  const char *content;
  /* with DECAP_FOUND_CARRIER: the carrier (valid during the call only) */
  const decap_carrier_t *carrier;
} decap_found_t;

/* what a stage has beside its stream: for now the logo of a service of the
 * TS it makes */
typedef enum {
  DECAP_SIDE_SERVICE_LOGO = 1,
} decap_side_kind_t;

typedef struct decap_side {
  decap_side_kind_t kind;
  uint32_t       service;  /* the service of the output TS it is of (its service id) */
  const char    *mime;     /* "image/png", "image/jpeg" */
  int            width;    /* pixels, 0 not known */
  int            height;
  const uint8_t *data;     /* the file as it was sent; valid during the call only */
  size_t         len;
} decap_side_t;

typedef void (*decap_out_cb_t)   (void *opaque, const decap_unit_t *u);
typedef void (*decap_found_cb_t) (void *opaque, const decap_found_t *f);
typedef void (*decap_side_cb_t)  (void *opaque, const decap_side_t *s);

/* what the host offers a stage */
typedef struct decap_host {
  int    abi;
  size_t size;            /* sizeof(decap_host_t) of the host: later fields are optional */
  void  *ctx;
  /* a line for the log of the host; level as in syslog (3 an error, 4 a
   * warning, 6 information, 7 for debugging) */
  void (*log) (void *ctx, int level, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
  /* microseconds of a clock that only goes on: info lines say rates with
   * it, amounts without (NULL) */
  int64_t (*now_us) (void *ctx);
  /* optional (NULL): what the host knows of the stream the chain starts in,
   * by a key - its value as text in buf (len bytes with the 0) and 1; 0: it
   * knows nothing of that. For a stage that names what it makes, or hands
   * the name on (ext, to its command). Called from open() only. Keys:
   *   "service"   the name of the service of the mux the stream is in
   *   "provider"  the provider of that service, as its mux names it
   *   "name"      the name the mux gives the stream the chain makes, where
   *               it names it beside the stream (DECAP_FOUND_NAME) */
  int (*info) (void *ctx, const char *key, char *buf, size_t len);
} decap_host_t;

/* a host built before a field was there does not have it: its size says */
#define DECAP_HOST_HAS(h, field) \
  ((h) != NULL && (h)->size >= offsetof(decap_host_t, field) + sizeof((h)->field) && (h)->field != NULL)

/* How a stage that receives - a demodulator - receives: what a tuner tells
 * of its signal. The counters count from open() on */
typedef struct decap_signal {
  int      lock;          /* it follows a signal of its kind */
  int      has_snr;       /* snr_mdb says something */
  int32_t  snr_mdb;       /* the signal to noise ratio, thousandths of a dB */
  uint64_t tc_bit;        /* code bits received ... */
  uint64_t ec_bit;        /* ... of them corrected: the bit error rate before
                           * the error correction */
  uint64_t tc_block;      /* blocks with a checksum received ... */
  uint64_t ec_block;      /* ... of them wrong: lost */
} decap_signal_t;

/* What an instance counted, from open() on, in units of its own - its input
 * and output, a frame, a section, a datagram, a packet (docs/interface.md
 * says which it is for each stage). The counters never go back */
typedef struct decap_stats {
  uint64_t in;            /* units it took */
  uint64_t out;           /* units it gave */
  uint64_t lost;          /* units it knows were lost before it (a counter of
                           * its input jumped). A host may take this as a
                           * measure of the reception */
  uint64_t errors;        /* units it dropped itself: broken ones (a CRC, a
                           * checksum, a length that does not fit), and those
                           * it could not hand on */
  uint64_t resyncs;       /* times it lost its framing and found it again */
} decap_stats_t;

typedef struct decap_stage {
  int          abi;       /* the TVH_DECAP_ABI it was built for */
  size_t       size;      /* sizeof(decap_stage_t) then: later fields are optional */
  const char  *name;      /* "mpe": part of a stored chain, never changes -
                           * lower case letters, digits and "-" */
  const char  *title;     /* "MPE", "DAB (EDI)": for the user, short - the type column of a list */
  decap_kind_t in, out;

  /* scan: what is in the input. found() is called from probe_feed() as
   * soon as something is certain, and may be called from probe_close() once
   * more for an address, with its info line. probe_open() may return NULL:
   * the stage finds nothing here (what it needs is missing), and is not fed */
  void *(*probe_open)  (const decap_host_t *h, decap_found_cb_t found, void *opaque);
  void  (*probe_feed)  (void *probe, const decap_unit_t *u);
  void  (*probe_close) (void *probe);

  /* run: the output of the stage at one address. out() is called from
   * feed() only, never from open() or close(): a host may close the stages
   * of a chain from its end, and what a stage still has when it closes is
   * dropped. open() returns NULL when the address is not one of its own */
  void *(*open)  (const decap_host_t *h, const char *address,
                  decap_out_cb_t out, void *opaque);
  void  (*feed)  (void *inst, const decap_unit_t *u);
  void  (*close) (void *inst);

  /* optional (NULL): the PIDs an address needs from a TS input, so the
   * host opens only these on the tuner - in_pids() returns how many it
   * wrote, max at most (0: none, or not its address); the PIDs of the output
   * clients take, so a stage that makes its TS need not make all of it - n
   * less than 0: all of them, which is how a stage starts. out_pids() is
   * called before feed(), from the thread that feeds */
  int   (*in_pids)  (const char *address, uint16_t *pids, int max);
  void  (*out_pids) (void *inst, const uint16_t *pids, int n);

  /* optional (NULL): the host takes what the stage has beside its stream.
   * Called once after open(); side() is then called from feed(), each
   * thing once and again when it changed. A host that does not call this
   * gets nothing, and the stage keeps nothing for it */
  void  (*side)     (void *inst, decap_side_cb_t side, void *opaque);

  /* optional (NULL): how the stage receives, for one that demodulates. A
   * host asks it now and then, from the thread that feeds, and shows the
   * answer as it shows what a tuner tells. 0: st is filled; else there is
   * nothing to tell (yet) */
  int   (*signal)   (void *inst, decap_signal_t *st);

  /* optional (NULL): a stream of a service as its PMT lists it - its PID, its
   * stream type and its descriptors (tag, length, data, one after the other).
   * Is it one the stage unpacks? Then 1, and its address in the TS as open()
   * takes it (len bytes with the 0); 0 else. A host asks so for what it
   * cannot look into: the stream of a scrambled service is found by its PMT,
   * and taken through that service. Pure: no instance, any thread */
  int   (*pmt_stream) (uint16_t pid, uint8_t stream_type, const uint8_t *desc, size_t desc_len,
                       char *address, size_t len);

  /* optional (0): what of the TS it gives the stage makes up itself,
   * DECAP_MADE_*. A stage that builds its TS writes a PAT and an SDT and has
   * to put ids there the signal does not have. A host shows such an id as
   * none: it tells nothing of what is received */
  uint32_t made;

  /* optional (0: at once): how long the stage may take from its first input
   * to its first packet, in milliseconds, at most - a receiver that has to
   * find its signal and wait for what names a station, a program that is
   * started for the stream. A host that asks "does anything come here?" (a
   * scan) waits that long before it says no */
  uint32_t start_ms;

  /* optional (NULL): what the instance counted since open() - a host shows
   * it as it shows the errors of a stream. Asked now and then from the
   * thread that feeds; 0: st is filled */
  int   (*stats)    (void *inst, decap_stats_t *st);

  /* optional (NULL): the fields of an address ("<key>=<value>", with ";"
   * between them) that say how the stage works on a stream, not which
   * stream it is - their keys, with "," between them: "aac". A probe tells
   * an address without them, and a user may put them into the address of a
   * chain. A host knows a stream by its address without these fields
   * (decap_addr_identity()): a chain that got one is the stream it was,
   * not a new one beside it */
  const char *options;
} decap_stage_t;

#define DECAP_MADE_TSID 1   /* the transport stream id (PAT, SDT) */
#define DECAP_MADE_ONID 2   /* the original network id (SDT) */
#define DECAP_MADE_NOTHING 4 /* it gives no TS at all: its probe tells the names
                             * of other streams (DECAP_FOUND_NAME), and open()
                             * takes no address. A host does not offer it for
                             * a chain */

/* a stage built before a field was there does not have it: its size says */
#define DECAP_STAGE_HAS(s, field) \
  ((s)->size >= offsetof(decap_stage_t, field) + sizeof((s)->field) && (s)->field != NULL)
/* ... and a field that is a number is 0 then */
#define DECAP_STAGE_VALUE(s, field) \
  ((s)->size >= offsetof(decap_stage_t, field) + sizeof((s)->field) ? (s)->field : 0)

/* a plugin (a shared library) exports this: its stages, NULL-terminated;
 * NULL when it cannot serve the ABI of the host */
#define TVH_DECAP_EXPORT __attribute__((visibility("default")))
TVH_DECAP_EXPORT const decap_stage_t *const *tvh_decap_stages (int host_abi);

#ifdef __cplusplus
}
#endif

#endif /* TVH_DECAP_H */
