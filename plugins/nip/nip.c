/*
 *  tvh-decap - stages that unpack one kind of stream into another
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

#include "nip.h"
#include "flute.h"
#include "hls.h"
#include "dash.h"
#include "mp4.h"
#include "guide.h"
#include "nipstore.h"
#include "nipxml.h"
#include "tsmux.h"
#include "stage_util.h"
#include "crc32.h"
#include "niputil.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#define NIP_SESSIONS     64               /* media sessions of a stream */
#define NIP_SERVICES     256              /* entries of the service lists */
#define NIP_MASTERS      64               /* presentations of a stream */
#define NIP_SESSION_MEDIA (HLS_VARIANTS + 8)      /* media playlists of a session (besides them: the
                                           * representations of DASH) */
#define NIP_PENDING      40               /* segments held until their turn ... */
#define NIP_PENDING_BYTES (256u << 20)    /* ... and their bytes at most */
#define NIP_BYTES        (96u << 20)      /* the files collected at once */
#define NIP_PLAYLIST     (1u << 20)       /* a playlist at most */
#define NIP_LIST         (4u << 20)       /* a service list at most */
#define NIP_SEGMENT      (48u << 20)      /* a segment at most */
#define NIP_AUS          (1 << 16)        /* access units of a segment at most */
#define NIP_GUIDES       4                /* documents of a content guide */
#define NIP_NOTES        64               /* manifests the service information says something of */
#define NIP_DONE         64               /* segments remembered as done */
#define NIP_RETAKES      HLS_VARIANTS     /* times a variant of a higher rate takes the place of the one
                                           * taken, before the service starts: once for each of them */
#define NIP_CARRIERS     64               /* carriers of the network information told */
#define NIP_STALE        88               /* thousands of datagrams (1024) after which a segment that did not
                                           * come whole, or that no list has, is given up: half a minute
                                           * of a stream of 24 Mbit/s */
#define NIP_KIND(tag)    ((int)((intptr_t)(tag) & 0xff))        /* what a file is taken for ... */
#define NIP_SINCE(tag)   ((uint64_t)((intptr_t)(tag) >> 8))     /* ... and since when (NIP_NOW) */
#define NIP_NOW(n)       ((n)->datagrams >> 10)
#define NIP_LOGO_AGAIN   10               /* segments after which the logo is told a second time */
#define NIP_EIT_ROUND    8                /* segments of the service in which its guide goes out once */
#define NIP_SDT_ONID     0xff01           /* (of the range for private use) */
#define NIP_PID_PMT      0x1000
#define NIP_PID_VIDEO    0x0100
#define NIP_PID_AUDIO    0x0101
#define NIP_TS_OFFSET    (10 * 90000ULL)  /* added to every time: room for the PCR below it */
#define NIP_PCR_LEAD     63000            /* the PCR is that far before the decoding time (0.7 s) */
#define NIP_REORDER      45000            /* the longest time by which a picture is shown before its
                                           * fragment has it decoded (0.5 s) */
#define NIP_GROWTH(len)  (4 * (uint64_t)(len) + (1u << 20))     /* the most bytes of transport stream that
                                           * a segment of len bytes may become: every access unit takes at
                                           * least one packet, and there are a few thousand of them */
#define NIP_TABLES_EVERY 45000            /* PAT and PMT twice a second */

/* what a file is taken for (the tag of flute_file_t) */
enum { NIP_F_PLAYLIST = 1, NIP_F_LIST, NIP_F_SEGMENT, NIP_F_INIT, NIP_F_INIT2, NIP_F_LOGO,
       NIP_F_GUIDES, NIP_F_GUIDE, NIP_F_SIF, NIP_F_NIF, NIP_F_USD };

/* a service of the service list */
typedef struct nip_service {
  char manifest[HLS_URL];       /* of HLS, "" none */
  char dash[HLS_URL];           /* of MPEG-DASH, "" none */
  char name[128];
  char provider[64];
  char logo[HLS_URL];
  char guide[160];              /* what the schedules of the guide name it */
  uint32_t list;                /* the list it is of (a sum of its address) */
} nip_service_t;

/* what a file of the stream other than the service list calls the
 * presentation of a manifest: the operator's note on it in the service
 * information file (a comment), or the name in the service description of
 * 3GPP - the only names of a service the service list does not have */
typedef struct nip_note {
  char url[HLS_URL];
  char text[96];
  uint32_t file;                /* a service description: the file it is from (a sum of its address) */
} nip_note_t;

/* a document of the content guide (the stream names them) */
typedef struct nip_guide_doc {
  char     url[HLS_URL];        /* as the stream names it: the address of a document, or the directory
                                 * its documents are in */
  char     file[HLS_URL];       /* the document that is sent now */
  char     md5[48];             /* as its file table has it; with the length: which file it is */
  uint64_t length;              /* 0: no table listed it yet */
  int      packed;
  int      read;                /* its events are in the guide */
  int      told;                /* how much of it was said to be here, in tenths */
  uint32_t pieces;              /* that came, to say it now and then */
} nip_guide_doc_t;

/* a media playlist with segments that came in a session */
typedef struct nip_seen {
  char    url[HLS_URL];
  uint8_t fmp4;                 /* ... with an initialisation segment */
  uint8_t encrypted;            /* ... whose segments are encrypted */
} nip_seen_t;

/* a FLUTE session that carries the segments of a presentation, with the
 * media playlists that list them (the master playlist of the presentation
 * may come in another session) */
typedef struct nip_session {
  uint32_t   group;
  uint16_t   port;
  nip_seen_t media[NIP_SESSION_MEDIA + DASH_REPS];
  int        nmedia;
  int        ndash;             /* ... how many of them are of DASH */
} nip_session_t;

#define NIP_REP_PAST (2 * HLS_SEGMENTS)

/* the segments of a representation of DASH that the file tables told, with
 * the file each one is */
typedef struct nip_rep {
  hls_media_t media;
  struct nip_rep_file {
    uint32_t toi;
    uint64_t length;            /* 0 the table did not say it */
    char     md5[32];           /* "" likewise */
  }           file[HLS_SEGMENTS];
  /* The segments older than the list that a table listed most recently. A
   * sender may list more segments than the list holds, and lists them again
   * with every table. */
  struct nip_rep_past {
    uint64_t            seq;
    struct nip_rep_file file;
  }           past[NIP_REP_PAST];
  int         npast;
  int         pastpos;          /* where the next one is written */
  uint64_t    back;             /* the segment last told that is before the newest one ... */
  int         nback;            /* ... and how many such came one after the other */
} nip_rep_t;

/* a presentation: its master playlist - or its MPD, whose representations
 * are put as the variants and audio renditions of a master playlist, each
 * by the address of the MPD with "#<its id>" behind it; the segments of a
 * representation that the file tables told so far are its media playlist */
typedef struct nip_master {
  char         url[HLS_URL];
  hls_master_t master;
  uint32_t     told;            /* a probe: what was told of it (a sum of that), 0 nothing yet */
  int          at;              /* ... and at which session (its place + 1), 0 none yet */
  dash_mpd_t  *dash;            /* of DASH: what the MPD says, NULL a master playlist */
  nip_rep_t   *rep[DASH_REPS];  /* ... the segments of each representation, NULL none yet */
} nip_master_t;

/* a segment that came whole and waits for its turn */
typedef struct nip_pending {
  char     url[HLS_URL];
  uint8_t *data;
  size_t   len;
  uint64_t since;               /* when it came (NIP_NOW) */
} nip_pending_t;

/* a rendition of the service: its media playlist, and for MP4 fragments
 * what its initialisation segment says */
typedef struct nip_track {
  char        url[HLS_URL];
  hls_media_t media;
  int         have;             /* its playlist was read, with segments */
  char        init_url[HLS_URL];
  mp4_track_t mp4;
  int         have_init;
  ts_pes_t    pes;
  char        lang[4];
  uint64_t    lead;             /* how much earlier than its fragments say it is decoded (90 kHz) */
  uint64_t    dts;              /* the last decoding time that went out, ... */
  int         have_dts;         /* ... when one did */
} nip_track_t;

/* another variant of the presentation: a segment of it goes out when the
 * one of the variant taken does not come. Variants need not count alike
 * (RFC 8216): how far its numbers are ahead of those of the variant taken
 * is learnt from a segment of it that starts with one that went out
 * (nip_alt_map); until then its numbers say nothing */
typedef struct nip_alt {
  char        url[HLS_URL];     /* its media playlist */
  hls_media_t media;
  int         have;
  int         width;
  int         height;
  int         mapped;           /* how it counts is known: */
  uint64_t    shift;            /* ... its numbers less this are those of the variant taken */
} nip_alt_t;

/* an access unit of a segment of MP4 fragments, for the order they go out in */
typedef struct nip_au {
  uint64_t       dts;           /* 90 kHz */
  uint64_t       pts;
  const uint8_t *data;
  uint32_t       size;
  uint8_t        trk;
  uint8_t        sync;
} nip_au_t;

struct nip {
  nip_ops_t      ops;
  void          *opaque;
  uint32_t       group;         /* run: the session of the service */
  uint16_t       port;
  flute_t       *flute;
  nip_stats_t    st;
  uint64_t       datagrams;     /* all, of the protocol or not */
  uint64_t       renumbered;    /* file tables under a number used before, as told so far */

  nip_service_t *services;
  int            nservices;
  int            have_list;
  nip_note_t    *notes;
  int            nnotes;
  int            have_sif;
  nip_note_t    *descs;         /* of the service descriptions */
  int            ndescs;

  nip_session_t  sessions[NIP_SESSIONS];
  int            nsessions;
  nip_master_t  *masters;
  int            nmasters;

  int            prefer_dash;   /* of a presentation that comes as HLS and as DASH: DASH is taken */
  uint32_t       carriers[NIP_CARRIERS];        /* a probe: the carriers told (sums of what was told) */
  int            ncarriers;

  /* run */
  nip_session_t *me;
  int            master;        /* its presentation among the masters, -1: none yet */
  char           pres_url[HLS_URL];     /* the manifest it is known by: its master playlist */
  int            encrypted;     /* its segments are: nothing is made of it */
  nip_track_t    trk[2];        /* the variant (video, or all of a TS), its audio rendition */
  uint64_t       next_seq;      /* the segment that goes out next */
  int            started;
  int            retaken;       /* times another variant took the place of the one taken */
  nip_pending_t  pending[NIP_PENDING];
  int            npending;
  /* segments of a TS: the other variants (by falling rate), which one the
   * last segment was of (-1: the one taken), when the last one started and
   * how long it is (for the one after it), and the continuity counters of
   * what went out - each variant counts for itself */
  nip_alt_t     *alt;
  int            nalt;
  int            alt_now;
  int            have_last;
  uint64_t       last_pts;
  uint32_t       last_ms;
  uint8_t        cc[8192];
  uint8_t        cc_seen[1024];
  /* MP4 fragments into a TS */
  nip_au_t      *au;
  int            nau;
  int            aucap;
  uint8_t       *aubuf;
  size_t         aubuf_len;
  uint8_t        pat_cc;
  uint8_t        pmt_cc;
  uint8_t        pmt_version;
  uint32_t       pmt_said;      /* of what the last PMT said: its version changes with that */
  uint64_t       tables_at;     /* (90 kHz) when PAT and PMT went out last */
  int            tables_any;
  int            cut;           /* the log says that a segment became too large */
  /* the service as its transport stream names it */
  int            have_ids;
  uint16_t       tsid;
  uint16_t       sid;
  char           name[128];
  char           given[128];    /* what the host calls it, "" nothing */
  char           provider[64];
  char           logo_url[HLS_URL];
  uint8_t       *logo;          /* as it came, kept until the host has it */
  size_t         logo_len;
  int            logo_told;     /* how often */
  uint64_t       logo_again;    /* the segment at which it is told once more */
  uint64_t       segments;      /* that went out */
  /* the segments that went out, or were given up: one of them is not taken
   * again when a table lists it once more (their addresses, hashed) */
  uint32_t       done[NIP_DONE];
  int            ndone;
  int            donepos;
  uint8_t        sdt_cc;
  uint8_t        sdt_version;
  uint32_t       sdt_said;      /* of what the last SDT said: its version changes with that */
  /* its guide */
  nip_guide_doc_t doc[NIP_GUIDES];
  int            ndocs;
  char           guide_ref[160];
  nip_guide_t    guide;
  nip_eit_t      eit;
  int            eit_stale;     /* the guide changed: its sections are made anew */
  int64_t        eit_day;       /* ... from this day on (since 1970, UTC): anew with the next one */
  int            eit_pos;
  uint8_t        eit_cc;
};

static void
nip_log ( nip_t *n, int level, const char *fmt, ... ) __attribute__((format(printf, 3, 4)));

static void
nip_log ( nip_t *n, int level, const char *fmt, ... )
{
  char line[512];
  va_list ap;

  if (n->ops.log == NULL)
    return;
  va_start(ap, fmt);
  vsnprintf(line, sizeof(line), fmt, ap);
  va_end(ap);
  n->ops.log(n->opaque, level, line);
}

static int
nip_ends ( const char *s, const char *end )
{
  const size_t a = strlen(s);
  const size_t b = strlen(end);

  return a >= b && !strcasecmp(s + a - b, end);
}

/* the path of an address without its query */
static int
nip_ext ( const char *url, const char *ext )
{
  char b[HLS_URL];
  char *q;

  nip_copy(b, sizeof(b), url);
  if ((q = strchr(b, '?')) != NULL)
    *q = '\0';
  return nip_ends(b, ext);
}

/* two addresses of one file: the service list, the manifests and the file
 * tables do not all write the scheme and the host of a file the same way
 * ("http://dvb.gw/a/b", "/dvb.gw/a/b") - from the host name on they agree */
static const char *
nip_tail ( const char *url )
{
  const char *p = strstr(url, "://");

  if (p != NULL)
    return p + 3;
  while (*url == '/')
    url++;
  return url;
}

static int
nip_same ( const char *a, const char *b )
{
  return a[0] != '\0' && b[0] != '\0' && !strcmp(nip_tail(a), nip_tail(b));
}

static nip_session_t *
nip_session ( nip_t *n, uint32_t group, uint16_t port, int create )
{
  int i;

  for (i = 0; i < n->nsessions; i++)
    if (n->sessions[i].group == group && n->sessions[i].port == port)
      return &n->sessions[i];
  if (!create || n->nsessions == NIP_SESSIONS)
    return NULL;
  memset(&n->sessions[n->nsessions], 0, sizeof(n->sessions[0]));
  n->sessions[n->nsessions].group = group;
  n->sessions[n->nsessions].port = port;
  return &n->sessions[n->nsessions++];
}

static nip_master_t *
nip_master ( nip_t *n, const char *url, int create )
{
  int i;

  for (i = 0; i < n->nmasters; i++)
    if (nip_same(n->masters[i].url, url))
      return &n->masters[i];
  if (!create || n->nmasters == NIP_MASTERS)
    return NULL;
  if (n->masters == NULL && (n->masters = calloc(NIP_MASTERS, sizeof(*n->masters))) == NULL)
    return NULL;
  memset(&n->masters[n->nmasters], 0, sizeof(n->masters[0]));
  nip_copy(n->masters[n->nmasters].url, sizeof(n->masters[0].url), url);
  return &n->masters[n->nmasters++];
}

/* a media playlist that came in a session */
static const nip_seen_t *
nip_seen ( const nip_session_t *s, const char *url )
{
  int i;

  for (i = 0; i < s->nmedia; i++)
    if (nip_same(s->media[i].url, url))
      return &s->media[i];
  return NULL;
}

/* the variant of a master that is taken: the one of the highest rate whose
 * media playlist came - in the session only (s), or in any (s NULL; *where
 * says which). -1: none of them came */
static int
nip_variant ( const nip_t *n, const nip_master_t *m, const nip_session_t *only,
              const nip_session_t **where, const nip_seen_t **seen )
{
  const nip_seen_t *sn;
  int best = -1;
  int v;
  int i;

  for (v = 0; v < m->master.nvariants; v++) {
    if (best >= 0 && m->master.variant[v].bandwidth <= m->master.variant[best].bandwidth)
      continue;
    for (i = 0; i < n->nsessions; i++) {
      if (only != NULL && &n->sessions[i] != only)
        continue;
      if ((sn = nip_seen(&n->sessions[i], m->master.variant[v].url)) == NULL)
        continue;
      best = v;
      if (where != NULL)
        *where = &n->sessions[i];
      if (seen != NULL)
        *seen = sn;
      break;
    }
  }
  return best;
}

/* another presentation than m, of the other kind (HLS against DASH), with a
 * variant whose segments come in the session: the same one as both (SES on
 * 19.2E sends each of its services so) */
static int
nip_twin ( const nip_t *n, const nip_master_t *m, const nip_session_t *s )
{
  int i;

  for (i = 0; i < n->nmasters; i++)
    if (&n->masters[i] != m && (n->masters[i].dash != NULL) != (m->dash != NULL) &&
        nip_variant(n, &n->masters[i], s, NULL, NULL) >= 0)
      return 1;
  return 0;
}

static uint32_t
nip_url_sum ( const char *url )
{
  const char *t = nip_tail(url);

  return decap_crc32_mpeg(0xffffffffu, (const uint8_t *)t, strlen(t));
}

static const nip_service_t *
nip_service_of ( const nip_t *n, const char *manifest )
{
  int i;

  for (i = 0; i < n->nservices; i++)
    if (nip_same(n->services[i].manifest, manifest) || nip_same(n->services[i].dash, manifest))
      return &n->services[i];
  return NULL;
}

static const char *
nip_note_of ( const nip_t *n, const char *manifest )
{
  int i;

  for (i = 0; i < n->nnotes; i++)
    if (nip_same(n->notes[i].url, manifest))
      return n->notes[i].text;
  for (i = 0; i < n->ndescs; i++)
    if (nip_same(n->descs[i].url, manifest))
      return n->descs[i].text;
  return NULL;
}

/* the service information file: the manifests of the stream; a comment
 * behind the address of one is what the operator calls it */
static void
nip_sif ( nip_t *n, const char *txt, size_t len )
{
  xml_span_t doc = { txt, txt + len };
  xml_span_t tag;
  xml_span_t body;
  const char *p;
  const char *e;
  nip_note_t *nt;

  if (n->notes == NULL && (n->notes = calloc(NIP_NOTES, sizeof(*n->notes))) == NULL)
    return;
  n->nnotes = 0;
  n->have_sif = 1;
  while (n->nnotes < NIP_NOTES && xml_next(&doc, "URI", &tag, &body)) {
    nt = &n->notes[n->nnotes];
    xml_text(body, nt->url, sizeof(nt->url));
    if (!nip_ext(nt->url, ".m3u8") && !nip_ext(nt->url, ".mpd"))
      continue;
    for (p = doc.p; p < doc.end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'); p++)
      ;
    if (doc.end - p < 7 || memcmp(p, "<!--", 4))
      continue;
    p += 4;
    for (e = p; e + 3 <= doc.end && memcmp(e, "-->", 3); e++)
      ;
    /* (this comment does not end, so none behind it does either) */
    if (e + 3 > doc.end)
      break;
    while (p < e && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
      p++;
    while (e > p && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n'))
      e--;
    if (e == p)
      continue;
    nip_copyn(nt->text, sizeof(nt->text), p, (size_t)(e - p));
    n->nnotes++;
  }
}

/* the first place of what (l bytes) from p on, end when there is none */
static const char *
nip_find ( const char *p, const char *end, const char *what, size_t l )
{
  for (; (size_t)(end - p) >= l && (p = memchr(p, *what, (size_t)(end - p) - l + 1)) != NULL; p++)
    if (!memcmp(p, what, l))
      return p;
  return end;
}

/* ... of a word in the header of a message, in upper or lower case */
static const char *
nip_find_word ( const char *p, const char *end, const char *what )
{
  const size_t l = strlen(what);

  for (; (size_t)(end - p) >= l; p++)
    if (!strncasecmp(p, what, l))
      return p;
  return end;
}

/* the header of a message or of a part of one ends with an empty line: where
 * it ends, and what follows in *body; end for both when there is none */
static const char *
nip_header_end ( const char *p, const char *end, const char **body )
{
  for (; (p = memchr(p, '\n', (size_t)(end - p))) != NULL; p++) {
    if (end - p >= 2 && p[1] == '\n') {
      *body = p + 2;
      return p + 1;
    }
    if (end - p >= 3 && p[1] == '\r' && p[2] == '\n') {
      *body = p + 3;
      return p + 1;
    }
  }
  *body = end;
  return end;
}

/* a service description (3GPP TS 26.346, 5.2.2): the services it describes,
 * each with a name and the address of its manifest */
static void
nip_description ( nip_t *n, xml_span_t doc, uint32_t file )
{
  xml_span_t tag;
  xml_span_t body;
  xml_span_t in;
  xml_span_t t2;
  xml_span_t b2;
  nip_note_t *nt;
  char lang[16];
  char v[sizeof(nt->text)];
  int i;

  while (n->ndescs < NIP_NOTES && xml_next(&doc, "userServiceDescription", &tag, &body)) {
    nt = &n->descs[n->ndescs];
    nt->text[0] = nt->url[0] = '\0';
    nt->file = file;
    for (in = body; xml_next(&in, "name", &t2, &b2); ) {
      xml_text(b2, v, sizeof(v));
      if (!xml_attr(t2, "lang", lang, sizeof(lang)))
        lang[0] = '\0';
      if (v[0] && (nt->text[0] == '\0' || !strcmp(lang, "en")))
        nip_copy(nt->text, sizeof(nt->text), v);
    }
    in = body;
    if (nt->text[0] && xml_next(&in, "appService", &t2, &b2) &&
        xml_attr(t2, "appServiceDescriptionURI", nt->url, sizeof(nt->url)) &&
        (nip_ext(nt->url, ".m3u8") || nip_ext(nt->url, ".mpd"))) {
      /* (a manifest that another file described before: the newer
       * description takes the place of that one) */
      for (i = 0; i < n->ndescs && (n->descs[i].file == file || !nip_same(n->descs[i].url, nt->url)); i++)
        ;
      if (i < n->ndescs)
        n->descs[i] = *nt;
      else
        n->ndescs++;
    }
  }
}

/* the service announcement of 3GPP (TS 26.346, 11): one file of many parts
 * (RFC 2387) - the descriptions of the services among the playlists and the
 * initialisation segments of all of them. A stream may send several such
 * files: the descriptions in a file replace those that were read from the
 * same file before, and those that another file has for the same manifest. */
static void
nip_descriptions ( nip_t *n, const char *url, const char *txt, size_t len )
{
  static const char param[] = "boundary=";
  const char *end = txt + len;
  const char *body;
  const char *head = nip_header_end(txt, end, &body);
  const char *p = nip_find_word(txt, head, param);
  const char *q;
  const char *next;
  char sep[80] = "\n--";       /* (a boundary has 70 bytes at most) */
  char stop;
  const uint32_t file = nip_url_sum(url);
  int i;
  int k;

  if (p == head || (n->descs == NULL && (n->descs = calloc(NIP_NOTES, sizeof(*n->descs))) == NULL))
    return;
  p += sizeof(param) - 1;
  stop = p < head && *p == '"' ? *p++ : ';';
  for (q = p; q < head && *q != stop && *q != '\r' && *q != '\n'; q++)
    ;
  if (q == p || (size_t)(q - p) >= sizeof(sep) - 3)
    return;
  nip_copyn(sep + 3, sizeof(sep) - 3, p, (size_t)(q - p));
  for (i = 0, k = 0; i < n->ndescs; i++)
    if (n->descs[i].file != file) {
      if (k != i)
        n->descs[k] = n->descs[i];
      k++;
    }
  n->ndescs = k;
  /* (the first one may follow the empty line right away) */
  for (p = nip_find(body - 1, end, sep, strlen(sep)); p < end; p = next) {
    p += strlen(sep);
    if (end - p >= 2 && p[0] == '-' && p[1] == '-')
      break;
    next = nip_find(p, end, sep, strlen(sep));
    head = nip_header_end(p, next, &body);
    if (nip_find_word(p, head, "application/mbms-user-service-description+xml") < head)
      nip_description(n, (xml_span_t){ body, next }, file);
  }
}

/* the text of an element of s as a number (0 none) */
static long
nip_child_num ( xml_span_t s, const char *name )
{
  char v[32];

  return xml_child_text(s, name, v, sizeof(v)) ? strtol(v, NULL, 10) : 0;
}

/* the delivery parameters of a NIP stream of the network information file
 * into c: 1 when it has those of a system known here */
static int
nip_nif_delivery ( xml_span_t st, decap_carrier_t *c, char *modulation, size_t mlen, char *fec, size_t flen )
{
  static const struct { const char *element; const char *system; } kinds[] = {
    { "DVBS2X_NIPDeliveryParameters", "DVB-S2X" },
    { "DVBS2_NIPDeliveryParameters", "DVB-S2" },
    { "DVBT2_NIPDeliveryParameters", "DVB-T2" },
  };
  xml_span_t s;
  xml_span_t tag;
  xml_span_t dp;
  char v[32];
  size_t i;

  for (i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
    s = st;
    if (xml_next(&s, kinds[i].element, &tag, &dp))
      break;
  }
  if (i == sizeof(kinds) / sizeof(kinds[0]))
    return 0;
  c->system = kinds[i].system;
  /* (the frequency in 10 kHz, the symbol rate in thousands, as the
   * descriptors of a NIT have them; DVB-T2: the centre frequency in Hz) */
  if (i == 2) {
    c->frequency = (uint32_t)(nip_child_num(dp, "centre_frequency") / 1000);
    return c->frequency != 0;
  }
  c->frequency = (uint32_t)nip_child_num(dp, "Frequency") * 10;
  c->symbol_rate = (uint32_t)nip_child_num(dp, "SymbolRate") * 1000;
  if (xml_child_text(dp, "Polarization", v, sizeof(v)))
    c->polarisation = v[0] == 'h' || v[0] == 'H' ? 'H' : v[0] == 'v' || v[0] == 'V' ? 'V' :
                      v[0] == 'l' || v[0] == 'L' ? 'L' : v[0] == 'r' || v[0] == 'R' ? 'R' : 0;
  if (xml_child_text(dp, "Modulation_Type", modulation, mlen) && modulation[0])
    c->modulation = modulation;
  if (xml_child_text(dp, "FEC", fec, flen) && fec[0])
    c->fec = fec;
  if (xml_child_text(dp, "Roll_off", v, sizeof(v)) && v[0])
    c->rolloff = (int)(strtod(v, NULL) * 100 + 0.5);
  if (xml_child_text(dp, "input_stream_identifier", v, sizeof(v)) && v[0])
    c->stream = (int)strtol(v, NULL, 10);
  if (xml_child_text(dp, "scrambling_sequence_index", v, sizeof(v)) && v[0])
    c->pls_code = (int)strtol(v, NULL, 10);
  return c->frequency != 0;
}

/* the network information file (ETSI TS 103 876 8.4.2): the NIP streams of
 * the broadcast network and their carriers, told to the host as it takes
 * those of a NIT - each once (again when it is described otherwise) */
static void
nip_nif ( nip_t *n, const char *txt, size_t len )
{
  static const char *const nets[] = { "ActualBroadcastNetwork", "OtherBroadcastNetwork" };
  xml_span_t doc;
  xml_span_t tag;
  xml_span_t net;
  xml_span_t s;
  xml_span_t st;
  xml_span_t pos;
  decap_carrier_t c;
  char modulation[16];
  char fec[8];
  char provider[64];
  char key[48];
  char v[32];
  uint32_t sum;
  long network;
  int orbital;
  size_t k;
  int i;

  for (k = 0; k < sizeof(nets) / sizeof(nets[0]); k++) {
    doc = (xml_span_t){ txt, txt + len };
    while (xml_next(&doc, nets[k], &tag, &net)) {
      network = nip_child_num(net, "NIPNetworkID");
      orbital = DECAP_ORBITAL_NONE;
      s = net;
      if (xml_next(&s, "SatellitePosition", &tag, &pos) && xml_child_text(pos, "OrbitalPosition", v, sizeof(v))) {
        orbital = (int)(strtod(v, NULL) * 10 + 0.5);
        if (xml_child_text(pos, "West_East_flag", v, sizeof(v)) && (v[0] == 'W' || v[0] == 'w'))
          orbital = -orbital;
      }
      s = net;
      while (xml_next(&s, "NIPStream", &tag, &st)) {
        memset(&c, 0, sizeof(c));
        c.orbital = orbital;
        c.stream = -1;
        c.pls_code = -1;
        c.actual = k == 0;
        if (!nip_nif_delivery(st, &c, modulation, sizeof(modulation), fec, sizeof(fec)))
          continue;
        if (xml_child_text(st, "LinkLayerFormat", v, sizeof(v)) && !strcmp(v, "TS")) {
          c.ts_ids = 1;
          c.onid = (uint16_t)network;
          c.tsid = (uint16_t)nip_child_num(st, "NIPCarrierID");
          c.sid = (uint16_t)nip_child_num(st, "NIPServiceID");
        }
        provider[0] = '\0';
        xml_child_text(st, "NIPStreamProviderName", provider, sizeof(provider));
        snprintf(key, sizeof(key), "carrier=%u%c", c.frequency, c.polarisation ? c.polarisation : 'X');
        if (c.stream > 0)
          snprintf(key + strlen(key), sizeof(key) - strlen(key), "-%d", c.stream);
        if (c.ts_ids)
          snprintf(key + strlen(key), sizeof(key) - strlen(key), ":%u", c.sid);
        sum = decap_crc32_mpeg(0xffffffffu, (const uint8_t *)key, strlen(key));
        sum = decap_crc32_mpeg(sum, (const uint8_t *)provider, strlen(provider));
        sum ^= c.symbol_rate ^ ((uint32_t)c.rolloff << 24) ^ ((uint32_t)c.actual << 31) ^
               (uint32_t)(c.orbital & 0xffff) ^ (c.modulation ? 0x1000 : 0) ^ (c.fec ? 0x2000 : 0);
        for (i = 0; i < n->ncarriers && n->carriers[i] != sum; i++)
          ;
        if (i < n->ncarriers)
          continue;
        if (n->ncarriers < NIP_CARRIERS)
          n->carriers[n->ncarriers++] = sum;
        n->ops.carrier(n->opaque, &c, key, provider);
      }
    }
  }
}

/* **************************************************************************
 * The probe: the services of the stream
 * *************************************************************************/

/* a name for a service that nothing in the stream names: the directory of
 * its manifest */
static void
nip_path_label ( const char *url, char *buf, size_t len )
{
  char b[HLS_URL];
  char *q;
  char *e;

  nip_copy(b, sizeof(b), nip_tail(url));
  if ((q = strchr(b, '?')) != NULL)
    *q = '\0';
  e = strrchr(b, '/');
  if (e == NULL) {
    nip_copy(buf, len, b);
    return;
  }
  *e = '\0';
  q = strrchr(b, '/');
  nip_copy(buf, len, q ? q + 1 : b);
}

/* the name of a presentation: of a service list by the address of its
 * manifest, else what the service information or a service description says
 * of that address, else the directory of the manifest */
static void
nip_label ( const nip_t *n, const char *manifest, char *label, size_t len )
{
  const nip_service_t *sv = nip_service_of(n, manifest);

  if (sv != NULL && sv->name[0])
    nip_copy(label, len, sv->name);
  else if (nip_note_of(n, manifest) != NULL)
    nip_copy(label, len, nip_note_of(n, manifest));
  else
    nip_path_label(manifest, label, len);
}

/* a probe tells a presentation: at the session the segments of the variant
 * taken come in. Told again when it is called something else, or is
 * something else, than the last time (its name comes with the service list,
 * later than the presentation is seen - the rate of a master changes with
 * every edition of it, that is no news) */
static void
nip_tell ( nip_t *n, nip_master_t *m, const nip_session_t *s, int v, const nip_seen_t *seen, int both )
{
  const hls_variant_t *var = &m->master.variant[v];
  char label[128];
  char info[160];
  char res[32] = "";
  uint32_t sum;

  nip_label(n, m->url, label, sizeof(label));
  if (var->height > 0)
    snprintf(res, sizeof(res), " %dx%d", var->width, var->height);
  snprintf(info, sizeof(info), "%s%s, %.1f Mbit/s, %s%s%s%s", m->dash ? "DASH" : "HLS", res,
           var->bandwidth / 1e6, seen->fmp4 ? "MP4 fragments" : "TS segments",
           m->master.nvariants > 1 ? ", more variants" : "", seen->encrypted ? ", encrypted" : "",
           both ? (m->dash ? ", also as HLS" : ", also as DASH") : "");
  sum = decap_crc32_mpeg(0xffffffffu, (const uint8_t *)label, strlen(label)) ^
        (uint32_t)(seen->fmp4 | (seen->encrypted << 1) | ((m->master.nvariants > 1) << 2) |
                   ((m->dash != NULL) << 3) | (both << 4)) ^
        ((uint32_t)var->height << 8);
  if (sum == 0)
    sum = 1;
  if (sum == m->told)
    return;
  m->told = sum;
  n->ops.found(n->opaque, s->group, s->port, label, info, !seen->encrypted);
}

/* a probe: a presentation is told as soon as its master playlist and the
 * media playlist of a variant with segments came - they may come in
 * different sessions -, by the best name there is then, and again when that
 * changes: the service list comes every few seconds, and a host ends a
 * probe that finds nothing for a while. The session it was told at stays
 * its address */
static void
nip_tell_ready ( nip_t *n )
{
  const nip_session_t *where;
  const nip_seen_t *seen;
  nip_master_t *m;
  int twin;
  int v;
  int i;

  if (n->port != 0 || n->ops.found == NULL)
    return;
  for (i = 0; i < n->nmasters; i++) {
    m = &n->masters[i];
    where = NULL;
    seen = NULL;
    v = nip_variant(n, m, m->at ? &n->sessions[m->at - 1] : NULL, &where, &seen);
    if (v < 0)
      continue;
    m->at = (int)(where - n->sessions) + 1;
    /* (a presentation that comes as HLS and as DASH in one session is one
     * service: told as the kind that a run takes, the other one said) */
    twin = nip_twin(n, m, where);
    if (twin && (m->dash != NULL) != n->prefer_dash)
      continue;
    nip_tell(n, m, where, v, seen, twin);
  }
}

/* **************************************************************************
 * The service list (DVB-I)
 * *************************************************************************/

/* a service list of the stream (there may be several): its services with a
 * manifest of HLS take the place of those it had */
static void
nip_service_list ( nip_t *n, const char *url, const char *txt, size_t len )
{
  xml_span_t doc = { txt, txt + len };
  xml_span_t tag;
  xml_span_t body;
  xml_span_t in;
  xml_span_t t2;
  xml_span_t b2;
  nip_service_t *sv;
  char lang[16];
  char v[128];
  char u[HLS_URL];
  const uint32_t list = nip_url_sum(url);
  int i;
  int k;

  if (!xml_next(&doc, "ServiceList", &tag, &body))
    return;
  if (n->services == NULL &&
      (n->services = calloc(NIP_SERVICES, sizeof(*n->services))) == NULL)
    return;
  for (i = 0, k = 0; i < n->nservices; i++)
    if (n->services[i].list != list) {
      if (k != i)
        n->services[k] = n->services[i];
      k++;
    }
  n->nservices = k;
  while (n->nservices < NIP_SERVICES && xml_next(&body, "Service", &tag, &in)) {
    sv = &n->services[n->nservices];
    memset(sv, 0, sizeof(*sv));
    sv->list = list;
    /* its manifests: the addresses of its instances of HLS and of DASH - in
     * an element of their own, or as the text of the delivery parameters */
    doc = in;
    while (xml_next(&doc, "URI", &t2, &b2)) {
      xml_text(b2, u, sizeof(u));
      if (sv->manifest[0] == '\0' && nip_ext(u, ".m3u8"))
        nip_copy(sv->manifest, sizeof(sv->manifest), u);
      if (sv->dash[0] == '\0' && nip_ext(u, ".mpd"))
        nip_copy(sv->dash, sizeof(sv->dash), u);
    }
    doc = in;
    while (xml_next(&doc, "IdentifierBasedDeliveryParameters", &t2, &b2)) {
      xml_text(b2, u, sizeof(u));
      if (sv->manifest[0] == '\0' && nip_ext(u, ".m3u8"))
        nip_copy(sv->manifest, sizeof(sv->manifest), u);
      if (sv->dash[0] == '\0' && nip_ext(u, ".mpd"))
        nip_copy(sv->dash, sizeof(sv->dash), u);
    }
    if (sv->manifest[0] == '\0' && sv->dash[0] == '\0')
      continue;
    /* its name: the English one, else the first */
    doc = in;
    while (xml_next(&doc, "ServiceName", &t2, &b2)) {
      xml_text(b2, v, sizeof(v));
      xml_attr(t2, "xml:lang", lang, sizeof(lang));
      if (sv->name[0] == '\0' || !strcmp(lang, "en"))
        nip_copy(sv->name, sizeof(sv->name), v);
    }
    doc = in;
    while (xml_next(&doc, "ProviderName", &t2, &b2)) {
      xml_text(b2, v, sizeof(v));
      xml_attr(t2, "xml:lang", lang, sizeof(lang));
      if (sv->provider[0] == '\0' || !strcmp(lang, "en"))
        nip_copy(sv->provider, sizeof(sv->provider), v);
    }
    /* its logo: the first picture it names */
    doc = in;
    if (xml_next(&doc, "MediaUri", &t2, &b2))
      xml_text(b2, sv->logo, sizeof(sv->logo));
    /* what the schedules of the guide call it: said, else its identifier */
    if (!xml_child_text(in, "ContentGuideServiceRef", sv->guide, sizeof(sv->guide)) || sv->guide[0] == '\0')
      xml_child_text(in, "UniqueIdentifier", sv->guide, sizeof(sv->guide));
    n->nservices++;
  }
  n->have_list = 1;
}

/* **************************************************************************
 * Run: the segments of the service in their order
 * *************************************************************************/

static void
nip_out ( void *opaque, const uint8_t *ts, size_t len )
{
  nip_t *n = opaque;

  n->st.packets += len / 188;
  n->ops.ts(n->opaque, ts, len);
}

/* --- the guide ---------------------------------------------------------- */

/* a document (XML) in the directory a tag of the guide names */
static int
nip_under ( const char *dir, const char *location )
{
  const char *a = nip_tail(dir);
  const char *b = nip_tail(location);
  size_t n = strlen(a);

  while (n > 0 && a[n - 1] == '/')
    n--;
  return n > 0 && !strncmp(a, b, n) && b[n] == '/' && strchr(b + n + 1, '/') == NULL && nip_ext(b, ".xml");
}

typedef struct nip_guide_read {
  nip_t           *n;
  nip_guide_doc_t *doc;
} nip_guide_read_t;

static void
nip_guide_doc ( void *opaque, const uint8_t *d, size_t len )
{
  nip_guide_read_t *r = opaque;
  nip_t *n = r->n;
  uint8_t *un = NULL;
  size_t unlen = 0;
  int added;

  if (r->doc->packed) {
    if (!flute_unpack(d, len, &un, &unlen))
      return;
    d = un;
    len = unlen;
  }
  added = nip_guide_add(&n->guide, (const char *)d, len, n->guide_ref);
  free(un);
  r->doc->read = 1;
  if (added > 0)
    n->eit_stale = 1;
  nip_log(n, 6, "nip: %s: %d events of the guide %s", n->name[0] ? n->name : "service",
          added < 0 ? 0 : added, nip_tail(r->doc->file));
}

/* a document of the guide that is whole (this receiver or another one of
 * the process put it together) is read for the service; 1 when it is whole */
static int
nip_guide_try ( nip_t *n, nip_guide_doc_t *doc )
{
  nip_guide_read_t r = { n, doc };

  if (doc->length == 0)
    return 0;
  /* (a service the guide does not name reads nothing, and need not go on
   * collecting what is whole) */
  if (doc->read || n->guide_ref[0] == '\0')
    return nip_store_have(doc->file, doc->md5, doc->length) == 1000;
  return nip_store_read(doc->file, doc->md5, doc->length, nip_guide_doc, &r);
}

/* the guide is read anew: its documents changed, or what it calls the
 * service */
static void
nip_guide_again ( nip_t *n )
{
  int i;

  nip_guide_clear(&n->guide);
  n->eit_stale = 1;
  for (i = 0; i < n->ndocs; i++) {
    n->doc[i].read = 0;
    nip_guide_try(n, &n->doc[i]);
  }
}

/* the list of the documents of the guide (the content guide manifest) */
static void
nip_guide_list ( nip_t *n, const char *txt, size_t len )
{
  xml_span_t doc = { txt, txt + len };
  xml_span_t tag;
  xml_span_t body;
  char url[NIP_GUIDES][HLS_URL];
  int count = 0;
  int i;

  while (count < NIP_GUIDES && xml_next(&doc, "TagRef", &tag, &body)) {
    xml_text(body, url[count], sizeof(url[count]));
    if (url[count][0] != '\0')
      count++;
  }
  for (i = 0; i < count && count == n->ndocs; i++)
    if (strcmp(url[i], n->doc[i].url))
      break;
  if (i == count && count == n->ndocs)
    return;                     /* as it was */
  memset(n->doc, 0, sizeof(n->doc));
  for (i = 0; i < count; i++)
    nip_copy(n->doc[i].url, sizeof(n->doc[i].url), url[i]);
  n->ndocs = count;
  for (i = 0; i < count; i++)
    nip_log(n, 7, "nip: a document of the guide: %s", n->doc[i].url);
  nip_guide_again(n);
  flute_ask_again(n->flute);
}

/* the service is named: as the host calls it, else from the list when it
 * has the manifest, else by what the service information or a service
 * description says of it, else by the directory of the manifest */
static void
nip_names ( nip_t *n )
{
  const nip_service_t *sv = n->pres_url[0] ? nip_service_of(n, n->pres_url) : NULL;

  if (sv != NULL) {
    nip_copy(n->name, sizeof(n->name), sv->name);
    nip_copy(n->provider, sizeof(n->provider), sv->provider);
    if (strcmp(n->logo_url, sv->logo)) {
      nip_copy(n->logo_url, sizeof(n->logo_url), sv->logo);
      free(n->logo);
      n->logo = NULL;
      flute_ask_again(n->flute);
    }
    if (strcmp(n->guide_ref, sv->guide)) {
      nip_copy(n->guide_ref, sizeof(n->guide_ref), sv->guide);
      nip_guide_again(n);
    }
  } else if (n->pres_url[0] != '\0') {
    /* (not in a list) */
    if (nip_note_of(n, n->pres_url) != NULL)
      nip_copy(n->name, sizeof(n->name), nip_note_of(n, n->pres_url));
    else
      nip_path_label(n->pres_url, n->name, sizeof(n->name));
  }
  if (n->given[0] != '\0')
    nip_copy(n->name, sizeof(n->name), n->given);
}

/* what names the service and its programmes goes out before each of its
 * segments: the SDT (HLS has none), and the sections of its guide, a part
 * of them each time */
static void
nip_sdt ( nip_t *n )
{
  uint8_t sec[TS_SECTION_MAX];
  uint32_t said;
  size_t l;
  int count;
  const int64_t today = (int64_t)time(NULL) / 86400;

  if (!n->have_ids)
    return;
  if (n->logo != NULL && n->ops.logo != NULL &&
      (n->logo_told == 0 || (n->logo_told == 1 && n->segments >= n->logo_again))) {
    n->ops.logo(n->opaque, n->sid, !memcmp(n->logo, "\x89PNG", 4) ? "image/png" : "image/jpeg",
                n->logo, n->logo_len);
    if (n->logo_told++ == 0)
      n->logo_again = n->segments + NIP_LOGO_AGAIN;
  }
  if (n->eit_stale || today != n->eit_day) {
    n->eit_stale = 0;
    n->eit_pos = 0;
    n->eit_day = today;
    if (!nip_eit_build(&n->guide, n->sid, n->tsid, NIP_SDT_ONID, today, &n->eit))
      nip_log(n, 3, "nip: no memory for the guide");
    else if (n->eit.n > 0)
      nip_log(n, 6, "nip: %s: guide of %d events in %d sections; %d without a description left out, "
              "%d had no room", n->name[0] ? n->name : "service", n->eit.events, n->eit.n,
              n->eit.untold, n->eit.dropped);
  }
  /* (a table that says something else than the last one is a new version
   * of it: a receiver reads a version once) */
  said = decap_crc32_mpeg(decap_crc32_mpeg(0xffffffffu, (const uint8_t *)n->name, strlen(n->name)),
                          (const uint8_t *)n->provider, strlen(n->provider)) + (uint32_t)(n->eit.n > 0);
  if (said != n->sdt_said) {
    n->sdt_said = said;
    n->sdt_version = (n->sdt_version + 1) & 0x1f;
  }
  l = ts_sdt(sec, n->tsid, NIP_SDT_ONID, n->sid, 0x01, n->provider, n->name, n->sdt_version, n->eit.n > 0);
  ts_section_out(sec, l, TS_PID_SDT, &n->sdt_cc, nip_out, n);
  for (count = (n->eit.n + NIP_EIT_ROUND - 1) / NIP_EIT_ROUND; count > 0; count--) {
    if (n->eit_pos >= n->eit.n)
      n->eit_pos = 0;
    ts_section_out(n->eit.sec[n->eit_pos], n->eit.len[n->eit_pos], TS_PID_EIT, &n->eit_cc, nip_out, n);
    n->eit_pos++;
  }
}

/* what went out so far ends in a gap: the next packet of each PID is not
 * the one that follows (a receiver sees the gap by that) - of segments of a
 * TS, and of the streams and tables made of MP4 fragments */
static void
nip_cc_gap ( nip_t *n )
{
  int pid;

  for (pid = 0; pid < 8192; pid++)
    n->cc[pid] = (uint8_t)((n->cc[pid] + 1) & 15);
  n->trk[0].pes.cc = (uint8_t)((n->trk[0].pes.cc + 1) & 15);
  n->trk[1].pes.cc = (uint8_t)((n->trk[1].pes.cc + 1) & 15);
  n->pat_cc = (uint8_t)((n->pat_cc + 1) & 15);
  n->pmt_cc = (uint8_t)((n->pmt_cc + 1) & 15);
}

/* a segment of a transport stream goes out as it is, behind an SDT that
 * names its service (HLS has none) - but for its continuity counters: they
 * go on from the segment before, whichever variant that was of (each
 * variant counts for itself, and a receiver takes a jump for a loss) */
static void
nip_segment_ts ( nip_t *n, uint8_t *d, size_t len )
{
  uint16_t pmt;
  size_t i;
  size_t from;

  len -= len % 188;
  if (len == 0 || d[0] != 0x47)
    return;
  if (!n->have_ids && ts_pat_find(d, len, &n->tsid, &n->sid, &pmt))
    n->have_ids = 1;
  nip_sdt(n);
  /* (what the segment has on the PIDs of SDT and EIT is left out: theirs
   * are written here, and two writers of a PID break its counter) */
  for (i = 0, from = 0; i + 188 <= len; i += 188) {
    const unsigned pid = (((unsigned)d[i + 1] & 0x1f) << 8) | d[i + 2];
    if (pid != TS_PID_SDT && pid != TS_PID_EIT) {
      if (pid != 0x1fff) {
        if (!(n->cc_seen[pid / 8] & (1 << (pid % 8)))) {
          n->cc_seen[pid / 8] |= (uint8_t)(1 << (pid % 8));
          n->cc[pid] = d[i + 3] & 15;
        } else if (d[i + 3] & 0x10) {
          n->cc[pid] = (uint8_t)((n->cc[pid] + 1) & 15);
        }
        d[i + 3] = (uint8_t)((d[i + 3] & 0xf0) | n->cc[pid]);
      }
      continue;
    }
    if (i > from)
      nip_out(n, d + from, i - from);
    from = i + 188;
  }
  if (len > from)
    nip_out(n, d + from, len - from);
}

/* --- MP4 fragments ------------------------------------------------------- */

/* how far the time a is after b (90 kHz): a difference of 33 bits, within
 * some 13 hours */
static int64_t
nip_apart ( uint64_t a, uint64_t b )
{
  return (int64_t)((a - b) << 31) >> 31;
}

/* a time of a track as the transport stream has it: in 90 kHz, less what the
 * edit list of the track leaves out */
static uint64_t
nip_time ( const mp4_track_t *t, uint64_t time )
{
  const int64_t s = (int64_t)(time - (uint64_t)t->shift);
  const int64_t ts = (int64_t)t->timescale;

  return ((uint64_t)(s / ts) * 90000 + (uint64_t)(s % ts * 90000 / ts) + NIP_TS_OFFSET) & 0x1ffffffffULL;
}

typedef struct nip_collect {
  nip_t *n;
  int    trk;
} nip_collect_t;

static int
nip_sample ( void *opaque, const mp4_sample_t *sm )
{
  const nip_collect_t *c = opaque;
  nip_t *n = c->n;
  const mp4_track_t *t = &n->trk[c->trk].mp4;
  nip_au_t *a;
  int cap;

  if (n->nau == NIP_AUS)
    return 1;
  if (n->nau == n->aucap) {
    cap = n->aucap ? n->aucap * 2 : 512;
    if ((a = realloc(n->au, sizeof(*a) * (size_t)cap)) == NULL)
      return 1;
    n->au = a;
    n->aucap = cap;
  }
  a = &n->au[n->nau++];
  a->dts = nip_time(t, sm->dts);
  a->pts = nip_time(t, sm->dts + (uint64_t)sm->cto);
  a->data = sm->data;
  a->size = sm->size;
  a->trk = (uint8_t)c->trk;
  a->sync = (uint8_t)sm->sync;
  return 0;
}

static int
nip_au_cmp ( const void *a, const void *b )
{
  const nip_au_t *x = a;
  const nip_au_t *y = b;

  const int64_t d = nip_apart(x->dts, y->dts);

  if (d != 0)
    return d < 0 ? -1 : 1;
  return (int)x->trk - (int)y->trk;
}

static void
nip_tables ( nip_t *n )
{
  uint8_t sec[TS_SECTION_MAX];
  ts_es_t es[2];
  size_t l;
  uint32_t said;
  int count = 0;
  int i;

  for (i = 0; i < 2; i++) {
    const nip_track_t *t = &n->trk[i];
    if (!t->have_init)
      continue;
    memset(&es[count], 0, sizeof(es[0]));
    es[count].pid = t->pes.pid;
    es[count].type = t->mp4.codec == MP4_H264 ? 0x1b : t->mp4.codec == MP4_HEVC ? 0x24 : 0x0f;
    memcpy(es[count].lang, t->lang, 4);
    count++;
  }
  l = ts_pat(sec, n->tsid, n->sid, NIP_PID_PMT);
  ts_section_out(sec, l, TS_PID_PAT, &n->pat_cc, nip_out, n);
  /* (streams other than the last time - another codec, another language,
   * one more or less: a new version) */
  said = decap_crc32_mpeg(0xffffffffu, (const uint8_t *)es, sizeof(es[0]) * (size_t)count) + (uint32_t)count;
  if (said != n->pmt_said) {
    if (n->tables_any)
      n->pmt_version = (n->pmt_version + 1) & 0x1f;
    n->pmt_said = said;
  }
  l = ts_pmt(sec, n->sid, es, count, n->pmt_version);
  ts_section_out(sec, l, NIP_PID_PMT, &n->pmt_cc, nip_out, n);
}

/* a video sample - NAL units, each behind its length - as an access unit of
 * a transport stream: behind start codes, an access unit delimiter first,
 * and before a picture decoding can start at the parameter sets (unless the
 * sample has its own). Returns its length in n->aubuf, 0 when it is broken */
static size_t
nip_video_au ( nip_t *n, const nip_track_t *t, const nip_au_t *a )
{
  static const uint8_t aud264[] = { 0, 0, 0, 1, 0x09, 0xf0 };
  static const uint8_t aud265[] = { 0, 0, 0, 1, 0x46, 0x01, 0x50 };
  const int hevc = t->mp4.codec == MP4_HEVC;
  size_t need = sizeof(aud265) + t->mp4.ps_len;
  uint8_t *b;
  size_t o = 0;
  size_t i = 0;
  size_t l;
  int k;
  int own_ps = 0;
  int type;

  /* (whether it has parameter sets of its own, and how long it becomes) */
  while (i + (size_t)t->mp4.nal_len < a->size) {
    for (l = 0, k = 0; k < t->mp4.nal_len; k++)
      l = (l << 8) | a->data[i + (size_t)k];
    i += (size_t)t->mp4.nal_len;
    if (l == 0 || l > a->size - i)
      return 0;
    type = hevc ? (a->data[i] >> 1) & 0x3f : a->data[i] & 0x1f;
    if (hevc ? (type >= 32 && type <= 34) : type == 7)
      own_ps = 1;
    need += 4 + l;
    i += l;
  }
  if (need > n->aubuf_len) {
    if ((b = realloc(n->aubuf, need + need / 2)) == NULL)
      return 0;
    n->aubuf = b;
    n->aubuf_len = need + need / 2;
  }
  b = n->aubuf;
  memcpy(b, hevc ? aud265 : aud264, hevc ? sizeof(aud265) : sizeof(aud264));
  o = hevc ? sizeof(aud265) : sizeof(aud264);
  if (a->sync && !own_ps && t->mp4.ps_len) {
    memcpy(b + o, t->mp4.ps, t->mp4.ps_len);
    o += t->mp4.ps_len;
  }
  for (i = 0; i + (size_t)t->mp4.nal_len < a->size; ) {
    for (l = 0, k = 0; k < t->mp4.nal_len; k++)
      l = (l << 8) | a->data[i + (size_t)k];
    i += (size_t)t->mp4.nal_len;
    type = hevc ? (a->data[i] >> 1) & 0x3f : a->data[i] & 0x1f;
    /* (a delimiter of its own: ours is there) */
    if (!(hevc ? type == 35 : type == 9)) {
      memcpy(b + o, "\0\0\0\1", 4);
      memcpy(b + o + 4, a->data + i, l);
      o += 4 + l;
    }
    i += l;
  }
  return o;
}

/* an AAC frame behind an ADTS header */
static size_t
nip_audio_au ( nip_t *n, const nip_track_t *t, const nip_au_t *a )
{
  const size_t len = (size_t)a->size + 7;
  uint8_t *b;

  if (len > 0x1fff)
    return 0;
  if (len > n->aubuf_len) {
    if ((b = realloc(n->aubuf, len + 1024)) == NULL)
      return 0;
    n->aubuf = b;
    n->aubuf_len = len + 1024;
  }
  b = n->aubuf;
  b[0] = 0xff;
  b[1] = 0xf1;                  /* MPEG-4, no CRC */
  b[2] = (uint8_t)(((t->mp4.aot - 1) << 6) | (t->mp4.sfi << 2) | (t->mp4.channels >> 2));
  b[3] = (uint8_t)(((t->mp4.channels & 3) << 6) | (len >> 11));
  b[4] = (uint8_t)(len >> 3);
  b[5] = (uint8_t)(((len & 7) << 5) | 0x1f);
  b[6] = 0xfc;
  memcpy(b + 7, a->data, a->size);
  return len;
}

/* Pictures that are shown in another order than they are decoded in may have
 * negative composition offsets (CMAF writes them this way): their fragment has
 * them shown before they are decoded, which a transport stream must not say.
 * All pictures of the track are therefore decoded earlier, by the most that
 * any of them has been ahead so far */
static void
nip_reorder ( nip_t *n )
{
  nip_track_t *t = &n->trk[0];
  int64_t d;
  int i;

  for (i = 0; i < n->nau; i++) {
    d = nip_apart(n->au[i].dts, n->au[i].pts);
    if (n->au[i].trk == 0 && d > (int64_t)t->lead)
      t->lead = d < NIP_REORDER ? (uint64_t)d : NIP_REORDER;
  }
}

/* when a picture is decoded: earlier than its fragment says, by the lead of
 * its track, but after the picture before it (which may have gone out with a
 * smaller lead) and no later than it is shown */
static uint64_t
nip_decoded ( nip_track_t *t, const nip_au_t *a )
{
  uint64_t dts = (a->dts - t->lead) & 0x1ffffffffULL;
  int64_t d;

  if (t->have_dts && (d = nip_apart(dts, t->dts)) <= 0 && d > -NIP_REORDER)
    dts = (t->dts + 1) & 0x1ffffffffULL;
  if (nip_apart(dts, a->pts) > 0)
    dts = a->pts;
  t->dts = dts;
  t->have_dts = 1;
  return dts;
}

/* a segment of the video rendition and the one of the audio rendition that
 * goes with it (NULL: none, or lost; the same one when the variant has both
 * in its segments) as a piece of transport stream */
static void
nip_segment_mp4 ( nip_t *n, const uint8_t *v, size_t vlen, const uint8_t *au, size_t aulen )
{
  const uint64_t most = NIP_GROWTH(vlen + aulen) / 188;
  nip_collect_t c = { n, 0 };
  const nip_au_t *a;
  const nip_track_t *t;
  uint64_t before;
  size_t l;
  int i;

  n->nau = 0;
  if (n->trk[0].have_init)
    mp4_fragments(v, vlen, &n->trk[0].mp4, nip_sample, &c);
  nip_reorder(n);
  c.trk = 1;
  if (au != NULL && n->trk[1].have_init)
    mp4_fragments(au, aulen, &n->trk[1].mp4, nip_sample, &c);
  if (n->nau == 0)
    return;
  qsort(n->au, (size_t)n->nau, sizeof(n->au[0]), nip_au_cmp);
  if (!n->have_ids) {
    n->tsid = n->port;
    n->sid = 1;
    n->have_ids = 1;
  }
  nip_sdt(n);
  before = n->st.packets;
  for (i = 0; i < n->nau; i++) {
    a = &n->au[i];
    t = &n->trk[a->trk];
    /* (no proper segment grows by that much) */
    if (n->st.packets - before > most) {
      if (!n->cut)
        nip_log(n, 4, "nip: %s: a segment of %zu bytes became more than %llu packets: the rest of it is left out",
                n->name[0] ? n->name : "service", vlen + aulen, (unsigned long long)most);
      n->cut = 1;
      break;
    }
    if (!n->tables_any || ((a->dts - n->tables_at) & 0x1ffffffffULL) >= NIP_TABLES_EVERY) {
      nip_tables(n);
      n->tables_at = a->dts;
      n->tables_any = 1;
    }
    if (t->mp4.codec == MP4_AAC) {
      if ((l = nip_audio_au(n, t, a)) != 0)
        ts_pes_out(&n->trk[a->trk].pes, n->aubuf, l, a->pts, a->pts,
                   /* (a service without video: its audio carries the clock) */
                   !n->trk[0].have_init || n->trk[0].mp4.codec == MP4_AAC,
                   (a->dts - NIP_PCR_LEAD) & 0x1ffffffffULL, 1, nip_out, n);
    } else if ((l = nip_video_au(n, t, a)) != 0) {
      ts_pes_out(&n->trk[a->trk].pes, n->aubuf, l, a->pts, nip_decoded(&n->trk[a->trk], a), 1,
                 (a->dts - NIP_PCR_LEAD) & 0x1ffffffffULL, a->sync, nip_out, n);
    }
  }
}

/* --- the order ---------------------------------------------------------- */

static void
nip_done_add ( nip_t *n, const char *url )
{
  n->done[n->donepos] = nip_url_sum(url);
  n->donepos = (n->donepos + 1) % NIP_DONE;
  if (n->ndone < NIP_DONE)
    n->ndone++;
}

static int
nip_done ( const nip_t *n, const char *url )
{
  const uint32_t h = nip_url_sum(url);
  int i;

  for (i = 0; i < n->ndone; i++)
    if (n->done[i] == h)
      return 1;
  return 0;
}

static void
nip_pending_drop ( nip_t *n, int i )
{
  free(n->pending[i].data);
  memmove(&n->pending[i], &n->pending[i + 1], sizeof(n->pending[0]) * (size_t)(n->npending - i - 1));
  n->npending--;
}

static int
nip_pending_find ( const nip_t *n, const char *url )
{
  int j;

  for (j = 0; j < n->npending; j++)
    if (nip_same(n->pending[j].url, url))
      return j;
  return -1;
}

/* a later segment of the list than i waits already: what is not here by
 * now will not come */
static int
nip_later_waits ( const nip_t *n, const hls_media_t *md, int i )
{
  int k;

  for (k = i + 1; k < md->nsegments; k++)
    if (nip_pending_find(n, md->segment[k].url) >= 0)
      return 1;
  return 0;
}

/* MP4 fragments: the service has segments of its own for the audio */
static int
nip_fmp4 ( const nip_t *n )
{
  return n->trk[0].media.map[0] != '\0' ||
         (n->trk[0].media.nsegments > 0 && nip_ext(n->trk[0].media.segment[0].url, ".m4s"));
}

/* another variant whose list was read and whose numbers are known as the
 * variant taken counts them, and the number of its segment k so */
static int
nip_alt_known ( const nip_alt_t *al )
{
  return al->have && al->mapped;
}

static uint64_t
nip_alt_seq ( const nip_alt_t *al, int k )
{
  return al->media.segment[k].seq - al->shift;
}

/* How the other variants count: the segment of a variant that waits and
 * starts with the last one that went out (the closest, within half the
 * length of that one, a second at most) has its number. Asked again before
 * each number, so that a variant whose numbers went another way than those
 * of the variant taken (its packager started anew) is known anew as soon as
 * such a segment of it is here */
static void
nip_alt_map ( nip_t *n )
{
  const int64_t near = n->last_ms > 0 && n->last_ms < 2000 ? (int64_t)n->last_ms * 45 : 90000;
  uint64_t pts;
  int64_t best_d;
  int64_t d;
  int best;
  int a;
  int k;
  int j;

  if (!n->have_last)
    return;
  for (a = 0; a < n->nalt; a++) {
    nip_alt_t *al = &n->alt[a];
    best = -1;
    best_d = near;
    for (k = 0; al->have && k < al->media.nsegments; k++) {
      if ((j = nip_pending_find(n, al->media.segment[k].url)) < 0 ||
          !ts_first_pts(n->pending[j].data, n->pending[j].len, &pts))
        continue;
      d = nip_apart(pts, n->last_pts);
      if (d < 0)
        d = -d;
      if (d < best_d) {
        best_d = d;
        best = k;
      }
    }
    if (best >= 0) {
      al->shift = al->media.segment[best].seq - (n->next_seq - 1);
      al->mapped = 1;
    }
  }
}

/* a segment of another variant with a later number than seq waits: the one
 * of this number is due */
static int
nip_alt_later ( const nip_t *n, uint64_t seq )
{
  int a;
  int k;

  for (a = 0; a < n->nalt; a++)
    for (k = 0; nip_alt_known(&n->alt[a]) && k < n->alt[a].media.nsegments; k++)
      if (nip_alt_seq(&n->alt[a], k) > seq && nip_pending_find(n, n->alt[a].media.segment[k].url) >= 0)
        return 1;
  return 0;
}

/* the segment of the number seq of another variant that is here, the best
 * variant first: its place among those that wait (-1 none), which variant,
 * its entry in the list of that variant. It is taken only when it starts
 * where the segment before ended (within a second): the variants of a
 * presentation show the same at the same time */
static int
nip_alt_find ( nip_t *n, uint64_t seq, int *which, const hls_segment_t **seg )
{
  uint64_t pts;
  int64_t d;
  int a;
  int k;
  int j;

  if (!n->have_last)
    return -1;
  for (a = 0; a < n->nalt; a++)
    for (k = 0; nip_alt_known(&n->alt[a]) && k < n->alt[a].media.nsegments; k++) {
      if (nip_alt_seq(&n->alt[a], k) != seq)
        continue;
      if ((j = nip_pending_find(n, n->alt[a].media.segment[k].url)) < 0)
        break;
      if (!ts_first_pts(n->pending[j].data, n->pending[j].len, &pts))
        break;
      d = nip_apart(pts, n->last_pts + (uint64_t)n->last_ms * 90);
      if (d < -90000 || d > 90000)
        break;
      *which = a;
      *seg = &n->alt[a].media.segment[k];
      return j;
    }
  return -1;
}

/* why no other variant stood in for the segment of a number, for the log:
 * of each one whether its list has the number, whether the segment came,
 * and how far it starts from where the one before ended */
static void
nip_alt_why ( nip_t *n, uint64_t seq, char *buf, size_t len )
{
  char one[160];
  uint64_t pts;
  int64_t d;
  int a;
  int k;
  int j;

  buf[0] = '\0';
  for (a = 0; a < n->nalt; a++) {
    const nip_alt_t *al = &n->alt[a];
    const char *what = "its list does not have the number";
    char apart[96];

    if (!al->have)
      what = "no list of it yet";
    else if (!al->mapped)
      what = "how it counts is not known yet";
    for (k = 0; nip_alt_known(al) && k < al->media.nsegments; k++)
      if (nip_alt_seq(al, k) == seq) {
        what = "did not come";
        if ((j = nip_pending_find(n, al->media.segment[k].url)) >= 0) {
          what = "here, without a time stamp";
          if (!n->have_last) {
            what = "here, but no segment went out before it";
          } else if (ts_first_pts(n->pending[j].data, n->pending[j].len, &pts)) {
            d = nip_apart(pts, n->last_pts + (uint64_t)n->last_ms * 90);
            snprintf(apart, sizeof(apart), "here, but starts %d s from where the last one ended",
                     (int)(d / 90000));
            what = apart;
          }
        }
        break;
      }
    snprintf(one, sizeof(one), "%s%dx%d: %s", a ? "; " : "", al->width, al->height, what);
    nip_cat(buf, len, one);
  }
  if (n->nalt == 0)
    nip_copy(buf, len, "there is no other variant");
}

/* a segment of a TS that goes out now: where it starts and how long it is */
static void
nip_last ( nip_t *n, const uint8_t *d, size_t len, uint32_t ms )
{
  uint64_t pts;

  if (ts_first_pts(d, len, &pts)) {
    n->last_pts = pts;
    n->have_last = 1;
  } else if (n->have_last) {
    n->last_pts += (uint64_t)n->last_ms * 90;
  }
  n->last_ms = ms;
}

static int
nip_overtaken ( void *opaque, const flute_file_t *f )
{
  const nip_t *n = opaque;

  return NIP_KIND(f->tag) == NIP_F_SEGMENT && NIP_SINCE(f->tag) + NIP_STALE <= NIP_NOW(n);
}

/* a segment the playlist has did not come whole: what came of it is said
 * (and given up) */
typedef struct nip_gone {
  nip_t      *n;
  const char *url;
  int         found;
} nip_gone_t;

static int
nip_gone_file ( void *opaque, const flute_file_t *f )
{
  nip_gone_t *g = opaque;

  if (NIP_KIND(f->tag) != NIP_F_SEGMENT || !nip_same(f->location, g->url))
    return 0;
  g->found = 1;
  nip_log(g->n, 4, "nip: %s: a segment did not come whole, %u of its %u symbols (%s)",
          g->n->name[0] ? g->n->name : "service", f->came, f->symbols, nip_tail(f->location));
  return 1;
}

/* (the same without a word: another variant stood in for it) */
static int
nip_gone_quiet ( void *opaque, const flute_file_t *f )
{
  return NIP_KIND(f->tag) == NIP_F_SEGMENT && nip_same(f->location, (const char *)opaque);
}

static void
nip_gone ( nip_t *n, const char *url )
{
  nip_gone_t g = { n, url, 0 };

  flute_forget(n->flute, nip_gone_file, &g);
  if (!g.found)
    nip_log(n, 4, "nip: %s: a segment did not come, no table listed it in time (%s)",
            n->name[0] ? n->name : "service", nip_tail(url));
}

/* --- segments of a TS: by their numbers, from whichever variant has them --- */

/* a later segment than seq of the variant taken waits */
static int
nip_own_later ( const nip_t *n, uint64_t seq )
{
  const hls_media_t *md = &n->trk[0].media;
  int k;

  for (k = 0; k < md->nsegments; k++)
    if (md->segment[k].seq > seq && nip_pending_find(n, md->segment[k].url) >= 0)
      return 1;
  return 0;
}

/* another variant lists the number seq */
static int
nip_alt_lists ( const nip_t *n, uint64_t seq )
{
  int a;
  int k;

  for (a = 0; a < n->nalt; a++)
    for (k = 0; nip_alt_known(&n->alt[a]) && k < n->alt[a].media.nsegments; k++)
      if (nip_alt_seq(&n->alt[a], k) == seq)
        return 1;
  return 0;
}

/* the first number after seq a list of any variant has (seq + 1: none) -
 * of one whose numbers are known */
static uint64_t
nip_listed_after ( const nip_t *n, uint64_t seq )
{
  const hls_media_t *md = &n->trk[0].media;
  uint64_t next = 0;
  uint64_t s;
  int a;
  int k;

  for (k = 0; k < md->nsegments; k++)
    if (md->segment[k].seq > seq && (next == 0 || md->segment[k].seq < next))
      next = md->segment[k].seq;
  for (a = 0; a < n->nalt; a++)
    for (k = 0; nip_alt_known(&n->alt[a]) && k < n->alt[a].media.nsegments; k++)
      if ((s = nip_alt_seq(&n->alt[a], k)) > seq && (next == 0 || s < next))
        next = s;
  return next != 0 ? next : seq + 1;
}

/* Segments of a TS go out by their numbers: the next one is the one of the
 * variant taken when it is here. When it is not, and a later segment of any
 * variant is (it is due: the sender is past it), the segment of that number
 * of another variant goes out for it - the variants of a presentation show
 * the same at the same time, in segments that start alike. They need not
 * count alike: the numbers of another variant are taken as those of the
 * variant taken by the start of its segments (nip_alt_map), and say nothing
 * before that is known. A sender leaves out segments of one variant for a
 * while, and then its playlist stands still too: the numbers go on by what
 * the other variants list. A number no variant has is lost. */
static void
nip_emit_ts ( nip_t *n )
{
  const hls_media_t *md = &n->trk[0].media;
  const hls_segment_t *sg;
  const hls_segment_t *asg;
  char why[320];
  uint64_t seq;
  uint64_t next;
  int which;
  int i;
  int j;

  if (!n->started) {
    /* the first one of the variant taken that is here begins */
    for (i = 0; i < md->nsegments; i++)
      if (nip_pending_find(n, md->segment[i].url) >= 0)
        break;
    if (i == md->nsegments)
      return;
    n->next_seq = md->segment[i].seq;
    n->started = 1;
  }
  for (;;) {
    nip_alt_map(n);
    seq = n->next_seq;
    sg = NULL;
    for (i = 0; i < md->nsegments; i++)
      if (md->segment[i].seq == seq) {
        sg = &md->segment[i];
        break;
      }
    if (sg != NULL && (j = nip_pending_find(n, sg->url)) >= 0) {
      if (n->alt_now >= 0) {
        n->alt_now = -1;
        nip_log(n, 6, "nip: %s: the segments of its variant come again", n->name[0] ? n->name : "service");
      }
      nip_last(n, n->pending[j].data, n->pending[j].len, sg->ms);
      nip_segment_ts(n, n->pending[j].data, n->pending[j].len);
      nip_pending_drop(n, j);
    } else if (!nip_own_later(n, seq) && !nip_alt_later(n, seq)) {
      break;                    /* it may still come */
    } else if ((j = nip_alt_find(n, seq, &which, &asg)) >= 0) {
      if (n->alt_now != which) {
        n->alt_now = which;
        nip_log(n, 4, "nip: %s: segments of its variant do not come (from number %llu on): those of %dx%d go out",
                n->name[0] ? n->name : "service", (unsigned long long)seq, n->alt[which].width,
                n->alt[which].height);
      }
      nip_last(n, n->pending[j].data, n->pending[j].len, asg->ms);
      nip_segment_ts(n, n->pending[j].data, n->pending[j].len);
      nip_done_add(n, n->pending[j].url);
      nip_pending_drop(n, j);
      if (sg != NULL)
        flute_forget(n->flute, nip_gone_quiet, (void *)(uintptr_t)sg->url);
    } else {
      /* no variant has it: what goes out next does not follow - said by
       * the counters, and the time goes on by what is missing. A number
       * no list has, where the lists went on further ahead (their numbers
       * jumped), is one gap up to the next number they have: where the
       * segment before ended says nothing of what comes then */
      next = sg == NULL && !nip_alt_lists(n, seq) ? nip_listed_after(n, seq) : seq + 1;
      n->st.lost++;
      if (sg != NULL)
        nip_gone(n, sg->url);
      if (next > seq + 1) {
        nip_log(n, 4, "nip: %s: nothing goes out for the numbers %llu to %llu (no list has them)",
                n->name[0] ? n->name : "service", (unsigned long long)seq, (unsigned long long)(next - 1));
        n->have_last = 0;
      } else {
        nip_alt_why(n, seq, why, sizeof(why));
        nip_log(n, 4, "nip: %s: nothing goes out for the segment of the number %llu (%s)",
                n->name[0] ? n->name : "service", (unsigned long long)seq, why);
      }
      nip_cc_gap(n);
      if (n->have_last)
        n->last_pts += (uint64_t)n->last_ms * 90;
      if (sg != NULL) {
        n->last_ms = sg->ms;
        nip_done_add(n, sg->url);
      }
      n->next_seq = next;
      continue;
    }
    if (sg != NULL)
      nip_done_add(n, sg->url);
    n->segments++;
    n->next_seq = seq + 1;
  }
}

/* the audio segment that goes with a video segment, in the list of the
 * audio: the one of its number - or, where the addresses have the times,
 * the one that starts nearest to it, within half of it (the segments of
 * both are not cut at the very same time); as many as it has: none */
static int
nip_audio_of ( const hls_media_t *ad, const hls_media_t *md, const hls_segment_t *sg )
{
  const uint64_t half = sg->ms ? sg->ms * (uint64_t)500 : 500000;
  uint64_t d;
  uint64_t least = half + 1;
  int best = ad->nsegments;
  int k;

  for (k = 0; k < ad->nsegments; k++) {
    if (!md->by_time || !ad->by_time) {
      if (ad->segment[k].seq == sg->seq)
        return k;
      continue;
    }
    d = ad->segment[k].seq > sg->seq ? ad->segment[k].seq - sg->seq : sg->seq - ad->segment[k].seq;
    if (d < least) {
      least = d;
      best = k;
    }
  }
  return best;
}

/* MP4 fragments: what waits and has its turn goes out, the segments in the order of the
 * media playlist. One that the playlist had before one that waits and that
 * did not come is lost - the next goes */
static void
nip_emit_mp4 ( nip_t *n )
{
  const hls_media_t *md = &n->trk[0].media;
  const hls_media_t *ad = &n->trk[1].media;
  const hls_segment_t *sg;
  const int audio = n->trk[1].url[0] != '\0';
  int i;
  int j;
  int k;
  int ja;
  int with;

  /* (MP4 fragments say nothing without what their initialisation says) */
  if (!n->trk[0].have_init || (audio && !n->trk[1].have_init && !n->started))
    return;
  for (i = 0; i < md->nsegments; i++) {
    sg = &md->segment[i];
    if (n->started && sg->seq < n->next_seq)
      continue;
    j = nip_pending_find(n, sg->url);
    if (j < 0) {
      /* not here: the newest may still come; before the start the first
       * that is here begins */
      if (!n->started || !nip_later_waits(n, md, i))
        continue;
      n->st.lost++;
      nip_gone(n, sg->url);
      nip_cc_gap(n);
      nip_done_add(n, sg->url);
      n->next_seq = sg->seq + 1;
      continue;
    }
    {
      /* its audio: a segment of the other list */
      ja = -1;
      if (audio && n->trk[1].have) {
        k = nip_audio_of(ad, md, sg);
        if (k < ad->nsegments) {
          ja = nip_pending_find(n, ad->segment[k].url);
          /* (the segment of the video itself: no audio of its own) */
          if (ja == j)
            ja = -1;
          /* (it comes beside the video: waited for until a later one is here) */
          if (ja < 0 && !nip_later_waits(n, ad, k) && !nip_later_waits(n, md, i))
            return;
        } else if (!nip_later_waits(n, md, i)) {
          return;               /* its list does not have it yet */
        }
      } else if (audio && !nip_later_waits(n, md, i)) {
        return;
      }
      if (audio && ja < 0) {
        n->st.lost++;
        n->trk[1].pes.cc = (uint8_t)((n->trk[1].pes.cc + 1) & 15);
      }
      /* (its sound is in the other segment, or in this one) */
      with = audio ? ja : n->trk[1].have_init ? j : -1;
      nip_segment_mp4(n, n->pending[j].data, n->pending[j].len,
                      with >= 0 ? n->pending[with].data : NULL, with >= 0 ? n->pending[with].len : 0);
      if (ja >= 0) {
        nip_done_add(n, n->pending[ja].url);
        nip_pending_drop(n, ja);
        j = nip_pending_find(n, sg->url);
      }
    }
    if (j >= 0)
      nip_pending_drop(n, j);
    nip_done_add(n, sg->url);
    n->segments++;
    n->started = 1;
    n->next_seq = sg->seq + 1;
  }
}

/* the lists of the service by their numbers as the variant taken counts:
 * the one of its variant (0), of its audio (1), of the other variants (2
 * on) - *shift what is taken off a number of it; NULL for another variant
 * whose numbers are not known (its segments wait until they are old) */
static const hls_media_t *
nip_list ( const nip_t *n, int k, uint64_t *shift )
{
  *shift = 0;
  if (k < 2)
    return &n->trk[k].media;
  if (!nip_alt_known(&n->alt[k - 2]))
    return NULL;
  *shift = n->alt[k - 2].shift;
  return &n->alt[k - 2].media;
}

/* a segment that waits has its turn yet: a list has it with a number that
 * is not past */
static int
nip_pending_due ( const nip_t *n, int j )
{
  const hls_media_t *l;
  uint64_t shift;
  int k;
  int i;

  for (k = 0; k < 2 + n->nalt; k++) {
    if ((l = nip_list(n, k, &shift)) == NULL)
      continue;
    for (i = 0; i < l->nsegments; i++)
      if (l->segment[i].seq - shift >= n->next_seq && nip_same(n->pending[j].url, l->segment[i].url))
        return 1;
  }
  return 0;
}

/* what waits and has its turn goes out, and what will not go any more is
 * given up */
static void
nip_emit ( nip_t *n )
{
  const hls_media_t *l;
  uint64_t shift;
  int i;
  int j;
  int k;

  if (n->trk[0].have) {
    if (nip_fmp4(n))
      nip_emit_mp4(n);
    else
      nip_emit_ts(n);
  }
  /* a segment that was taken and did not come whole for long will not come
   * any more (of one that was sent before this began only its listing
   * comes), and one that came whole and that no list has by then, or only
   * with a number that is past (or that of a variant whose numbers are not
   * known), is none that goes out - also while no playlist came */
  flute_forget(n->flute, nip_overtaken, n);
  for (j = n->npending - 1; j >= 0; j--)
    if (n->pending[j].since + NIP_STALE <= NIP_NOW(n) && !nip_pending_due(n, j))
      nip_pending_drop(n, j);
  /* what waits and is older than what went out will never go */
  for (k = 0; k < 2 + n->nalt; k++) {
    if ((l = nip_list(n, k, &shift)) == NULL)
      continue;
    for (j = n->npending - 1; j >= 0; j--)
      for (i = 0; n->started && i < l->nsegments; i++)
        if (l->segment[i].seq - shift < n->next_seq && nip_same(n->pending[j].url, l->segment[i].url)) {
          nip_pending_drop(n, j);
          break;
        }
  }
}

/* a file beside a media playlist (the playlist names a segment when it is
 * whole, not before: it is taken by where it is) */
static int
nip_beside ( const char *playlist, const char *location )
{
  const char *a = nip_tail(playlist);
  const char *b = nip_tail(location);
  const char *e = strrchr(a, '/');

  if (playlist[0] == '\0' || e == NULL)
    return 0;
  return !strncmp(a, b, (size_t)(e - a) + 1) && strchr(b + (e - a) + 1, '/') == NULL;
}

/* a file where the segments of a media playlist are: beside the playlist,
 * or beside the segments it names - those may lie in a directory of their
 * own ("480p/1796414447.m4s", SES on 19.2E) */
static int
nip_beside_media ( const char *playlist, const hls_media_t *md, const char *location )
{
  if (nip_beside(playlist, location))
    return 1;
  if (playlist[0] == '\0')
    return 0;
  if (md->map[0] != '\0' && nip_beside(md->map, location))
    return 1;
  return md->nsegments > 0 && nip_beside(md->segment[md->nsegments - 1].url, location);
}

static int
nip_segment_wanted ( const nip_t *n, const char *location )
{
  int i;

  if (n->encrypted)
    return 0;
  if (!(nip_ext(location, ".ts") || nip_ext(location, ".m4s") || nip_ext(location, ".m4v") ||
        nip_ext(location, ".m4a") || nip_ext(location, ".aac")))
    return 0;
  if (nip_beside_media(n->trk[0].url, &n->trk[0].media, location) ||
      nip_beside_media(n->trk[1].url, &n->trk[1].media, location))
    return 1;
  for (i = 0; i < n->nalt; i++)
    if (nip_beside_media(n->alt[i].url, &n->alt[i].media, location))
      return 1;
  return 0;
}

/* **************************************************************************
 * The files
 * *************************************************************************/

static void nip_dash_segment ( nip_t *n, const flute_file_t *f );

static int
nip_want_kind ( void *opaque, flute_file_t *f )
{
  nip_t *n = opaque;
  int i;
  int j;

  /* the playlists, of every session: a master may come in another one
   * than the media playlists it names */
  if ((nip_ext(f->location, ".m3u8") || nip_ext(f->location, ".mpd") ||
       !strncmp(f->type, "application/dash+xml", 20)) && f->length <= NIP_PLAYLIST) {
    f->tag = (void *)(intptr_t)NIP_F_PLAYLIST;
    return 1;
  }
  /* (a segment of a representation of DASH: its place in the list of that
   * one's segments - which is what tells a session, as a media playlist of
   * HLS does) */
  nip_dash_segment(n, f);
  /* the service list, and the service information file */
  if (!strncmp(f->type, "application/vnd.dvb.dvbi", 24) && f->length <= NIP_LIST) {
    f->tag = (void *)(intptr_t)NIP_F_LIST;
    return 1;
  }
  if (!strncmp(f->type, "application/xml+dvb-nip-sif", 27) && f->length <= NIP_PLAYLIST) {
    f->tag = (void *)(intptr_t)NIP_F_SIF;
    return 1;
  }
  /* the service descriptions of 3GPP, all in one file */
  if (!strncmp(f->type, "multipart/related", 17) && f->length <= NIP_PLAYLIST) {
    f->tag = (void *)(intptr_t)NIP_F_USD;
    return 1;
  }
  /* a probe: the network information, for the carriers of the network */
  if (n->port == 0 && n->ops.carrier != NULL && !strncmp(f->type, "application/xml+dvb-nip-nif", 27) &&
      f->length <= NIP_PLAYLIST) {
    f->tag = (void *)(intptr_t)NIP_F_NIF;
    return 1;
  }
  if (n->port == 0)
    return 0;
  /* the guide: the list of its documents, and the documents - large files
   * of a slow carousel, which are put together for all receivers of the
   * process and beyond the life of this one */
  if (!strncmp(f->type, "application/xml+dvb-nip-cgm", 27) && f->length <= NIP_PLAYLIST) {
    f->tag = (void *)(intptr_t)NIP_F_GUIDES;
    return 1;
  }
  for (i = 0; i < n->ndocs; i++) {
    nip_guide_doc_t *doc = &n->doc[i];
    if (f->length > NIP_STORE_FILE || !(nip_same(doc->url, f->location) || nip_under(doc->url, f->location)))
      continue;
    /* (a length the table does not say comes with the first piece) */
    if ((f->length != 0 && doc->length != f->length) || strcmp(doc->md5, f->md5) ||
        !nip_same(doc->file, f->location)) {
      /* (another file than the one read) */
      nip_copy(doc->file, sizeof(doc->file), f->location);
      nip_copy(doc->md5, sizeof(doc->md5), f->md5);
      doc->length = f->length;
      doc->packed = f->packed;
      if (doc->read)
        nip_guide_again(n);
    }
    if (nip_guide_try(n, doc))
      return 0;
    f->tag = (void *)(intptr_t)NIP_F_GUIDE;
    return FLUTE_PIECES;
  }
  /* what the initialisation segments of its renditions say (they come in
   * the session of the configuration, or in its own) */
  for (i = 0; i < 2 && !n->encrypted; i++)
    if (!n->trk[i].have_init && f->length <= NIP_PLAYLIST && nip_same(n->trk[i].init_url, f->location)) {
      f->tag = (void *)(intptr_t)(i ? NIP_F_INIT2 : NIP_F_INIT);
      return 1;
    }
  /* (a segment is told by its place beside a playlist of the service - a
   * variant that stands in may come in another session) */
  if (f->length <= NIP_SEGMENT && nip_segment_wanted(n, f->location)) {
    /* (not one that waits already, or went out: a table lists it again) */
    if (nip_pending_find(n, f->location) >= 0 || nip_done(n, f->location))
      return 0;
    for (j = 0; j < 2; j++)
      for (i = 0; n->started && i < n->trk[j].media.nsegments; i++)
        if (n->trk[j].media.segment[i].seq < n->next_seq &&
            nip_same(n->trk[j].media.segment[i].url, f->location))
          return 0;
    f->tag = (void *)(intptr_t)(NIP_F_SEGMENT | (NIP_NOW(n) << 8));
    return 1;
  }
  if (n->logo == NULL && nip_same(n->logo_url, f->location) && f->length <= NIP_PLAYLIST) {
    f->tag = (void *)(intptr_t)NIP_F_LOGO;
    return 1;
  }
  return 0;
}

/* a file of a table: what it is taken for, and the bytes a file of that kind
 * may have - a file whose table does not say its length is given up by
 * flute when its packets say more, before it takes room for it */
static int
nip_want ( void *opaque, flute_file_t *f )
{
  const int take = nip_want_kind(opaque, f);
  const int kind = NIP_KIND(f->tag);

  if (take != FLUTE_NO)
    f->max = kind == NIP_F_LIST ? NIP_LIST : kind == NIP_F_SEGMENT ? NIP_SEGMENT :
             kind == NIP_F_GUIDE ? NIP_STORE_FILE : NIP_PLAYLIST;
  return take;
}

/* the other variants of a presentation whose segments carry all of it (no
 * audio of its own beside them), the one of the highest rate first: what
 * stands in when a segment of the variant taken does not come */
static void
nip_alts ( nip_t *n, const hls_master_t *m, int taken )
{
  int order[HLS_VARIANTS];
  int count = 0;
  int i;
  int j;
  int t;

  free(n->alt);
  n->alt = NULL;
  n->nalt = 0;
  n->alt_now = -1;
  if (n->trk[1].url[0] != '\0')
    return;
  for (i = 0; i < m->nvariants; i++)
    if (i != taken && m->variant[i].url[0] != '\0' && strcmp(m->variant[i].url, m->variant[taken].url))
      order[count++] = i;
  for (i = 1; i < count; i++)
    for (j = i; j > 0 && m->variant[order[j]].bandwidth > m->variant[order[j - 1]].bandwidth; j--) {
      t = order[j];
      order[j] = order[j - 1];
      order[j - 1] = t;
    }
  if (count == 0 || (n->alt = calloc((size_t)count, sizeof(*n->alt))) == NULL)
    return;
  for (i = 0; i < count; i++) {
    nip_copy(n->alt[i].url, sizeof(n->alt[i].url), m->variant[order[i]].url);
    n->alt[i].width = m->variant[order[i]].width;
    n->alt[i].height = m->variant[order[i]].height;
  }
  n->nalt = count;
}

/* the language of a rendition as a transport stream tells it (ISO 639-2):
 * what a playlist has of three letters, and the two letter codes of the
 * languages seen so far; "" else */
static void
nip_lang ( const char *lang, char out[4] )
{
  static const char *const two[][2] = {
    { "en", "eng" }, { "fr", "fra" }, { "de", "deu" }, { "it", "ita" }, { "es", "spa" },
    { "ar", "ara" }, { "pt", "por" }, { "nl", "nld" }, { "pl", "pol" }, { "tr", "tur" },
  };
  size_t i;

  memset(out, 0, 4);
  if (strlen(lang) == 3) {
    memcpy(out, lang, 3);
    return;
  }
  for (i = 0; i < sizeof(two) / sizeof(two[0]); i++)
    if (!strncmp(lang, two[i][0], 2) && (lang[2] == '\0' || lang[2] == '-'))
      memcpy(out, two[i][1], 3);
}

/* the service takes a variant of a presentation: its media playlist, the
 * audio rendition of its group when that has segments of its own, the
 * other variants to stand in */
static void
nip_take ( nip_t *n, const nip_master_t *m, int v )
{
  int i;

  for (i = 0; i < 2; i++) {
    n->trk[i].url[0] = '\0';
    n->trk[i].have = 0;
    n->trk[i].media.nsegments = 0;
    n->trk[i].init_url[0] = '\0';
    n->trk[i].have_init = 0;
    n->trk[i].lead = 0;
    n->trk[i].have_dts = 0;
  }
  nip_copy(n->trk[0].url, sizeof(n->trk[0].url), m->master.variant[v].url);
  n->master = (int)(m - n->masters);
  nip_copy(n->pres_url, sizeof(n->pres_url), m->url);
  n->encrypted = 0;             /* (that was of what it had before: nip_media says it anew) */
  /* its audio: the rendition of its group that is the default, else the
   * first (one whose playlist is that of the variant is in its segments) */
  for (i = 0; i < m->master.naudios; i++) {
    const hls_audio_t *a = &m->master.audio[i];
    if (a->url[0] == '\0' || strcmp(a->group, m->master.variant[v].audio) ||
        nip_same(a->url, m->master.variant[v].url))
      continue;
    if (n->trk[1].url[0] == '\0' || a->dflt) {
      nip_copy(n->trk[1].url, sizeof(n->trk[1].url), a->url);
      nip_lang(a->lang, n->trk[1].lang);
    }
  }
  nip_alts(n, &m->master, v);
  nip_names(n);
  flute_ask_again(n->flute);
  nip_log(n, 6, "nip: %s, %s variant %dx%d %.1f Mbit/s of %d%s", n->name[0] ? n->name : "service",
          m->dash ? "DASH" : "HLS", m->master.variant[v].width, m->master.variant[v].height,
          m->master.variant[v].bandwidth / 1e6, m->master.nvariants,
          n->trk[1].url[0] ? ", audio in segments of its own" : "");
}

/* what the service plays: the presentation whose master playlist names a
 * media playlist of its session as a variant - the master may come in
 * another session -, of its variants there the one of the highest rate. The
 * variant taken stays once something of it went out (the rates of a master
 * change with every edition). Until then one of a higher rate that is seen
 * takes its place, and of a presentation that comes as HLS and as DASH the
 * kind asked for takes the place of the other one: which one was seen
 * first is by chance */
static void
nip_choose ( nip_t *n )
{
  nip_master_t *m;
  const hls_variant_t *cur = NULL;
  int other = 0;
  int best = -1;
  int bv = -1;
  int v;
  int i;

  if (n->me == NULL)
    return;
  if (n->trk[0].url[0] != '\0') {
    if (n->started || n->master < 0)
      return;
    m = &n->masters[n->master];
    /* (the kind not asked for: left for its twin, whatever the rates) */
    other = (m->dash != NULL) != n->prefer_dash && nip_twin(n, m, n->me);
    for (v = 0; !other && v < m->master.nvariants; v++)
      if (nip_same(m->master.variant[v].url, n->trk[0].url))
        cur = &m->master.variant[v];
    /* (what it has is not a variant of its master any more, or it was taken
     * anew often enough: rates that go up and down must not keep it from
     * starting) */
    if (!other && (cur == NULL || n->retaken >= NIP_RETAKES))
      return;
  }
  for (i = 0; i < n->nmasters; i++) {
    m = &n->masters[i];
    if ((v = nip_variant(n, m, n->me, NULL, NULL)) < 0)
      continue;
    /* (of one that comes as HLS and as DASH, the kind asked for) */
    if (nip_twin(n, m, n->me) && (m->dash != NULL) != n->prefer_dash)
      continue;
    if (best < 0 || m->master.variant[v].bandwidth > n->masters[best].master.variant[bv].bandwidth) {
      best = i;
      bv = v;
    }
  }
  if (best < 0)
    return;
  if (cur != NULL) {
    if (n->masters[best].master.variant[bv].bandwidth <= cur->bandwidth)
      return;
    n->retaken++;
  }
  nip_take(n, &n->masters[best], bv);
}

/* the presentation began anew: it begins again with the first segment that
 * is here */
static void
nip_anew ( nip_t *n )
{
  int k;

  nip_log(n, 4, "nip: %s: its presentation started anew", n->name[0] ? n->name : "service");
  n->started = 0;
  n->have_last = 0;
  n->alt_now = -1;
  /* (its segments may have the names of those that went out before:
   * those are forgotten, and the next one that goes out is the first
   * that is looked at) */
  n->ndone = 0;
  n->donepos = 0;
  /* (what the numbers of the other variants are is learnt anew) */
  for (k = 0; k < n->nalt; k++)
    n->alt[k].mapped = 0;
  for (k = 0; k < 2; k++) {
    n->trk[k].lead = 0;
    n->trk[k].have_dts = 0;
  }
  nip_cc_gap(n);
}

/* a media playlist of a session (location; md what it lists) - or the
 * segments a representation of DASH has so far, as such a list: with
 * segments it tells what its session carries; a run takes it for the
 * rendition or the variant it is of. anew: its numbers are known to have
 * begun anew */
static void
nip_media ( nip_t *n, nip_session_t *s, const char *location, const hls_media_t *md, int dash, int anew )
{
  nip_seen_t *sn;
  uint64_t before;
  uint64_t last;
  int had;
  int i;

  if (nip_seen(s, location) == NULL && md->nsegments > 0 &&
      (dash ? s->ndash < DASH_REPS : s->nmedia - s->ndash < NIP_SESSION_MEDIA)) {
    sn = &s->media[s->nmedia++];
    s->ndash += dash;
    nip_copy(sn->url, sizeof(sn->url), location);
    sn->fmp4 = md->map[0] != '\0' || nip_ext(md->segment[0].url, ".m4s");
    sn->encrypted = md->encrypted != 0;
  }
  if (n->port == 0)
    return;
  nip_choose(n);
  for (i = 0; i < 2; i++) {
    nip_track_t *t = &n->trk[i];
    if (!nip_same(location, t->url))
      continue;
    before = t->have ? t->media.segment[0].seq : 0;
    t->media = *md;
    t->have = t->media.nsegments > 0;
    /* (its numbers went back behind what the list had: the sender started
     * the presentation anew - it begins again with the first that is here) */
    if (n->started && (anew || (i == 0 && t->have && t->media.segment[t->media.nsegments - 1].seq < before)))
      nip_anew(n);
    /* (encrypted: no key is to be had here - nothing is made of it) */
    if (t->media.encrypted && !n->encrypted) {
      n->encrypted = 1;
      nip_log(n, 4, "nip: %s is encrypted (%s): nothing is made of it", n->name[0] ? n->name : "the service",
              strchr(location, '#') ? "ContentProtection" : "EXT-X-KEY");
    }
    if (t->media.map[0] != '\0' && strcmp(t->media.map, t->init_url)) {
      nip_copy(t->init_url, sizeof(t->init_url), t->media.map);
      t->have_init = 0;
      flute_ask_again(n->flute);
    }
    nip_emit(n);
  }
  for (i = 0; i < n->nalt; i++) {
    nip_alt_t *a = &n->alt[i];
    if (!nip_same(location, a->url))
      continue;
    had = a->have;
    before = had ? a->media.segment[0].seq : 0;
    last = had ? a->media.segment[a->media.nsegments - 1].seq : 0;
    a->media = *md;
    /* (one that is something else than segments of a TS as they are stands in for nothing) */
    a->have = a->media.nsegments > 0 && !a->media.encrypted && a->media.map[0] == '\0';
    /* (its numbers do not go on from those it had - its packager started
     * anew, or they jumped: how it counts is learnt anew) */
    if (!a->have || (had && (a->media.segment[0].seq < before || a->media.segment[0].seq > last + 1)))
      a->mapped = 0;
    nip_emit(n);
  }
}

/* the address a representation of an MPD is known by, as a variant or a
 * rendition: the MPD's, "#" and its id */
static void
nip_rep_url ( const nip_master_t *m, const dash_rep_t *r, char *buf, size_t len )
{
  nip_copy(buf, len, m->url);
  nip_cat(buf, len, "#");
  nip_cat(buf, len, r->id);
}

/* an MPD: its representations as the variants (video; audio when it has no
 * video) and audio renditions of a master playlist */
static void
nip_mpd ( nip_t *n, const flute_file_t *f, const char *txt, size_t len )
{
  nip_rep_t *keep[DASH_REPS];
  hls_master_t *hm;
  nip_master_t *m;
  dash_mpd_t *d;
  const dash_rep_t *r;
  int video = 0;
  int audios = 0;
  int changed;
  int i;
  int k;

  if (nip_session(n, f->group, f->port, 1) == NULL || (m = nip_master(n, f->location, 1)) == NULL)
    return;
  if ((d = malloc(sizeof(*d))) == NULL)
    return;
  dash_mpd(txt, len, f->location, d);
  /* (the segments known of a representation stay with it from edition to
   * edition, by its id) */
  memset(keep, 0, sizeof(keep));
  for (k = 0; m->dash != NULL && k < m->dash->nreps; k++) {
    for (i = 0; i < d->nreps && strcmp(d->rep[i].id, m->dash->rep[k].id); i++)
      ;
    if (i < d->nreps && keep[i] == NULL)
      keep[i] = m->rep[k];
    else
      free(m->rep[k]);
  }
  memcpy(m->rep, keep, sizeof(keep));
  /* (new representations: the tables that were read before the MPD came
   * are read again when they come next - the segment that comes now is
   * one of them) */
  changed = m->dash == NULL || m->dash->nreps != d->nreps;
  for (i = 0; !changed && i < d->nreps; i++)
    changed = strcmp(m->dash->rep[i].id, d->rep[i].id) || strcmp(m->dash->rep[i].media, d->rep[i].media);
  free(m->dash);
  m->dash = d;
  if (changed)
    flute_ask_again(n->flute);
  for (i = 0; i < d->nreps; i++)
    video |= d->rep[i].kind == DASH_VIDEO;
  hm = &m->master;
  memset(hm, 0, sizeof(*hm));
  for (i = 0; i < d->nreps; i++) {
    r = &d->rep[i];
    if (r->kind == (video ? DASH_VIDEO : DASH_AUDIO) && hm->nvariants < HLS_VARIANTS) {
      hls_variant_t *v = &hm->variant[hm->nvariants++];
      nip_rep_url(m, r, v->url, sizeof(v->url));
      v->bandwidth = r->bandwidth;
      v->width = r->width;
      v->height = r->height;
      nip_copy(v->codecs, sizeof(v->codecs), r->codecs);
    } else if (video && r->kind == DASH_AUDIO && hm->naudios < HLS_AUDIOS) {
      hls_audio_t *a = &hm->audio[hm->naudios++];
      nip_rep_url(m, r, a->url, sizeof(a->url));
      nip_copy(a->group, sizeof(a->group), "audio");
      nip_copy(a->lang, sizeof(a->lang), r->lang);
      a->dflt = r->main;
      audios++;
    }
  }
  for (i = 0; audios > 0 && i < hm->nvariants; i++)
    nip_copy(hm->variant[i].audio, sizeof(hm->variant[i].audio), "audio");
  if (n->port != 0)
    nip_choose(n);
}

/* the file a table tells for a segment that is listed already is another
 * one: not the same sent again, and not one whose length was not known */
static int
nip_rep_other ( const struct nip_rep_file *was, const flute_file_t *f )
{
  if (was->toi == f->toi)
    return 0;
  if (was->md5[0] != '\0' && f->md5[0] != '\0')
    return strncmp(was->md5, f->md5, sizeof(was->md5) - 1) != 0;
  return was->length != 0 && f->length != 0 && was->length != f->length;
}

/* The file a table tells for a segment is the one that was told before: the
 * same object, or one with the same checksum. */
static int
nip_rep_same ( const struct nip_rep_file *was, const flute_file_t *f )
{
  return was->toi == f->toi ||
         (was->md5[0] != '\0' && f->md5[0] != '\0' && !strncmp(was->md5, f->md5, sizeof(was->md5) - 1));
}

static void
nip_rep_file ( struct nip_rep_file *rf, const flute_file_t *f )
{
  rf->toi = f->toi;
  rf->length = f->length;
  nip_copy(rf->md5, sizeof(rf->md5), f->md5);
}

/* Remember a segment that is older than the list: one that leaves the list
 * at its front, or one that came too late to get into it. The caller fills
 * in the file that is returned. */
static struct nip_rep_file *
nip_rep_past_add ( nip_rep_t *rp, uint64_t seq )
{
  struct nip_rep_past *pa = &rp->past[rp->pastpos];

  pa->seq = seq;
  rp->pastpos = (rp->pastpos + 1) % NIP_REP_PAST;
  if (rp->npast < NIP_REP_PAST)
    rp->npast++;
  return &pa->file;
}

/* The file of a segment older than the list, or NULL when the segment is
 * not remembered. */
static struct nip_rep_file *
nip_rep_past_find ( nip_rep_t *rp, uint64_t seq )
{
  int i;

  for (i = 0; i < rp->npast; i++)
    if (rp->past[i].seq == seq)
      return &rp->past[i].file;
  return NULL;
}

/* A segment that the list does not have, with a number between two that it
 * has: when its file lies between their files as well (by the TOI), a table
 * listed it late - after a break in reception, or because the table is not
 * sorted by number. That is no sign of a restart. */
static int
nip_rep_late ( const nip_rep_t *rp, const flute_file_t *f, uint64_t seq )
{
  int j;

  for (j = 0; j < rp->media.nsegments && rp->media.segment[j].seq < seq; j++)
    ;
  return j > 0 && j < rp->media.nsegments &&
         rp->file[j - 1].toi < f->toi && f->toi < rp->file[j].toi;
}

/* a segment before the newest one of the list that the list does not have:
 * one that a table lists late - or the sender began its numbers anew. That
 * is known by the next one after it (and the next ...): two files in their
 * order that are younger than the newest one, or four (a sender that began
 * anew altogether counts its files anew too, as one that lists its old
 * files again does). While the service plays: what the tables list at the
 * start comes in any order */
static int
nip_rep_back ( const nip_t *n, nip_rep_t *rp, const flute_file_t *f, uint64_t seq, uint64_t step )
{
  const int last = rp->media.nsegments - 1;

  if (!n->started) {
    rp->nback = 0;
    return 0;
  }
  rp->nback = rp->nback > 0 && seq > rp->back && seq - rp->back <= step ? rp->nback + 1 : 1;
  rp->back = seq;
  return rp->nback >= (f->toi > rp->file[last].toi ? 2 : 4);
}

/* the numbers of the presentation began anew, and are at seq now: what its
 * representations (all of them: one packager makes them) have from there
 * on is of the time before */
static void
nip_rep_trim ( nip_master_t *m, uint64_t seq )
{
  nip_rep_t *rp;
  int k;

  for (k = 0; k < m->dash->nreps; k++) {
    if ((rp = m->rep[k]) == NULL)
      continue;
    while (rp->media.nsegments > 0 && rp->media.segment[rp->media.nsegments - 1].seq > seq)
      rp->media.nsegments--;
    rp->nback = 0;
    rp->npast = rp->pastpos = 0;
  }
}

/* a file a table tells: is it a segment of a representation of an MPD, it
 * is put into the list of that one's segments (by its number or its time,
 * the latest HLS_SEGMENTS of them), and the list is taken as a media
 * playlist would be */
static void
nip_dash_segment ( nip_t *n, const flute_file_t *f )
{
  nip_master_t *m;
  nip_session_t *s;
  nip_rep_t *rp;
  hls_media_t *md;
  const dash_rep_t *r;
  struct nip_rep_file *past = NULL;
  char url[HLS_URL];
  uint64_t num;
  uint64_t step;
  int anew = 0;
  int i;
  int k;
  int j;

  for (i = 0; i < n->nmasters; i++) {
    m = &n->masters[i];
    for (k = 0; m->dash != NULL && k < m->dash->nreps; k++) {
      r = &m->dash->rep[k];
      if ((r->kind != DASH_VIDEO && r->kind != DASH_AUDIO) || !dash_match(r, f->location, &num))
        continue;
      if ((rp = m->rep[k]) == NULL && (rp = m->rep[k] = calloc(1, sizeof(*rp))) == NULL)
        return;
      md = &rp->media;
      /* (from one segment to the next: 1, or its duration - with room, they
       * need not all be as long) */
      step = 1;
      if (r->by_time) {
        num = dash_us(r, num);
        step = dash_ms(r) ? dash_ms(r) * (uint64_t)1500 : 10000000;
      }
      if (md->by_time != r->by_time) {          /* (the MPD names them another way now) */
        md->nsegments = 0;
        md->by_time = r->by_time;
        rp->npast = rp->pastpos = 0;
      }
      for (j = 0; j < md->nsegments && md->segment[j].seq != num; j++)
        ;
      if (j < md->nsegments) {
        if (!nip_rep_other(&rp->file[j], f)) {
          nip_rep_file(&rp->file[j], f);
          return;                               /* (told before: a table lists it again) */
        }
        anew = 1;
        md->nsegments = j;                      /* (it comes in there again) */
      } else if (md->nsegments > 0 && num < md->segment[md->nsegments - 1].seq) {
        past = nip_rep_past_find(rp, num);
        if (past != NULL && nip_rep_same(past, f)) {
          nip_rep_file(past, f);
          return;                               /* (older than the list, and a table lists it again) */
        }
        if (past != NULL && nip_rep_other(past, f)) {
          anew = 1;
        } else if (!nip_rep_late(rp, f, num)) {
          /* (far behind what it has, or the numbers go on from there) */
          anew = num + 2 * HLS_SEGMENTS * step < md->segment[0].seq || nip_rep_back(n, rp, f, num, step);
        }
      } else {
        rp->nback = 0;
      }
      if (anew) {
        nip_rep_trim(m, num + step / 2);
        past = NULL;
      }
      if (md->nsegments == HLS_SEGMENTS) {
        if (num < md->segment[0].seq) {
          nip_rep_file(past != NULL ? past : nip_rep_past_add(rp, num), f);
          return;
        }
        *nip_rep_past_add(rp, md->segment[0].seq) = rp->file[0];
        memmove(&md->segment[0], &md->segment[1], (HLS_SEGMENTS - 1) * sizeof(md->segment[0]));
        memmove(&rp->file[0], &rp->file[1], (HLS_SEGMENTS - 1) * sizeof(rp->file[0]));
        md->nsegments--;
      }
      for (j = md->nsegments; j > 0 && md->segment[j - 1].seq > num; j--) {
        md->segment[j] = md->segment[j - 1];
        rp->file[j] = rp->file[j - 1];
      }
      nip_copy(md->segment[j].url, sizeof(md->segment[j].url), f->location);
      md->segment[j].seq = num;
      md->segment[j].ms = dash_ms(r);
      nip_rep_file(&rp->file[j], f);
      md->nsegments++;
      nip_copy(md->map, sizeof(md->map), r->init);
      md->encrypted = m->dash->encrypted;
      if ((s = nip_session(n, f->group, f->port, 1)) == NULL)
        return;
      nip_rep_url(m, r, url, sizeof(url));
      nip_media(n, s, url, md, 1, anew);
      return;
    }
  }
}

static void
nip_playlist ( nip_t *n, const flute_file_t *f, const char *txt, size_t len )
{
  nip_session_t *s = nip_session(n, f->group, f->port, 1);
  nip_master_t *m;
  hls_media_t *md;
  const int kind = hls_kind(txt, len);

  if (dash_is_mpd(txt, len)) {
    nip_mpd(n, f, txt, len);
    return;
  }
  if (s == NULL || kind == 0)
    return;
  if (kind == 1) {
    /* a master: of a presentation, whose media playlists may come elsewhere */
    if ((m = nip_master(n, f->location, 1)) == NULL)
      return;
    hls_master(txt, len, f->location, &m->master);
    if (n->port != 0)
      nip_choose(n);
    return;
  }
  if ((md = malloc(sizeof(*md))) == NULL)
    return;
  hls_media(txt, len, f->location, md);
  nip_media(n, s, f->location, md, 0, 0);
  free(md);
}

/* makes a stream of the service what an initialisation segment says of it
 * (t, whose parameter sets belong to the stream from then on; codec 0: none
 * that is known) */
static void
nip_track_is ( nip_track_t *to, const mp4_track_t *t )
{
  mp4_track_clear(&to->mp4);
  to->mp4 = *t;
  to->have_init = t->codec != 0;
  /* (receivers go by this ID, not by the type in the PMT) */
  to->pes.stream_id = t->codec == MP4_AAC ? 0xc0 : 0xe0;
}

/* an initialisation segment: that of the variant (k 0) or of its audio
 * rendition (k 1). That of a variant may have two tracks, the picture and the
 * sound; the sound counts if the variant has no rendition of its own for it.
 * If it has no picture that is known, the service is the sound alone */
static void
nip_init_read ( nip_t *n, int k, const char *location, const uint8_t *d, size_t len )
{
  mp4_track_t t[2];
  const int has = mp4_init(d, len, t);
  const int own = n->trk[1].url[0] != '\0';

  if (k == 1) {
    nip_track_is(&n->trk[1], &t[1]);
    mp4_track_clear(&t[0]);
  } else if (has & MP4_VIDEO) {
    nip_track_is(&n->trk[0], &t[0]);
    if (own)
      mp4_track_clear(&t[1]);
    else
      nip_track_is(&n->trk[1], &t[1]);
  } else {
    nip_track_is(&n->trk[0], &t[1]);
    if (!own)
      nip_track_is(&n->trk[1], &t[0]);
  }
  if (!n->trk[k].have_init)
    nip_log(n, 4, "nip: nothing known in the initialisation segment %s", location);
  else if (k == 0 && (has & MP4_VIDEO_UNKNOWN))
    nip_log(n, 4, "nip: %s: its picture is of a kind that is not known: the sound goes out alone",
            n->name[0] ? n->name : "service");
}

static void
nip_file ( void *opaque, const flute_file_t *f, const uint8_t *data, size_t len )
{
  nip_t *n = opaque;
  nip_pending_t *p;
  size_t held = 0;
  int j;

  switch (NIP_KIND(f->tag)) {
  case NIP_F_PLAYLIST:
    nip_playlist(n, f, (const char *)data, len);
    break;
  case NIP_F_LIST:
    nip_service_list(n, f->location, (const char *)data, len);
    if (n->port != 0)
      nip_names(n);
    break;
  case NIP_F_SEGMENT:
    /* (no more than so many wait, and so many bytes: the one that came
     * first goes) */
    for (j = 0; j < n->npending; j++)
      held += n->pending[j].len;
    while (n->npending > 0 && (n->npending == NIP_PENDING || held + len > NIP_PENDING_BYTES)) {
      held -= n->pending[0].len;
      n->st.lost++;
      nip_pending_drop(n, 0);
    }
    p = &n->pending[n->npending];
    if ((p->data = malloc(len ? len : 1)) == NULL)
      break;
    memcpy(p->data, data, len);
    p->len = len;
    p->since = NIP_NOW(n);
    nip_copy(p->url, sizeof(p->url), f->location);
    n->npending++;
    nip_emit(n);
    break;
  case NIP_F_INIT:
  case NIP_F_INIT2:
    nip_init_read(n, NIP_KIND(f->tag) == NIP_F_INIT2, f->location, data, len);
    nip_emit(n);
    break;
  case NIP_F_SIF:
    nip_sif(n, (const char *)data, len);
    if (n->port != 0)
      nip_names(n);
    break;
  case NIP_F_USD:
    nip_descriptions(n, f->location, (const char *)data, len);
    if (n->port != 0)
      nip_names(n);
    break;
  case NIP_F_NIF:
    nip_nif(n, (const char *)data, len);
    break;
  case NIP_F_GUIDES:
    nip_guide_list(n, (const char *)data, len);
    break;
  case NIP_F_LOGO:
    /* (kept: the host is told when the service is known, and once more
     * later - it may not have had the service the first time) */
    if (n->logo == NULL && len > 8 && (n->logo = malloc(len)) != NULL) {
      memcpy(n->logo, data, len);
      n->logo_len = len;
      n->logo_told = 0;
    }
    break;
  default:
    break;
  }
  nip_tell_ready(n);
}

/* a piece of a document of the guide */
static int
nip_piece ( void *opaque, const flute_file_t *f, uint64_t offset, const uint8_t *data, size_t len )
{
  nip_t *n = opaque;
  int i;

  for (i = 0; i < n->ndocs; i++)
    if (nip_same(n->doc[i].file, f->location) && (n->doc[i].length == f->length || n->doc[i].length == 0) &&
        !strcmp(n->doc[i].md5, f->md5))
      break;
  if (i == n->ndocs || f->length > NIP_STORE_FILE)
    return 1;                   /* no document of the guide any more */
  n->doc[i].length = f->length;
  if (nip_store_piece(n->doc[i].file, n->doc[i].md5, f->length, f->symbol, offset, data, len) != 1) {
    /* (how far it is, for the log: a round of its carousel takes long) */
    if ((++n->doc[i].pieces & 0x3f) == 0) {
      const int tenth = nip_store_have(n->doc[i].file, n->doc[i].md5, f->length) / 100;
      if (tenth > n->doc[i].told) {
        n->doc[i].told = tenth;
        nip_log(n, 7, "nip: %d %% of the guide %s", tenth * 10, nip_tail(n->doc[i].file));
      }
    }
    return 0;
  }
  nip_guide_try(n, &n->doc[i]);
  return 1;
}

void
nip_datagram ( nip_t *n, const uint8_t *d, size_t len )
{
  uint32_t group;
  uint16_t port;
  size_t ulen;
  const uint8_t *u = decap_udp_multicast(d, len, &group, &port, &ulen);

  if (u == NULL)
    return;
  n->datagrams++;
  if (flute_packet(n->flute, group, port, u, ulen))
    n->st.datagrams++;
  {
    flute_stats_t fs;
    flute_get_stats(n->flute, &fs);
    if (fs.renumbered != n->renumbered) {
      nip_log(n, 7, "nip: %u file table(s) came under a number another one had: a sender started anew",
              (unsigned)(fs.renumbered - n->renumbered));
      n->renumbered = fs.renumbered;
    }
  }
  if ((n->datagrams & 0x3ff) == 0)
    nip_tell_ready(n);
}

void
nip_flush ( nip_t *n )
{
  nip_tell_ready(n);
}

nip_t *
nip_create ( const nip_ops_t *ops, void *opaque, uint32_t group, uint16_t port )
{
  static const flute_ops_t fops = { .want = nip_want, .file = nip_file, .piece = nip_piece };
  nip_t *n = calloc(1, sizeof(*n));

  if (n == NULL)
    return NULL;
  n->ops = *ops;
  n->opaque = opaque;
  n->group = group;
  n->port = port;
  n->master = -1;
  n->alt_now = -1;
  n->trk[0].pes.pid = NIP_PID_VIDEO;
  n->trk[0].pes.stream_id = 0xe0;
  n->trk[1].pes.pid = NIP_PID_AUDIO;
  n->trk[1].pes.stream_id = 0xc0;
  if ((n->flute = flute_create(&fops, n, NIP_BYTES)) == NULL) {
    free(n);
    return NULL;
  }
  if (port != 0)
    n->me = nip_session(n, group, port, 1);
  return n;
}

void
nip_destroy ( nip_t *n )
{
  int i;
  int j;

  if (n == NULL)
    return;
  flute_destroy(n->flute);
  for (i = 0; i < n->npending; i++)
    free(n->pending[i].data);
  mp4_track_clear(&n->trk[0].mp4);
  mp4_track_clear(&n->trk[1].mp4);
  nip_guide_clear(&n->guide);
  nip_eit_clear(&n->eit);
  free(n->logo);
  free(n->notes);
  free(n->descs);
  free(n->alt);
  for (i = 0; i < n->nmasters; i++) {
    free(n->masters[i].dash);
    for (j = 0; j < DASH_REPS; j++)
      free(n->masters[i].rep[j]);
  }
  free(n->masters);
  free(n->au);
  free(n->aubuf);
  free(n->services);
  free(n);
}

void
nip_set_dash ( nip_t *n, int dash )
{
  n->prefer_dash = dash != 0;
}

void
nip_set_name ( nip_t *n, const char *name )
{
  nip_copy(n->given, sizeof(n->given), name);
}

void
nip_get_stats ( const nip_t *n, nip_stats_t *st )
{
  flute_stats_t fs;

  flute_get_stats(n->flute, &fs);
  *st = n->st;
  st->lost += fs.incomplete;
  st->errors = fs.broken;
}
