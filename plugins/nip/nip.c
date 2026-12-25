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
#define NIP_PENDING      96               /* segments held until their turn ... */
#define NIP_PENDING_BYTES (256u << 20)    /* ... and their bytes at most */
#define NIP_BYTES        (96u << 20)      /* the files collected at once */
#define NIP_PLAYLIST     (1u << 20)       /* a playlist at most */
#define NIP_LIST         (4u << 20)       /* a service list at most */
#define NIP_SEGMENT      (48u << 20)      /* a segment at most */
#define NIP_AUS          (1 << 16)        /* access units of a segment at most */
#define NIP_GUIDES       64               /* addresses of a content guide, each of a document or a directory */
#define NIP_GUIDE_FILES  256              /* the documents of it that are kept ... */
#define NIP_GUIDE_BYTES  (32u << 20)      /* ... and what they say of the service, at most */
#define NIP_GUIDE_ONCE   (4u << 20)       /* the bytes of documents read before a segment of the service: the
                                           * rest waits for the next segment */
#define NIP_NOTES        64               /* manifests the service information says something of */
#define NIP_DONE         64               /* segments remembered as done */
#define NIP_RETAKES      HLS_VARIANTS     /* times a variant of a higher rate takes the place of the one
                                           * taken, before the service starts: once for each of them */
#define NIP_CARRIERS     64               /* carriers of the network information told */
#define NIP_STALE        88               /* thousands of datagrams (1024) after which a segment that did not
                                           * come whole, or that no list has, is given up: half a minute
                                           * of a stream of 24 Mbit/s */
#define NIP_NEWS         3                /* when a playlist has gone on this often while nothing went out,
                                           * the service no longer waits for another one */
#define NIP_ELSEWHERE    (60 * 90000)     /* times this far apart (90 kHz) belong to two presentations */
#define NIP_UNREADABLE   16               /* renditions remembered because something in their initialisation
                                           * segment was not known */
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
enum { NIP_F_PLAYLIST = 1, NIP_F_LIST, NIP_F_SEGMENT, NIP_F_INIT, NIP_F_LOGO, NIP_F_GUIDES,
       NIP_F_GUIDE, NIP_F_SIF, NIP_F_NIF, NIP_F_USD };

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

/* a document of the content guide, and what it says of the service. When
 * another edition of it is sent, that one is collected, and the events of
 * the old one stay until the new one has been read */
typedef struct nip_guide_doc {
  char        file[HLS_URL];
  char        md5[48];          /* as its file table has it; with the length: which edition it is */
  uint64_t    length;           /* 0: the table does not say it, and no piece of it came yet */
  uint32_t    toi;
  int         packed;
  int         whole;            /* all of it is here */
  int         broken;           /* the log already says that it came whole and cannot be unpacked */
  int         former;           /* the stream no longer names it: its events stay until another one was read */
  int         told;             /* how much of it was said to be here, in tenths */
  uint32_t    pieces;           /* that came, to say it now and then */
  uint64_t    listed;           /* when a table listed it, or a piece of it came (NIP_NOW) */
  uint64_t    edition;          /* the datagram with which this edition was first listed: the newer
                                 * the document, the higher it is */
  uint64_t    read;             /* the edition its events are of, 0 none */
  nip_guide_t guide;            /* its events */
} nip_guide_doc_t;

/* a media playlist with segments that came in a session */
typedef struct nip_seen {
  char    url[HLS_URL];
  uint8_t dash;                 /* it is of a representation of DASH */
  uint8_t fmp4;                 /* its segments are MP4 fragments ... */
  uint8_t packed;               /* ... or sound without a container */
  uint8_t encrypted;            /* its newest segment is encrypted */
  int     went;                 /* how often it went on since a playlist of the service last did */
  int64_t last;                 /* the number of its newest segment */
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

/* Which file of the stream something came as. Every edition of a table
 * lists its files again, and a name may later belong to another file: a
 * sender that starts anew uses its names again, and some use a few names in
 * turn. */
typedef struct nip_id {
  uint32_t group;
  uint16_t port;
  uint32_t tsi;
  uint32_t toi;
  uint64_t length;              /* 0: the table did not say it */
  char     md5[32];             /* "": likewise */
} nip_id_t;

#define NIP_REP_PAST (2 * HLS_SEGMENTS)

/* the segments of a representation of DASH that the file tables told, with
 * the file each one is */
typedef struct nip_rep {
  hls_media_t media;
  nip_id_t    file[HLS_SEGMENTS];
  /* The segments older than the list that a table listed most recently. A
   * sender may list more segments than the list holds, and lists them again
   * with every table. */
  struct nip_rep_past {
    int64_t  seq;
    nip_id_t file;
  }           past[NIP_REP_PAST];
  int         npast;
  int         pastpos;          /* where the next one is written */
  int64_t     back;             /* the segment last told that is before the newest one ... */
  int         nback;            /* ... and how many such came one after the other */
  int         anew;             /* the numbers of the presentation began anew since its last segment */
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
  uint64_t     since;           /* when its last edition came (NIP_NOW) */
  dash_mpd_t  *dash;            /* of DASH: what the MPD says, NULL a master playlist */
  nip_rep_t   *rep[DASH_REPS];  /* ... the segments of each representation, NULL none yet */
} nip_master_t;

/* a segment that came whole and waits for its turn */
typedef struct nip_pending {
  char     url[HLS_URL];
  uint8_t *data;
  size_t   len;
  uint64_t since;               /* when it came (NIP_NOW) */
  nip_id_t id;
  uint32_t sum;                 /* of its bytes */
  int      again;               /* another file of this name went out before */
} nip_pending_t;

/* A media playlist of the service: that of the variant taken, of its sound, or
 * of another variant. Playlists need not count alike (RFC 8216: the number of
 * a segment says nothing about its content). How far the numbers of a playlist
 * are ahead of those the service counts by is learnt from a segment that
 * starts at the same time as one of the service. Until then its numbers say
 * nothing. */
typedef struct nip_list {
  char        url[HLS_URL];     /* "": the service has none in this place */
  hls_media_t media;            /* its last edition that had segments (no segments: none came yet) */
  int64_t     back;             /* the last number of an edition that ended before that one, -1 none */
  int         mapped;           /* how it counts is known ... */
  int64_t     shift;            /* ... its numbers less this are those of the service */
  int         news;             /* times it went on since a segment of the service went out */
  int         encrypted;        /* its newest segment is encrypted, and the log says so */
} nip_list_t;

/* a stream of the service, the picture (or all of a transport stream) or the
 * sound: its media playlist, and for MP4 fragments what its initialisation
 * segment says */
typedef struct nip_track {
  nip_list_t  list;
  char        init_url[HLS_URL];
  mp4_track_t mp4;
  int         have_init;
  nip_id_t    init_id;          /* the file that was read for it ... */
  uint32_t    init_sum;         /* ... and a sum of its bytes, 0: none was read */
  int         init_next;        /* the presentation began anew, or a table listed another file under
                                 * that name: what was read may be out of date */
  int         gap;              /* its next packet does not follow the last one */
  ts_pes_t    pes;
  char        lang[4];
  uint64_t    lead;             /* how much earlier than its fragments say it is decoded (90 kHz) */
  uint64_t    dts;              /* the last decoding time that went out, ... */
  int         have_dts;         /* ... when one did */
} nip_track_t;

/* another variant of the presentation: a segment of it goes out when the
 * one of the variant taken does not come */
typedef struct nip_alt {
  nip_list_t list;
  int        width;
  int        height;
} nip_alt_t;

/* a segment that went out */
typedef struct nip_done {
  uint32_t url;                 /* its address (a sum of it) */
  nip_id_t id;
  uint32_t sum;                 /* of its bytes */
} nip_done_t;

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
  char           group_id[64];  /* the group of audio renditions of the variant taken, "" none */
  int            fmp4;          /* its segments are MP4 fragments, not those of a transport stream */
  nip_track_t    trk[2];        /* the variant (the picture, or all of a TS), its audio rendition */
  int64_t        next_seq;      /* the number of the segment that goes out next */
  int            started;
  int            retaken;       /* times another variant took the place of the one taken */
  int            apart;         /* the log says that its audio is in transport stream segments of its own */
  struct {
    uint32_t url;               /* its media playlist (a sum of the address) */
    int      rank;              /* how much of it can be used (nip_rank) */
  }              unreadable[NIP_UNREADABLE];
  int            nunreadable;
  nip_pending_t  pending[NIP_PENDING];
  int            npending;
  int            gap;           /* what goes out next does not follow what went out last */
  /* the last segment that went out: when it started (90 kHz) and how long
   * it is, for the one after it */
  int            have_last;
  uint64_t       last_pts;
  uint32_t       last_ms;
  /* segments of a TS: the other variants (by falling rate), which playlist
   * (nip_list) the last segment was of, and the continuity counters of what
   * went out - each variant counts for itself */
  nip_alt_t     *alt;
  int            nalt;
  int            from;
  int            odd;           /* the log says that a segment is no transport stream */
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
  /* the segments that went out: one of them is not taken again when a
   * table lists it once more */
  nip_done_t     done[NIP_DONE];
  int            ndone;
  int            donepos;
  uint8_t        sdt_cc;
  uint8_t        sdt_version;
  uint32_t       sdt_said;      /* of what the last SDT said: its version changes with that */
  /* its guide */
  char           guide_url[NIP_GUIDES][HLS_URL];
  int            nguide_urls;
  nip_guide_doc_t *doc;         /* grows as documents are found, up to NIP_GUIDE_FILES */
  int            ndocs;
  int            docs_max;
  size_t         guide_bytes;   /* what they say of the service, together */
  int            guide_told;    /* the log says that not all of the guide is kept */
  char           guide_ref[160];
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

static void
nip_master_clear ( nip_master_t *m )
{
  int i;

  free(m->dash);
  for (i = 0; i < DASH_REPS; i++)
    free(m->rep[i]);
  memset(m, 0, sizeof(*m));
}

/* The presentation of a manifest. When there is no room for another one,
 * the one whose manifest has not come for the longest time makes room: a
 * sender may go on giving its manifests new names. */
static nip_master_t *
nip_master ( nip_t *n, const char *url, int create )
{
  nip_master_t *m = NULL;
  int i;

  for (i = 0; i < n->nmasters; i++)
    if (nip_same(n->masters[i].url, url))
      return &n->masters[i];
  if (!create)
    return NULL;
  if (n->masters == NULL && (n->masters = calloc(NIP_MASTERS, sizeof(*n->masters))) == NULL)
    return NULL;
  if (n->nmasters < NIP_MASTERS) {
    m = &n->masters[n->nmasters++];
  } else {
    for (i = 0; i < n->nmasters; i++)
      if (i != n->master && n->masters[i].since + NIP_STALE <= NIP_NOW(n) &&
          (m == NULL || n->masters[i].since < m->since))
        m = &n->masters[i];
    if (m == NULL)
      return NULL;
  }
  nip_master_clear(m);
  nip_copy(m->url, sizeof(m->url), url);
  m->since = NIP_NOW(n);
  return m;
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

static uint32_t
nip_sum ( const uint8_t *d, size_t len )
{
  const uint32_t sum = decap_crc32_mpeg(0xffffffffu, d, len);

  return sum != 0 ? sum : 1;
}

static uint32_t
nip_url_sum ( const char *url )
{
  const char *t = nip_tail(url);

  return decap_crc32_mpeg(0xffffffffu, (const uint8_t *)t, strlen(t));
}

/* one of the codecs a manifest names (RFC 6381), l characters: 1 video
 * that is known here, 2 audio that is, 0 subtitles, -1 anything else */
static int
nip_codec ( const char *c, size_t l )
{
  static const char *const video[] = { "avc1", "avc3", "hvc1", "hev1" };
  static const char *const text[] = { "stpp", "wvtt" };
  size_t i;
  long aot;

  if (l < 4)
    return -1;
  for (i = 0; i < sizeof(video) / sizeof(video[0]); i++)
    if (!strncmp(c, video[i], 4) && (l == 4 || c[4] == '.'))
      return 1;
  for (i = 0; i < sizeof(text) / sizeof(text[0]); i++)
    if (!strncmp(c, text[i], 4) && (l == 4 || c[4] == '.'))
      return 0;
  if (l > 8 && !strncmp(c, "mp4a.40.", 8)) {
    aot = strtol(c + 8, NULL, 10);
    return (aot >= 1 && aot <= 5) || aot == 29 ? 2 : -1;
  }
  return -1;
}

/* How much of a rendition can go into a transport stream, by the codecs its
 * manifest names: 3 all of it, or the manifest does not say; 2 the picture,
 * but not its sound; 1 the sound, but not the picture; 0 nothing. */
static int
nip_rank ( const char *codecs )
{
  int known = 0;
  int unknown = 0;
  size_t l;
  int c;

  for (;; codecs += l) {
    codecs += strspn(codecs, " ,");
    if ((l = strcspn(codecs, " ,")) == 0)
      break;
    if ((c = nip_codec(codecs, l)) < 0)
      unknown = 1;
    else
      known |= c;
  }
  return !unknown ? 3 : (known & 1) ? 2 : (known & 2) ? 1 : 0;
}

/* ... and by what its initialisation segment said, when that was read */
static int
nip_found_rank ( const nip_t *n, const char *url )
{
  const uint32_t sum = nip_url_sum(url);
  int i;

  for (i = 0; i < n->nunreadable; i++)
    if (n->unreadable[i].url == sum)
      return n->unreadable[i].rank;
  return 3;
}

/* remembers this for the rendition of a playlist; 1: it was not known yet */
static int
nip_unreadable ( nip_t *n, const char *url, int rank )
{
  const uint32_t sum = nip_url_sum(url);
  int i;

  for (i = 0; i < n->nunreadable && n->unreadable[i].url != sum; i++)
    ;
  if (i < n->nunreadable && n->unreadable[i].rank == rank)
    return 0;
  if (i == NIP_UNREADABLE) {
    memmove(&n->unreadable[0], &n->unreadable[1], sizeof(n->unreadable[0]) * (NIP_UNREADABLE - 1));
    n->nunreadable--;
    i--;
  }
  if (i == n->nunreadable)
    n->nunreadable++;
  n->unreadable[i].url = sum;
  n->unreadable[i].rank = rank;
  return 1;
}

/* The rank of a variant whose playlist came. Segments of a transport stream
 * go out whatever is in them, MP4 fragments as far as their codecs are known,
 * and sound without a container not at all. */
static int
nip_variant_rank ( const nip_t *n, const hls_variant_t *v, const nip_seen_t *seen )
{
  const int found = nip_found_rank(n, v->url);
  const int said = seen->fmp4 ? nip_rank(v->codecs) : seen->packed ? 0 : 3;

  return said < found ? said : found;
}

/* the variant of a master that is taken: of those whose media playlist came,
 * in one session (only) or in any (only NULL; *where says which), the one the
 * stage can make the most of, and of several such the one with the highest
 * rate. went: how often its playlist must have gone on since one of the
 * service did. -1: there is none */
static int
nip_variant ( const nip_t *n, const nip_master_t *m, const nip_session_t *only, int went,
              const nip_session_t **where, const nip_seen_t **seen )
{
  const hls_variant_t *var = m->master.variant;
  const nip_seen_t *sn;
  int best = -1;
  int most = -1;
  int rank;
  int v;
  int i;

  for (v = 0; v < m->master.nvariants; v++)
    for (i = 0; i < n->nsessions; i++) {
      if (only != NULL && &n->sessions[i] != only)
        continue;
      if ((sn = nip_seen(&n->sessions[i], var[v].url)) == NULL || sn->went < went)
        continue;
      rank = nip_variant_rank(n, &var[v], sn);
      if (rank < most || (rank == most && var[v].bandwidth <= var[best].bandwidth))
        continue;
      best = v;
      most = rank;
      if (where != NULL)
        *where = &n->sessions[i];
      if (seen != NULL)
        *seen = sn;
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
        nip_variant(n, &n->masters[i], s, 0, NULL, NULL) >= 0)
      return 1;
  return 0;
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
  const int nothing = nip_variant_rank(n, var, seen) == 0;
  char label[128];
  char info[160];
  char res[32] = "";
  uint32_t sum;

  nip_label(n, m->url, label, sizeof(label));
  if (var->height > 0)
    snprintf(res, sizeof(res), " %dx%d", var->width, var->height);
  snprintf(info, sizeof(info), "%s%s, %.1f Mbit/s, %s%s%s%s", m->dash ? "DASH" : "HLS", res,
           var->bandwidth / 1e6, seen->fmp4 ? "MP4 fragments" : seen->packed ? "packed audio" : "TS segments",
           m->master.nvariants > 1 ? ", more variants" : "",
           seen->encrypted ? ", encrypted" : nothing ? ", not supported" : "",
           both ? (m->dash ? ", also as HLS" : ", also as DASH") : "");
  sum = decap_crc32_mpeg(0xffffffffu, (const uint8_t *)label, strlen(label)) ^
        (uint32_t)(seen->fmp4 | (seen->encrypted << 1) | ((m->master.nvariants > 1) << 2) |
                   ((m->dash != NULL) << 3) | (both << 4) | (seen->packed << 5) | (nothing << 6)) ^
        ((uint32_t)var->height << 8);
  if (sum == 0)
    sum = 1;
  if (sum == m->told)
    return;
  m->told = sum;
  n->ops.found(n->opaque, s->group, s->port, label, info, !seen->encrypted && !nothing);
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
    v = nip_variant(n, m, m->at ? &n->sessions[m->at - 1] : NULL, 0, &where, &seen);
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

/* whether an address is that of a document of the guide */
static int
nip_guide_names ( const nip_t *n, const char *location )
{
  int i;

  for (i = 0; i < n->nguide_urls; i++)
    if (nip_same(n->guide_url[i], location) || nip_under(n->guide_url[i], location))
      return 1;
  return 0;
}

static void
nip_guide_more ( nip_t *n, const char *what )
{
  if (!n->guide_told)
    nip_log(n, 4, "nip: the content guide has more %s than are kept: a part of it is left out", what);
  n->guide_told = 1;
}

/* what a document says of the service is forgotten */
static void
nip_guide_forget ( nip_t *n, nip_guide_doc_t *doc )
{
  if (doc->guide.nev > 0)
    n->eit_stale = 1;
  n->guide_bytes -= doc->guide.bytes;
  nip_guide_clear(&doc->guide);
  doc->read = 0;
}

/* a place for one more document, NULL: there is none. When there are too
 * many, one that has not been listed for a while makes room; those that say
 * nothing of the service go first */
static nip_guide_doc_t *
nip_guide_place ( nip_t *n )
{
  nip_guide_doc_t *doc = NULL;
  nip_guide_doc_t *d;
  int max;
  int i;

  if (n->ndocs == n->docs_max && n->docs_max < NIP_GUIDE_FILES) {
    max = n->docs_max ? n->docs_max * 2 : 4;
    if ((d = realloc(n->doc, sizeof(*d) * (size_t)max)) == NULL)
      return NULL;
    n->doc = d;
    n->docs_max = max;
  }
  if (n->ndocs < n->docs_max) {
    doc = &n->doc[n->ndocs++];
  } else {
    for (i = 0; i < n->ndocs; i++) {
      d = &n->doc[i];
      if (d->listed + NIP_STALE > NIP_NOW(n))
        continue;
      if (doc == NULL || (doc->guide.nev > 0 && d->guide.nev == 0) ||
          ((doc->guide.nev > 0) == (d->guide.nev > 0) && d->listed < doc->listed))
        doc = d;
    }
    if (doc == NULL) {
      nip_guide_more(n, "documents");
      return NULL;
    }
    nip_guide_forget(n, doc);
  }
  memset(doc, 0, sizeof(*doc));
  return doc;
}

/* a file of a table that is a document of the guide; NULL: it is none, or
 * there is no place for it */
static nip_guide_doc_t *
nip_guide_listed ( nip_t *n, const flute_file_t *f )
{
  nip_guide_doc_t *doc = NULL;
  int other;
  int i;

  if (strlen(f->location) >= sizeof(doc->file) || !nip_guide_names(n, f->location))
    return NULL;
  if (f->length > NIP_STORE_FILE) {
    nip_guide_more(n, "bytes");
    return NULL;
  }
  for (i = 0; i < n->ndocs && doc == NULL; i++)
    if (nip_same(n->doc[i].file, f->location))
      doc = &n->doc[i];
  if (doc == NULL && (doc = nip_guide_place(n)) == NULL)
    return NULL;
  /* whether it is another edition: by the sum and the length the table gives.
   * If it gives neither, another TOI means another edition */
  other = doc->edition == 0 || strncmp(doc->md5, f->md5, sizeof(doc->md5) - 1) ||
          (f->length != 0 ? doc->length != f->length : f->md5[0] == '\0' && doc->toi != f->toi);
  if (other) {
    nip_copy(doc->file, sizeof(doc->file), f->location);
    nip_copy(doc->md5, sizeof(doc->md5), f->md5);
    doc->length = f->length;
    doc->packed = f->packed;
    doc->whole = 0;
    doc->broken = 0;
    doc->told = 0;
    doc->edition = n->datagrams;
  }
  doc->toi = f->toi;
  doc->former = 0;
  doc->listed = NIP_NOW(n);
  return doc;
}

typedef struct nip_guide_got {
  nip_t           *n;
  nip_guide_doc_t *doc;
  int              broken;      /* it cannot be unpacked */
} nip_guide_got_t;

static void
nip_guide_doc ( void *opaque, const uint8_t *d, size_t len )
{
  nip_guide_got_t *r = opaque;
  nip_t *n = r->n;
  nip_guide_doc_t *doc = r->doc;
  uint8_t *un = NULL;
  size_t unlen = 0;
  int events;

  if (doc->packed) {
    if (!flute_unpack(d, len, &un, &unlen)) {
      r->broken = 1;
      return;
    }
    d = un;
    len = unlen;
  }
  nip_guide_forget(n, doc);
  events = nip_guide_read(&doc->guide, (const char *)d, len, n->guide_ref);
  free(un);
  if (doc->guide.bytes > NIP_GUIDE_BYTES - n->guide_bytes) {
    nip_guide_more(n, "events");
    nip_guide_clear(&doc->guide);
  }
  n->guide_bytes += doc->guide.bytes;
  doc->read = doc->edition;
  if (events > 0)
    n->eit_stale = 1;
  nip_log(n, events > 0 ? 6 : 7, "nip: %s: %d events of the guide %s", n->name[0] ? n->name : "service",
          events < 0 ? 0 : events, nip_tail(doc->file));
}

/* reads the documents that are whole for the service, whether this receiver
 * or another one of the process put them together. One that cannot be
 * unpacked although all of it came has parts of two editions, or was damaged
 * on its way: it is collected anew */
static void
nip_guide_due ( nip_t *n )
{
  nip_guide_got_t r = { n, NULL, 0 };
  nip_guide_doc_t *doc;
  uint64_t bytes = 0;
  int again = 0;
  int got = 0;
  int i;
  int j;

  /* (nothing is read for a service the guide does not name) */
  if (n->guide_ref[0] == '\0')
    return;
  for (i = 0; i < n->ndocs && bytes < NIP_GUIDE_ONCE; i++) {
    doc = &n->doc[i];
    if (!doc->whole || doc->read == doc->edition)
      continue;
    bytes += doc->length;
    r.doc = doc;
    r.broken = 0;
    if (!nip_store_read(doc->file, doc->md5, doc->length, nip_guide_doc, &r) || r.broken) {
      if (r.broken) {
        nip_store_drop(doc->file, doc->md5, doc->length);
        if (!doc->broken)
          nip_log(n, 4, "nip: the guide %s came whole and cannot be unpacked: it is collected anew",
                  nip_tail(doc->file));
        doc->broken = 1;
      }
      doc->whole = 0;
      again = 1;
    } else if (doc->guide.nev > 0 && !doc->former) {
      got = 1;
    }
  }
  if (got) {
    for (i = 0, j = 0; i < n->ndocs; i++) {
      if (n->doc[i].former)
        nip_guide_forget(n, &n->doc[i]);
      else if (j++ != i)
        n->doc[j - 1] = n->doc[i];
    }
    n->ndocs = j;
  }
  if (again)
    flute_ask_again(n->flute);
}

/* the events of all documents, those of the newest one first; documents that
 * were listed together keep their order. 0: no memory */
static int
nip_guide_all ( const nip_t *n, int64_t today, nip_schedule_t *all )
{
  const nip_guide_doc_t *d;
  uint64_t read = UINT64_MAX;
  int at = -1;
  int next;
  int i;

  for (;;) {
    next = -1;
    for (i = 0; i < n->ndocs; i++) {
      d = &n->doc[i];
      if (d->guide.nev > 0 && (d->read < read || (d->read == read && i > at)) &&
          (next < 0 || d->read > n->doc[next].read))
        next = i;
    }
    if (next < 0)
      return 1;
    if (!nip_schedule_add(all, &n->doc[next].guide, today))
      return 0;
    at = next;
    read = n->doc[next].read;
  }
}

/* the list of the documents of the guide (the content guide manifest) */
static void
nip_guide_list ( nip_t *n, const char *txt, size_t len )
{
  xml_span_t doc = { txt, txt + len };
  xml_span_t tag;
  xml_span_t body;
  char (*url)[HLS_URL];
  int count = 0;
  int i;

  if ((url = calloc(NIP_GUIDES, sizeof(*url))) == NULL)
    return;
  while (xml_next(&doc, "TagRef", &tag, &body)) {
    if (count == NIP_GUIDES) {
      nip_guide_more(n, "addresses");
      break;
    }
    xml_text(body, url[count], sizeof(url[count]));
    if (url[count][0] != '\0')
      count++;
  }
  for (i = 0; i < count && count == n->nguide_urls; i++)
    if (strcmp(url[i], n->guide_url[i]))
      break;
  if (i < count || count != n->nguide_urls) {
    memcpy(n->guide_url, url, sizeof(n->guide_url));
    n->nguide_urls = count;
    for (i = 0; i < count; i++)
      nip_log(n, 7, "nip: a document of the guide: %s", url[i]);
    for (i = 0; i < n->ndocs; i++)
      n->doc[i].former = !nip_guide_names(n, n->doc[i].file);
    flute_ask_again(n->flute);
  }
  free(url);
}

/* the service is named: as the host calls it, else from the list when it
 * has the manifest, else by what the service information or a service
 * description says of it, else by the directory of the manifest */
static void
nip_names ( nip_t *n )
{
  const nip_service_t *sv = n->pres_url[0] ? nip_service_of(n, n->pres_url) : NULL;
  int i;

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
      for (i = 0; i < n->ndocs; i++)
        nip_guide_forget(n, &n->doc[i]);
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
  nip_schedule_t all;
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
  nip_guide_due(n);
  if (n->eit_stale || today != n->eit_day) {
    n->eit_stale = 0;
    n->eit_pos = 0;
    n->eit_day = today;
    memset(&all, 0, sizeof(all));
    if (!nip_guide_all(n, today, &all) ||
        !nip_eit_build(&all, n->sid, n->tsid, NIP_SDT_ONID, today, &n->eit))
      nip_log(n, 3, "nip: no memory for the guide");
    else if (n->eit.n > 0)
      nip_log(n, 6, "nip: %s: guide of %d events in %d sections; %d without a description left out, "
              "%d had no room", n->name[0] ? n->name : "service", n->eit.events, n->eit.n,
              n->eit.untold, n->eit.dropped);
    nip_schedule_clear(&all);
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
  if (len == 0 || d[0] != 0x47) {
    if (!n->odd)
      nip_log(n, 4, "nip: %s: a segment is not a transport stream: such segments are left out",
              n->name[0] ? n->name : "service");
    n->odd = 1;
    n->gap = 1;
    return;
  }
  if (n->gap)
    nip_cc_gap(n);
  n->gap = 0;
  if (!n->have_ids && ts_pat_find(d, len, &n->tsid, &n->sid, &pmt))
    n->have_ids = 1;
  nip_sdt(n);
  /* (what the segment has on the PIDs of SDT and EIT is left out: theirs
   * are written here, and two writers of a PID break its counter. So is
   * what does not begin with the sync byte of a packet) */
  for (i = 0, from = 0; i + 188 <= len; i += 188) {
    const unsigned pid = (((unsigned)d[i + 1] & 0x1f) << 8) | d[i + 2];
    if (d[i] == 0x47 && pid != TS_PID_SDT && pid != TS_PID_EIT) {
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

/* a time in the timescale of a track as the transport stream has it: 90 kHz */
static uint64_t
nip_ticks ( const mp4_track_t *t, int64_t s )
{
  const int64_t ts = (int64_t)t->timescale;

  return ((uint64_t)(s / ts) * 90000 + (uint64_t)(s % ts * 90000 / ts) + NIP_TS_OFFSET) & 0x1ffffffffULL;
}

/* ... and that of one of its samples: what the edit list of the track leaves
 * out is subtracted */
static uint64_t
nip_time ( const mp4_track_t *t, uint64_t time )
{
  return nip_ticks(t, (int64_t)(time - (uint64_t)t->shift));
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
  int pictures;
  int i;

  n->nau = 0;
  if (n->trk[0].have_init)
    mp4_fragments(v, vlen, &n->trk[0].mp4, nip_sample, &c);
  nip_reorder(n);
  pictures = n->nau;
  c.trk = 1;
  if (au != NULL && n->trk[1].have_init)
    mp4_fragments(au, aulen, &n->trk[1].mp4, nip_sample, &c);
  if (n->nau == 0)
    return;
  /* (after a gap in all of the service, or only in its sound) */
  if (n->gap)
    nip_cc_gap(n);
  else if (n->trk[1].gap && n->nau > pictures)
    n->trk[1].pes.cc = (uint8_t)((n->trk[1].pes.cc + 1) & 15);
  if (n->gap || n->nau > pictures)
    n->trk[1].gap = 0;
  n->gap = 0;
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

/* which file of the stream this one is */
static void
nip_id_of ( nip_id_t *id, const flute_file_t *f )
{
  memset(id, 0, sizeof(*id));
  id->group = f->group;
  id->port = f->port;
  id->tsi = f->tsi;
  id->toi = f->toi;
  id->length = f->length;
  nip_copy(id->md5, sizeof(id->md5), f->md5);
}

/* 1: both are the same file, 0: they are two files, -1: it cannot be told
 * (two objects of the same length, without a checksum) */
static int
nip_id_same ( const nip_id_t *a, const nip_id_t *b )
{
  if (a->md5[0] != '\0' && b->md5[0] != '\0')
    return !strcmp(a->md5, b->md5);
  if (a->length != 0 && b->length != 0 && a->length != b->length)
    return 0;
  if (a->group == b->group && a->port == b->port && a->tsi == b->tsi && a->toi == b->toi)
    return 1;
  return -1;
}

/* the last segment of that name that was dealt with; NULL: there was none */
static nip_done_t *
nip_done ( nip_t *n, const char *url )
{
  const uint32_t sum = nip_url_sum(url);
  nip_done_t *d;
  int i;

  for (i = 1; i <= n->ndone; i++) {
    d = &n->done[(n->donepos + NIP_DONE - i) % NIP_DONE];
    if (d->url == sum)
      return d;
  }
  return NULL;
}

static void
nip_pending_drop ( nip_t *n, int i )
{
  free(n->pending[i].data);
  memmove(&n->pending[i], &n->pending[i + 1], sizeof(n->pending[0]) * (size_t)(n->npending - i - 1));
  n->npending--;
}

/* a segment that went out, or that is not needed: it is not collected once
 * more when a table lists it again */
static void
nip_pending_done ( nip_t *n, int i )
{
  nip_done_t *d = &n->done[n->donepos];

  d->url = nip_url_sum(n->pending[i].url);
  d->id = n->pending[i].id;
  d->sum = n->pending[i].sum;
  n->donepos = (n->donepos + 1) % NIP_DONE;
  if (n->ndone < NIP_DONE)
    n->ndone++;
  nip_pending_drop(n, i);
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
 * now will not come. (An encrypted one is of no use, and says nothing.) */
static int
nip_later_waits ( const nip_t *n, const hls_media_t *md, int i )
{
  int k;

  for (k = i + 1; k < md->nsegments; k++)
    if (!md->segment[k].encrypted && nip_pending_find(n, md->segment[k].url) >= 0)
      return 1;
  return 0;
}

/* the segments of a media playlist are MP4 fragments: they have an
 * initialisation segment, or have names like such files. (A transport stream
 * may have an initialisation segment too, RFC 8216, 3.2.) */
static int
nip_fmp4 ( const hls_media_t *md )
{
  static const char *const ext[] = { ".m4s", ".mp4", ".m4v", ".m4a", ".cmfv", ".cmfa" };
  size_t i;

  if (md->nsegments == 0 || nip_ext(md->segment[0].url, ".ts"))
    return 0;
  for (i = 0; i < sizeof(ext) / sizeof(ext[0]); i++)
    if (nip_ext(md->segment[0].url, ext[i]))
      return 1;
  return md->map[0] != '\0';
}

/* ... or sound without a container (RFC 8216, 3.4) */
static int
nip_packed ( const hls_media_t *md )
{
  static const char *const ext[] = { ".aac", ".mp3", ".ac3", ".ec3" };
  size_t i;

  for (i = 0; md->nsegments > 0 && i < sizeof(ext) / sizeof(ext[0]); i++)
    if (nip_ext(md->segment[0].url, ext[i]))
      return 1;
  return 0;
}

/* the playlists of the service: of its variant (0), of its sound (1), of
 * the other variants (2 on) */
static const nip_list_t *
nip_list ( const nip_t *n, int k )
{
  return k < 2 ? &n->trk[k].list : &n->alt[k - 2].list;
}

/* the number of an entry as the service counts */
static int64_t
nip_seq ( const nip_list_t *l, int i )
{
  return l->media.segment[i].seq - l->shift;
}

/* the entry of a number of the service in a playlist; -1: it has none, or
 * how it counts is not known */
static int
nip_place ( const nip_list_t *l, int64_t seq )
{
  int i;

  for (i = 0; l->mapped && i < l->media.nsegments; i++)
    if (nip_seq(l, i) == seq)
      return i;
  return -1;
}

/* a playlist of the service names the segment, whatever its number says */
static int
nip_named ( const nip_t *n, const char *url )
{
  const nip_list_t *l;
  int i;
  int k;

  for (k = 0; k < 2 + n->nalt; k++)
    for (l = nip_list(n, k), i = 0; i < l->media.nsegments; i++)
      if (nip_same(l->media.segment[i].url, url))
        return 1;
  return 0;
}

/* ... and it does with a number that is past */
static int
nip_past ( const nip_t *n, const char *url )
{
  const nip_list_t *l;
  int i;
  int k;

  for (k = 0; n->started && k < 2 + n->nalt; k++)
    for (l = nip_list(n, k), i = 0; l->mapped && i < l->media.nsegments; i++)
      if (nip_seq(l, i) < n->next_seq && nip_same(l->media.segment[i].url, url))
        return 1;
  return 0;
}

/* when a segment that waits starts (90 kHz): one of a transport stream, or
 * one of MP4 fragments as a segment of the stream k of the service */
static int
nip_start ( const nip_t *n, int k, int j, uint64_t *at )
{
  const nip_pending_t *p = &n->pending[j];
  int64_t t;

  if (!n->fmp4)
    return ts_first_pts(p->data, p->len, at);
  if (!n->trk[k].have_init || !mp4_start(p->data, p->len, &n->trk[k].mp4, &t))
    return 0;
  *at = nip_ticks(&n->trk[k].mp4, t);
  return 1;
}

/* how far apart two times are, either way */
static int64_t
nip_distance ( uint64_t a, uint64_t b )
{
  const int64_t d = nip_apart(a, b);

  return d < 0 ? -d : d;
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

/* a segment goes out: from here on it is counted anew how often the playlists
 * go on without one */
static void
nip_went_out ( nip_t *n )
{
  int k;

  n->segments++;
  n->started = 1;
  n->trk[0].list.news = n->trk[1].list.news = 0;
  for (k = 0; k < n->nalt; k++)
    n->alt[k].list.news = 0;
}

/* --- segments of a TS: by their numbers, from whichever variant has them --- */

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

/* Learns how the playlists count: a waiting segment that starts at the same
 * time as the last one that went out has the same number, and one that starts
 * where that one ended has the next number. The closest match counts, within
 * half the length of the last segment and a second at most. For the other
 * variants this is done again before each number: if the numbers of one change
 * because its packager started anew, they are known again as soon as such a
 * segment is here. For the variant taken it is done only when the service
 * began with another one. */
static void
nip_learn ( nip_t *n )
{
  const int64_t near = n->last_ms > 0 && n->last_ms < 2000 ? (int64_t)n->last_ms * 45 : 90000;
  const uint64_t end = n->last_pts + (uint64_t)n->last_ms * 90;
  nip_list_t *l;
  uint64_t at;
  int64_t best;
  int64_t d;
  int k;
  int i;
  int j;

  for (k = 0; n->have_last && k < 2 + n->nalt; k++) {
    l = k < 2 ? &n->trk[k].list : &n->alt[k - 2].list;
    if (k == 1 || (k == 0 && l->mapped))
      continue;
    best = near;
    for (i = 0; i < l->media.nsegments; i++) {
      if ((j = nip_pending_find(n, l->media.segment[i].url)) < 0 || !nip_start(n, 0, j, &at))
        continue;
      if ((d = nip_distance(at, n->last_pts)) < best) {
        best = d;
        l->shift = l->media.segment[i].seq - (n->next_seq - 1);
        l->mapped = 1;
      }
      if ((d = nip_distance(at, end)) < best) {
        best = d;
        l->shift = l->media.segment[i].seq - n->next_seq;
        l->mapped = 1;
      }
    }
  }
}

/* a segment with a later number than seq waits, so that of seq is due */
static int
nip_later ( const nip_t *n, int64_t seq )
{
  const nip_list_t *l;
  int i;
  int k;

  for (k = 0; k < 2 + n->nalt; k++)
    for (l = nip_list(n, k), i = 0; l->mapped && i < l->media.nsegments; i++)
      if (nip_seq(l, i) > seq && !l->media.segment[i].encrypted &&
          nip_pending_find(n, l->media.segment[i].url) >= 0)
        return 1;
  return 0;
}

/* another variant than the one taken lists the number, and not encrypted */
static int
nip_alt_lists ( const nip_t *n, int64_t seq )
{
  int i;
  int k;

  for (k = 2; k < 2 + n->nalt; k++)
    if ((i = nip_place(nip_list(n, k), seq)) >= 0 && !nip_list(n, k)->media.segment[i].encrypted)
      return 1;
  return 0;
}

/* the first number after seq that a playlist has (seq + 1: none does) */
static int64_t
nip_listed_after ( const nip_t *n, int64_t seq )
{
  const nip_list_t *l;
  int64_t next = seq + 1;
  int any = 0;
  int i;
  int k;

  for (k = 0; k < 2 + n->nalt; k++)
    for (l = nip_list(n, k), i = 0; l->mapped && i < l->media.nsegments; i++)
      if (nip_seq(l, i) > seq && (!any || nip_seq(l, i) < next)) {
        next = nip_seq(l, i);
        any = 1;
      }
  return next;
}

/* The segment of the number seq of another variant that is here, the best
 * variant first: its place among those that wait (-1: none), the playlist
 * it is of and its entry there. It is taken only when it starts where the
 * segment before ended (within a second): the variants of a presentation
 * show the same at the same time. If that time is not known, only the
 * variant that is going out already is continued. */
static int
nip_alt_find ( const nip_t *n, int64_t seq, int *which, int *entry )
{
  const nip_list_t *l;
  uint64_t at;
  int i;
  int j;
  int k;

  for (k = 2; k < 2 + n->nalt; k++) {
    l = nip_list(n, k);
    if ((i = nip_place(l, seq)) < 0 || l->media.segment[i].encrypted ||
        (j = nip_pending_find(n, l->media.segment[i].url)) < 0)
      continue;
    if (n->have_last ? !nip_start(n, 0, j, &at) ||
                       nip_distance(at, n->last_pts + (uint64_t)n->last_ms * 90) > 90000 : k != n->from)
      continue;
    *which = k;
    *entry = i;
    return j;
  }
  return -1;
}

/* why no other variant stood in for the segment of a number, for the log:
 * of each one whether its list has the number, whether the segment came,
 * and how far it starts from where the one before ended */
static void
nip_alt_why ( const nip_t *n, int64_t seq, char *buf, size_t len )
{
  const nip_list_t *l;
  const char *what;
  char apart[96];
  char one[160];
  uint64_t at;
  int a;
  int i;
  int j;

  buf[0] = '\0';
  for (a = 0; a < n->nalt; a++) {
    l = &n->alt[a].list;
    i = nip_place(l, seq);
    if (l->media.nsegments == 0) {
      what = "no list of it yet";
    } else if (!l->mapped) {
      what = "how it counts is not known yet";
    } else if (i < 0) {
      what = "its list does not have the number";
    } else if (l->media.segment[i].encrypted) {
      what = "encrypted";
    } else if ((j = nip_pending_find(n, l->media.segment[i].url)) < 0) {
      what = "did not come";
    } else if (!n->have_last) {
      what = "here, but no segment went out before it";
    } else if (!nip_start(n, 0, j, &at)) {
      what = "here, without a time stamp";
    } else {
      snprintf(apart, sizeof(apart), "here, but starts %d s from where the last one ended",
               (int)(nip_apart(at, n->last_pts + (uint64_t)n->last_ms * 90) / 90000));
      what = apart;
    }
    snprintf(one, sizeof(one), "%s%dx%d: %s", a ? "; " : "", n->alt[a].width, n->alt[a].height, what);
    nip_cat(buf, len, one);
  }
  if (n->nalt == 0)
    nip_copy(buf, len, "there is no other variant");
}

/* the segments go out from the playlist k from the number seq on */
static void
nip_from ( nip_t *n, int k, int64_t seq )
{
  if (k == n->from)
    return;
  n->from = k;
  if (k == 0)
    nip_log(n, 6, "nip: %s: the segments of its variant come again", n->name[0] ? n->name : "service");
  else
    nip_log(n, 4, "nip: %s: segments of its variant do not come (from number %lld on): those of %dx%d go out",
            n->name[0] ? n->name : "service", (long long)seq, n->alt[k - 2].width, n->alt[k - 2].height);
}

/* The start of a service with TS segments: the first segment of the variant
 * taken that is here goes first. If there is none, but another variant has two
 * segments, the service begins with that one and counts by its playlist until
 * a segment of the variant taken tells how its own playlist counts. (If a
 * segment beside the playlist of the variant taken is in no playlist yet, the
 * next edition will name it, and the service waits for that.) */
static int
nip_begin ( nip_t *n )
{
  nip_list_t *own = &n->trk[0].list;
  nip_list_t *l;
  int first;
  int count;
  int i;
  int k;

  for (i = 0; i < own->media.nsegments; i++)
    if (!own->media.segment[i].encrypted && nip_pending_find(n, own->media.segment[i].url) >= 0) {
      own->mapped = 1;
      own->shift = 0;
      n->next_seq = own->media.segment[i].seq;
      n->from = 0;
      n->started = 1;
      return 1;
    }
  for (i = 0; i < n->npending; i++)
    if (nip_beside_media(own->url, &own->media, n->pending[i].url) && !nip_named(n, n->pending[i].url))
      return 0;
  for (k = 2; k < 2 + n->nalt; k++) {
    l = &n->alt[k - 2].list;
    for (count = 0, first = -1, i = 0; i < l->media.nsegments; i++)
      if (!l->media.segment[i].encrypted && nip_pending_find(n, l->media.segment[i].url) >= 0) {
        if (first < 0)
          first = i;
        count++;
      }
    if (count < 2)
      continue;
    own->mapped = 0;
    own->shift = 0;
    l->mapped = 1;
    l->shift = 0;
    n->next_seq = l->media.segment[first].seq;
    n->started = 1;
    nip_from(n, k, n->next_seq);
    return 1;
  }
  return 0;
}

/* Nothing goes out for the number seq: the continuity counters show a gap, and
 * the time moves on by what is missing. If no playlist has the number because
 * the numbers jumped ahead, everything up to the next number they have is one
 * gap, and the end of the last segment says nothing about what comes then.
 * sg: the entry of the variant taken, NULL when it has none. If that one is
 * encrypted, nothing was lost. */
static void
nip_skip ( nip_t *n, int64_t seq, const hls_segment_t *sg )
{
  char why[320];
  int64_t next = seq + 1;

  if (sg == NULL && !nip_alt_lists(n, seq))
    next = nip_listed_after(n, seq);
  if (sg == NULL || !sg->encrypted) {
    n->st.lost++;
    if (sg != NULL)
      nip_gone(n, sg->url);
    if (next > seq + 1) {
      nip_log(n, 4, "nip: %s: nothing goes out for the numbers %lld to %lld (no list has them)",
              n->name[0] ? n->name : "service", (long long)seq, (long long)(next - 1));
      n->have_last = 0;
    } else {
      nip_alt_why(n, seq, why, sizeof(why));
      nip_log(n, 4, "nip: %s: nothing goes out for the segment of the number %lld (%s)",
              n->name[0] ? n->name : "service", (long long)seq, why);
    }
  }
  n->gap = 1;
  if (n->have_last)
    n->last_pts += (uint64_t)n->last_ms * 90;
  if (sg != NULL)
    n->last_ms = sg->ms;
  n->next_seq = next;
}

/* Segments of a TS go out by their numbers: the next one is the one of the
 * variant taken when it is here. When it is not, and a later segment of any
 * variant is (it is due: the sender is past it), the segment of that number
 * of another variant goes out for it - the variants of a presentation show
 * the same at the same time, in segments that start alike. They need not
 * count alike: the numbers of another variant are taken as those of the
 * variant taken by the start of its segments (nip_learn), and say nothing
 * before that is known. A sender leaves out segments of one variant for a
 * while, and then its playlist stands still too: the numbers go on by what
 * the other variants list. A number no variant has is lost. An encrypted
 * segment never goes out: that of a variant that is not encrypted takes its
 * place, as if it had not come. */
static void
nip_emit_ts ( nip_t *n )
{
  const nip_list_t *own = &n->trk[0].list;
  const hls_segment_t *sg;
  const hls_segment_t *go;
  int64_t seq;
  int i;
  int j;
  int k;

  if (!n->started && !nip_begin(n))
    return;
  for (;;) {
    nip_learn(n);
    seq = n->next_seq;
    k = 0;
    i = nip_place(own, seq);
    sg = go = i >= 0 ? &own->media.segment[i] : NULL;
    j = sg != NULL && !sg->encrypted ? nip_pending_find(n, sg->url) : -1;
    if (j < 0) {
      if (!nip_later(n, seq) && (sg == NULL || !sg->encrypted || nip_alt_lists(n, seq)))
        break;                  /* it may still come */
      if ((j = nip_alt_find(n, seq, &k, &i)) < 0) {
        nip_skip(n, seq, sg);
        continue;
      }
      go = &nip_list(n, k)->media.segment[i];
    }
    nip_from(n, k, seq);
    nip_last(n, n->pending[j].data, n->pending[j].len, go->ms);
    nip_segment_ts(n, n->pending[j].data, n->pending[j].len);
    nip_pending_done(n, j);
    if (k != 0 && sg != NULL)
      flute_forget(n->flute, nip_gone_quiet, (void *)(uintptr_t)sg->url);
    nip_went_out(n);
    n->next_seq = seq + 1;
  }
}

/* --- MP4 fragments: in the order of the playlist, the sound with the picture --- */

/* the sound of a segment of the picture, when it is not here */
enum { NIP_SOUND_LOST = -1, NIP_SOUND_AWAITED = -2, NIP_SOUND_NONE = -3 };

static void nip_sound_within ( nip_t *n );

/* The sound that goes with the entry i of the playlist of the picture, whose
 * segment waits at j: its place among those that wait, or what became of it.
 * The playlist of the sound need not count like that of the picture. The
 * segment with the same number is taken if it starts with the picture (within
 * half of its length). Otherwise it is the one that does, which also tells how
 * far apart the two count. If the addresses contain the time (DASH), the
 * nearest time counts: the two are not cut at exactly the same time. */
static int
nip_sound_of ( nip_t *n, int i, int j )
{
  const hls_media_t *md = &n->trk[0].list.media;
  const hls_segment_t *sg = &md->segment[i];
  nip_list_t *l = &n->trk[1].list;
  const hls_segment_t *s;
  const int times = md->by_time && l->media.by_time;
  const int64_t half = (int64_t)(sg->ms ? sg->ms : 1000) * 45;
  int64_t least = (int64_t)(sg->ms ? sg->ms : 1000) * 500 + 1;
  int64_t d;
  uint64_t at;
  uint64_t start;
  int timed;
  int apart = 0;
  int e = -1;
  int p = -1;
  int k;
  int q;

  for (k = 0; k < l->media.nsegments; k++) {
    s = &l->media.segment[k];
    if (!times) {
      if (nip_seq(l, k) == sg->seq)
        e = k;
    } else if ((d = s->seq > sg->seq ? s->seq - sg->seq : sg->seq - s->seq) < least) {
      least = d;
      e = k;
    }
  }
  if (e >= 0) {
    p = nip_pending_find(n, l->media.segment[e].url);
    if (p == j) {               /* (it lists the segments of the picture) */
      nip_sound_within(n);
      return NIP_SOUND_NONE;
    }
    if (l->media.segment[e].encrypted)
      return NIP_SOUND_NONE;
  }
  timed = !times && nip_start(n, 0, j, &at);
  if (p >= 0 && timed && nip_start(n, 1, p, &start) && nip_distance(start, at) > half) {
    apart = 1;
    p = e = -1;
    l->mapped = 0;
  }
  if (p < 0 && timed) {
    least = half + 1;
    for (k = 0; k < l->media.nsegments; k++) {
      s = &l->media.segment[k];
      if (s->encrypted || (q = nip_pending_find(n, s->url)) < 0 || q == j || !nip_start(n, 1, q, &start) ||
          (d = nip_distance(start, at)) >= least)
        continue;
      least = d;
      p = q;
      e = k;
      l->shift = s->seq - sg->seq;
    }
  }
  if (p >= 0) {
    l->mapped = 1;
    return p;
  }
  /* (it comes beside the picture: wait for it until a later one is here) */
  if (!nip_later_waits(n, md, i) && !(e >= 0 && (times || l->mapped) && nip_later_waits(n, &l->media, e)))
    return NIP_SOUND_AWAITED;
  if (apart && !n->trk[1].gap)
    nip_log(n, 4, "nip: %s: the sound of the number %lld does not start with the picture: it is left out",
            n->name[0] ? n->name : "service", (long long)sg->seq);
  return NIP_SOUND_LOST;
}

/* MP4 fragments mean nothing without their initialisation segment, and
 * something wrong with that of another presentation, so they wait for it. If
 * it only may have changed, or if that of the sound is missing at the start,
 * they wait until there are a few of them: it need not come at all. */
static int
nip_init_awaited ( const nip_t *n )
{
  const hls_media_t *md = &n->trk[0].list.media;
  const int sound = n->trk[1].list.url[0] != '\0';
  int waits = 0;
  int i;

  if (!n->trk[0].have_init)
    return 1;
  if (!n->trk[0].init_next && !(sound && (n->trk[1].init_next || (!n->trk[1].have_init && !n->started))))
    return 0;
  for (i = 0; i < md->nsegments; i++)
    waits += nip_pending_find(n, md->segment[i].url) >= 0;
  return waits < NIP_NEWS;
}

/* What waits goes out when it is its turn, in the order of the playlist of the
 * picture. A segment that is missing while a later one is here was lost, and
 * the next one goes out. An encrypted one does not go out, but is not lost. */
static void
nip_emit_mp4 ( nip_t *n )
{
  const hls_media_t *md = &n->trk[0].list.media;
  const hls_segment_t *sg;
  int with;
  int i;
  int j;
  int s;

  if (nip_init_awaited(n))
    return;
  for (i = 0; i < md->nsegments; i++) {
    sg = &md->segment[i];
    if (n->started && sg->seq < n->next_seq)
      continue;
    if (sg->encrypted) {
      if (n->started) {
        n->gap = 1;
        n->next_seq = sg->seq + 1;
      }
      continue;
    }
    j = nip_pending_find(n, sg->url);
    if (j < 0 && !n->started)
      continue;                 /* (the first that is here begins) */
    if (j < 0 && !nip_later_waits(n, md, i))
      return;                   /* it may still come */
    if (n->started && !md->by_time && sg->seq > n->next_seq) {
      n->st.lost++;
      n->gap = 1;
      if (sg->seq > n->next_seq + 1)
        nip_log(n, 4, "nip: %s: nothing goes out for the numbers %lld to %lld (no list has them)",
                n->name[0] ? n->name : "service", (long long)n->next_seq, (long long)(sg->seq - 1));
      else
        nip_log(n, 4, "nip: %s: nothing goes out for the segment of the number %lld (its list does not have it)",
                n->name[0] ? n->name : "service", (long long)n->next_seq);
      n->next_seq = sg->seq;
    }
    if (j < 0) {
      n->st.lost++;
      nip_gone(n, sg->url);
      n->gap = 1;
      n->next_seq = sg->seq + 1;
      continue;
    }
    s = NIP_SOUND_NONE;
    if (n->trk[1].list.url[0] != '\0') {
      if ((s = nip_sound_of(n, i, j)) == NIP_SOUND_AWAITED)
        return;
      n->st.lost += s == NIP_SOUND_LOST;
      n->trk[1].gap |= s < 0;
    }
    /* (its sound: in a segment of its own, or in that of the picture) */
    with = n->trk[1].list.url[0] != '\0' ? s : n->trk[1].have_init ? j : -1;
    nip_segment_mp4(n, n->pending[j].data, n->pending[j].len,
                    with >= 0 ? n->pending[with].data : NULL, with >= 0 ? n->pending[with].len : 0);
    if (s >= 0) {
      nip_pending_done(n, s);
      j = nip_pending_find(n, sg->url);
    }
    nip_pending_done(n, j);
    nip_went_out(n);
    n->next_seq = sg->seq + 1;
  }
}

/* A segment that waits: 1 its turn is still to come, -1 it will not go out
 * (its number is past, or it is encrypted), 0 no playlist says anything about
 * it. If it has the name of another one that went out, the number the
 * playlists have for that name does not count: it belongs to the other one. */
static int
nip_turn ( const nip_t *n, int j )
{
  const nip_list_t *l;
  int turn = 0;
  int i;
  int k;

  for (k = 0; k < 2 + n->nalt; k++)
    for (l = nip_list(n, k), i = 0; i < l->media.nsegments; i++) {
      if (!nip_same(n->pending[j].url, l->media.segment[i].url))
        continue;
      if (l->media.segment[i].encrypted)
        turn = -1;
      else if (l->mapped && (!n->started || nip_seq(l, i) >= n->next_seq))
        return 1;
      else if (l->mapped && !n->pending[j].again)
        turn = -1;
    }
  return turn;
}

/* What waits goes out when it is its turn, and what will not go out any more
 * is given up: a file that was taken but has not come whole for a long time
 * (of one that was sent before this began, only the listing comes), a segment
 * whose number is past, and one that is still in no playlist after that time,
 * or only in one whose way of counting is not known. This also happens while
 * no playlist comes. */
static void
nip_emit ( nip_t *n )
{
  int turn;
  int j;

  if (n->fmp4)
    nip_emit_mp4(n);
  else
    nip_emit_ts(n);
  flute_forget(n->flute, nip_overtaken, n);
  for (j = n->npending - 1; j >= 0; j--) {
    turn = nip_turn(n, j);
    if (turn < 0 || (turn == 0 && n->pending[j].since + NIP_STALE <= NIP_NOW(n)))
      nip_pending_drop(n, j);
  }
}

/* the extension of an address, "" none */
static void
nip_ext_of ( const char *url, char *ext, size_t len )
{
  const char *e = url + strcspn(url, "?");
  const char *p = e;

  while (p > url && p[-1] != '.' && p[-1] != '/')
    p--;
  nip_copyn(ext, len, p, p > url && p[-1] == '.' ? (size_t)(e - p) : 0);
}

/* Whether a file is a segment of the service: one that a playlist of it names
 * and that is not encrypted, or one beside its segments with the same
 * extension. (A variant that stands in may come in another session.) */
static int
nip_segment_wanted ( const nip_t *n, const char *location )
{
  static const char *const known[] = { "ts", "m4s", "mp4", "m4v", "m4a", "cmfv", "cmfa" };
  const nip_list_t *l;
  char ext[8];
  char like[8];
  int beside = 0;
  size_t x;
  int i;
  int k;

  for (k = 0; k < 2; k++)
    if (nip_same(n->trk[k].init_url, location))
      return 0;
  nip_ext_of(location, ext, sizeof(ext));
  for (k = 0; k < 2 + n->nalt; k++) {
    l = nip_list(n, k);
    for (i = l->media.nsegments - 1; i >= 0; i--)
      if (nip_same(l->media.segment[i].url, location))
        return !l->media.segment[i].encrypted;
    if (beside || !nip_beside_media(l->url, &l->media, location))
      continue;
    if (l->media.nsegments > 0) {
      nip_ext_of(l->media.segment[l->media.nsegments - 1].url, like, sizeof(like));
      beside = !strcasecmp(ext, like);
    }
    for (x = 0; l->media.nsegments == 0 && x < sizeof(known) / sizeof(known[0]); x++)
      beside |= !strcasecmp(ext, known[x]);
  }
  return beside;
}

/* **************************************************************************
 * The files
 * *************************************************************************/

static void nip_dash_segment ( nip_t *n, const flute_file_t *f );

static int
nip_want_kind ( void *opaque, flute_file_t *f )
{
  nip_t *n = opaque;
  nip_guide_doc_t *doc;
  nip_done_t *done;
  nip_id_t id;
  int init = 0;
  int take = 0;
  int same;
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
  if ((doc = nip_guide_listed(n, f)) != NULL) {
    /* (a length the table does not say comes with the first piece) */
    if (!doc->whole)
      doc->whole = nip_store_have(doc->file, doc->md5, doc->length) == 1000;
    if (doc->whole)
      return 0;
    f->tag = (void *)(intptr_t)NIP_F_GUIDE;
    return FLUTE_PIECES;
  }
  /* the initialisation segments of its streams (they come in the session of
   * the configuration, or in its own): each is read once, and again when
   * another file has the name, or may have it: its bytes will tell */
  nip_id_of(&id, f);
  for (i = 0; i < 2; i++) {
    nip_track_t *t = &n->trk[i];
    if (f->length > NIP_PLAYLIST || !nip_same(t->init_url, f->location))
      continue;
    init = 1;
    same = t->init_sum != 0 ? nip_id_same(&t->init_id, &id) : -1;
    if (same >= 0)
      t->init_next = !same;
    take |= same != 1 && !t->list.encrypted;
  }
  if (init) {
    f->tag = (void *)(intptr_t)NIP_F_INIT;
    return take;
  }
  if (f->length <= NIP_SEGMENT && nip_segment_wanted(n, f->location)) {
    /* Not one that waits already or went out: the table only lists it again.
     * Nor one that is past, unless another file went out under its name: then
     * the number the playlists have for that name belongs to the other one. */
    if ((j = nip_pending_find(n, f->location)) >= 0) {
      if (nip_id_same(&n->pending[j].id, &id) == 1)
        return 0;
    } else if ((done = nip_done(n, f->location)) != NULL) {
      if (nip_id_same(&done->id, &id) == 1)
        return 0;
    } else if (nip_past(n, f->location)) {
      return 0;
    }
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

/* puts another playlist in this place of the service */
static void
nip_list_set ( nip_list_t *l, const char *url )
{
  memset(l, 0, sizeof(*l));
  l->back = -1;
  nip_copy(l->url, sizeof(l->url), url);
}

/* gives a stream of the service another playlist ("": none) */
static void
nip_track_set ( nip_track_t *t, const char *url )
{
  nip_list_set(&t->list, url);
  mp4_track_clear(&t->mp4);
  t->init_url[0] = '\0';
  t->have_init = 0;
  t->init_sum = 0;
  t->init_next = 0;
  t->lead = 0;
  t->have_dts = 0;
}

/* the other variants of a presentation of transport stream segments, the one
 * of the highest rate first: what stands in when a segment of the variant
 * taken does not come */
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
  if (n->fmp4)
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
    nip_list_set(&n->alt[i].list, m->variant[order[i]].url);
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

/* The sound of the variant that was taken (MP4 fragments): the rendition of
 * its group that the stage can make the most of, and of several such the
 * default one, else the first. If it has no playlist of its own, or that of
 * the variant, the sound is in the segments of the variant. */
static void
nip_sound ( nip_t *n )
{
  const hls_master_t *m = &n->masters[n->master].master;
  const char *own = n->trk[0].list.url;
  const hls_audio_t *best = NULL;
  const hls_audio_t *a;
  int most = 0;
  int found;
  int rank;
  int i;

  for (i = 0; n->group_id[0] != '\0' && i < m->naudios; i++) {
    a = &m->audio[i];
    if (strcmp(a->group, n->group_id))
      continue;
    rank = 3;
    if (a->url[0] != '\0' && !nip_same(a->url, own)) {
      rank = nip_rank(a->codecs);
      found = nip_found_rank(n, a->url);
      rank = found < rank ? found : rank;
    }
    if (rank > most || (rank == most && best != NULL && a->dflt && !best->dflt)) {
      best = a;
      most = rank;
    }
  }
  nip_track_set(&n->trk[1], best != NULL && !nip_same(best->url, own) ? best->url : "");
  nip_lang(best != NULL ? best->lang : "", n->trk[1].lang);
}

/* the sound is in the segments of the picture: what their initialisation
 * segment says of it is read when that comes next */
static void
nip_sound_within ( nip_t *n )
{
  nip_track_set(&n->trk[1], "");
  n->trk[0].init_sum = 0;
  flute_ask_again(n->flute);
}

/* the service takes a variant of a presentation: its media playlist, the
 * audio rendition of its group when that has segments of its own, the
 * other variants to stand in */
static void
nip_take ( nip_t *n, const nip_master_t *m, int v, const nip_seen_t *seen )
{
  const hls_variant_t *var = &m->master.variant[v];
  int beside = 0;
  int i;

  nip_track_set(&n->trk[0], var->url);
  nip_track_set(&n->trk[1], "");
  n->trk[0].list.mapped = 1;
  n->master = (int)(m - n->masters);
  nip_copy(n->pres_url, sizeof(n->pres_url), m->url);
  nip_copy(n->group_id, sizeof(n->group_id), var->audio);
  n->fmp4 = seen->fmp4;
  n->started = 0;
  n->have_last = 0;
  n->from = 0;
  n->gap = n->segments > 0;
  if (n->fmp4)
    nip_sound(n);
  nip_alts(n, &m->master, v);
  nip_names(n);
  flute_ask_again(n->flute);
  nip_log(n, 6, "nip: %s, %s variant %dx%d %.1f Mbit/s of %d%s", n->name[0] ? n->name : "service",
          m->dash ? "DASH" : "HLS", var->width, var->height, var->bandwidth / 1e6, m->master.nvariants,
          n->trk[1].list.url[0] ? ", audio in segments of its own" : "");
  for (i = 0; !n->fmp4 && var->audio[0] != '\0' && i < m->master.naudios; i++)
    beside |= !strcmp(m->master.audio[i].group, var->audio) && m->master.audio[i].url[0] != '\0' &&
              !nip_same(m->master.audio[i].url, var->url);
  if (beside && !n->apart)
    nip_log(n, 5, "nip: %s: it has audio in transport stream segments of its own: that is not put into this one",
            n->name[0] ? n->name : "service");
  n->apart |= beside;
}

/* What the service plays: the presentation whose master playlist names a
 * media playlist of its session as a variant (the master may come in another
 * session). Of its variants there, the one the stage can make the most of is
 * taken, and of several such the one with the highest rate. The variant taken
 * stays once something of it went out, as the rates of a master change with
 * every edition. Until then a better one that is seen takes its place. Of a
 * presentation that comes as HLS and as DASH, the kind asked for replaces the
 * other one, as which one is seen first is a matter of chance. When no manifest
 * names the variant any more, or the manifest that did no longer comes, and its
 * playlist stands still while that of another one goes on, the service goes on
 * with the other one. */
static void
nip_choose ( nip_t *n )
{
  const char *own = n->trk[0].list.url;
  const hls_variant_t *var;
  const nip_seen_t *seen = NULL;
  const nip_seen_t *sn;
  nip_master_t *best = NULL;
  nip_master_t *m;
  uint32_t rate = 0;
  int rank = -1;
  int most = -1;
  int bv = -1;
  int gone = 0;
  int other = 0;
  int r;
  int v;
  int i;

  if (n->me == NULL)
    return;
  if (own[0] != '\0') {
    m = &n->masters[n->master];
    sn = nip_seen(n->me, own);
    /* (several variants may share one playlist, each with another sound) */
    for (v = 0; v < m->master.nvariants; v++) {
      var = &m->master.variant[v];
      if (!nip_same(var->url, own))
        continue;
      r = sn != NULL ? nip_variant_rank(n, var, sn) : 3;
      if (r > rank || (r == rank && var->bandwidth > rate)) {
        rank = r;
        rate = var->bandwidth;
      }
    }
    gone = rank < 0 || m->since + NIP_STALE <= NIP_NOW(n);
    /* (the kind not asked for: left for its twin, whatever the rates) */
    other = !n->started && (m->dash != NULL) != n->prefer_dash && nip_twin(n, m, n->me);
    /* (or it was taken anew often enough: rates that go up and down must not
     * keep it from starting) */
    if (!gone && (n->started || (!other && n->retaken >= NIP_RETAKES)))
      return;
  }
  for (i = 0; i < n->nmasters; i++) {
    m = &n->masters[i];
    if (gone && rank >= 0 && i == n->master)
      continue;
    if ((v = nip_variant(n, m, n->me, gone ? NIP_NEWS : 0, NULL, &sn)) < 0)
      continue;
    /* (of one that comes as HLS and as DASH, the kind asked for) */
    if (nip_twin(n, m, n->me) && (m->dash != NULL) != n->prefer_dash)
      continue;
    var = &m->master.variant[v];
    r = nip_variant_rank(n, var, sn);
    if (r > most || (r == most && var->bandwidth > best->master.variant[bv].bandwidth)) {
      best = m;
      bv = v;
      most = r;
      seen = sn;
    }
  }
  if (best == NULL)
    return;
  if (gone) {
    nip_log(n, 4, "nip: %s: its variant is not sent any more: it goes on with another one",
            n->name[0] ? n->name : "service");
  } else if (own[0] != '\0' && !other) {
    if (most < rank || (most == rank && best->master.variant[bv].bandwidth <= rate))
      return;
    n->retaken++;
  }
  nip_take(n, best, bv, seen);
}

/* The presentation began anew: it goes on with the first of its segments that
 * is here, and how the other playlists count is learnt again. Its segments and
 * initialisation segments may have the names of earlier ones. The segments
 * that went out are therefore forgotten, and the initialisation segments
 * looked at again. What came before its first segment belongs to the old
 * presentation, except for what starts at the same time: the sound, or another
 * variant. */
static void
nip_anew ( nip_t *n )
{
  const hls_media_t *md = &n->trk[0].list.media;
  const int64_t half = (int64_t)(md->segment[0].ms ? md->segment[0].ms : 1000) * 45;
  uint64_t at;
  uint64_t start;
  int64_t d;
  int first = -1;
  int with;
  int i;
  int j;
  int k;

  nip_log(n, 4, "nip: %s: its presentation started anew", n->name[0] ? n->name : "service");
  n->started = 0;
  n->have_last = 0;
  n->from = 0;
  n->gap = 1;
  n->ndone = 0;
  n->donepos = 0;
  for (k = 0; k < 2 + n->nalt; k++) {
    nip_list_t *l = k < 2 ? &n->trk[k].list : &n->alt[k - 2].list;
    l->mapped = k == 0;
    l->shift = 0;
    l->news = 0;
  }
  for (k = 0; k < 2; k++) {
    n->trk[k].lead = 0;
    n->trk[k].have_dts = 0;
    n->trk[k].init_next = n->trk[k].init_sum != 0;
  }
  flute_ask_again(n->flute);
  for (i = 0; i < md->nsegments && first < 0; i++)
    if (!md->segment[i].encrypted)
      first = nip_pending_find(n, md->segment[i].url);
  if (first < 0 || !nip_start(n, 0, first, &at))
    return;
  for (j = first - 1; j >= 0; j--) {
    for (with = 0, k = 0; k < 2 && !with; k++)
      if (nip_start(n, k, j, &start)) {
        d = nip_apart(start, at);
        with = d > -half && d < NIP_ELSEWHERE;
      }
    if (!with)
      nip_pending_drop(n, j);
  }
}

/* An edition of a playlist ends before the one that was read last. It belongs
 * to another presentation when the two have different names for its last
 * number, or when its newest segment is new: nothing with that name went out,
 * or another file with that name waits. Otherwise it is an old edition that
 * was sent once more, until the next one goes on from it. */
static int
nip_went_back ( nip_t *n, const nip_list_t *l, const hls_segment_t *newest )
{
  int known = 0;
  int i;
  int j;

  for (i = 0; i < l->media.nsegments; i++) {
    if (nip_same(l->media.segment[i].url, newest->url)) {
      known = 1;
      if (l->media.segment[i].seq == newest->seq)
        return 0;
    } else if (l->media.segment[i].seq == newest->seq) {
      return 1;
    }
  }
  j = nip_pending_find(n, newest->url);
  if (j >= 0 && n->pending[j].again)
    return 1;
  if (!known && nip_done(n, newest->url) == NULL)
    return 1;
  return l->back >= 0 && newest->seq > l->back;
}

/* The playlist k of the service (nip_list) has a new edition. One without
 * segments says nothing. If its numbers begin anew and the service counts by
 * them, the presentation has begun anew. If it does not count by them, only
 * how this playlist counts is learnt again. anew: it is known already that
 * they did. */
static void
nip_edition ( nip_t *n, int k, const hls_media_t *md, int anew )
{
  nip_list_t *l = k < 2 ? &n->trk[k].list : &n->alt[k - 2].list;
  nip_track_t *t = k < 2 ? &n->trk[k] : NULL;
  const int by = k == 0 || (k == n->from && !n->trk[0].list.mapped);
  const hls_segment_t *newest;
  int64_t last;
  int jumped = 0;

  /* (nothing but a transport stream stands in for one) */
  if (md->nsegments == 0 || (k > 1 && (nip_fmp4(md) || nip_packed(md))))
    return;
  newest = &md->segment[md->nsegments - 1];
  if (l->media.nsegments > 0) {
    last = l->media.segment[l->media.nsegments - 1].seq;
    if (md->by_time != l->media.by_time) {
      anew = 1;
    } else if (newest->seq < last && !anew) {
      if (!nip_went_back(n, l, newest)) {
        l->back = newest->seq;
        return;
      }
      anew = 1;
    }
    jumped = !md->by_time && md->segment[0].seq > last + 1;
    l->news += newest->seq > last;
  }
  l->back = -1;
  l->media = *md;
  if (k == 0)
    n->fmp4 = nip_fmp4(md);
  if (anew && by && n->started) {
    nip_anew(n);
  } else if ((anew || jumped) && !by) {
    l->mapped = 0;
    l->shift = 0;
  }
  /* (the service waits for its variant, whose playlist stands still, and
   * nothing says how this one counts: it begins anew with what is here) */
  if (k > 1 && n->started && !l->mapped && l->news >= NIP_NEWS && n->trk[0].list.news == 0)
    nip_anew(n);
  if (t == NULL)
    return;
  /* (encrypted: no key is to be had here - nothing is made of it) */
  if (newest->encrypted != l->encrypted) {
    l->encrypted = newest->encrypted;
    if (l->encrypted)
      nip_log(n, 4, "nip: %s%s is encrypted (%s): nothing is made of it", k ? "the sound of " : "",
              n->name[0] ? n->name : "the service",
              strchr(l->url, '#') ? "ContentProtection" : "EXT-X-KEY");
    else
      nip_log(n, 4, "nip: %s%s is not encrypted any more", k ? "the sound of " : "",
              n->name[0] ? n->name : "the service");
    flute_ask_again(n->flute);
  }
  if (md->map[0] != '\0' && strcmp(md->map, t->init_url)) {
    nip_copy(t->init_url, sizeof(t->init_url), md->map);
    t->have_init = 0;
    t->init_sum = 0;
    t->init_next = 0;
    flute_ask_again(n->flute);
  }
}

/* whether the manifest names the playlist */
static int
nip_names_it ( const nip_master_t *m, const char *url )
{
  int k;

  for (k = 0; k < m->master.nvariants; k++)
    if (nip_same(m->master.variant[k].url, url))
      return 1;
  for (k = 0; k < m->master.naudios; k++)
    if (nip_same(m->master.audio[k].url, url))
      return 1;
  return 0;
}

/* ... and whether any manifest does */
static int
nip_in_master ( const nip_t *n, const char *url )
{
  int i;

  for (i = 0; i < n->nmasters; i++)
    if (nip_names_it(&n->masters[i], url))
      return 1;
  return 0;
}

/* A media playlist came in a session: notes what its segments are, and that it
 * went on. When there is no room for another one, one that no manifest names
 * makes room: a sender may go on giving its playlists new names. */
static void
nip_seen_note ( nip_t *n, nip_session_t *s, const char *location, const hls_media_t *md, int dash )
{
  const hls_segment_t *newest = &md->segment[md->nsegments - 1];
  const int own = nip_same(location, n->trk[0].list.url);
  nip_seen_t *sn = NULL;
  int i;
  int k;

  for (i = 0; i < s->nmedia && sn == NULL; i++)
    if (nip_same(s->media[i].url, location))
      sn = &s->media[i];
  if (sn == NULL) {
    if (dash ? s->ndash < DASH_REPS : s->nmedia - s->ndash < NIP_SESSION_MEDIA) {
      sn = &s->media[s->nmedia++];
      s->ndash += dash;
    }
    for (i = 0; i < s->nmedia && sn == NULL; i++)
      if (s->media[i].dash == dash && !nip_in_master(n, s->media[i].url) &&
          !nip_same(s->media[i].url, n->trk[0].list.url))
        sn = &s->media[i];
    if (sn == NULL)
      return;
    memset(sn, 0, sizeof(*sn));
    nip_copy(sn->url, sizeof(sn->url), location);
    sn->dash = (uint8_t)dash;
    sn->last = -1;
  }
  sn->fmp4 = (uint8_t)nip_fmp4(md);
  sn->packed = (uint8_t)nip_packed(md);
  sn->encrypted = newest->encrypted != 0;
  if (sn->last == newest->seq)
    return;
  sn->last = newest->seq;
  sn->went++;
  for (i = 0; own && i < n->nsessions; i++)
    for (k = 0; k < n->sessions[i].nmedia; k++)
      n->sessions[i].media[k].went = 0;
}

/* A playlist came that belongs to the presentation of the service, but to a
 * variant or a rendition that is not taken. Those of its segments that wait
 * only lie beside the ones that are taken, and are not needed. (The same
 * presentation in the other kind, HLS or DASH, names the very segments the
 * service waits for, and earlier. A playlist that shares a segment with one of
 * the service may share all of them.) */
static void
nip_not_needed ( nip_t *n, const char *location, const hls_media_t *md )
{
  int i;
  int j;
  int k;

  if (n->master < 0 || !nip_names_it(&n->masters[n->master], location))
    return;
  for (k = 0; k < 2; k++)
    if (n->trk[k].list.url[0] != '\0' && n->trk[k].list.media.nsegments == 0)
      return;
  for (i = 0; i < md->nsegments; i++)
    if (nip_named(n, md->segment[i].url))
      return;
  for (i = 0; i < md->nsegments; i++)
    if ((j = nip_pending_find(n, md->segment[i].url)) >= 0)
      nip_pending_done(n, j);
}

/* a media playlist of a session (location; md what it lists) - or the
 * segments a representation of DASH has so far, as such a list: with
 * segments it tells what its session carries; a run takes it for the
 * rendition or the variant it is of. anew: its numbers are known to have
 * begun anew */
static void
nip_media ( nip_t *n, nip_session_t *s, const char *location, const hls_media_t *md, int dash, int anew )
{
  int ours = 0;
  int k;

  if (md->nsegments > 0)
    nip_seen_note(n, s, location, md, dash);
  if (n->port == 0)
    return;
  nip_choose(n);
  for (k = 0; k < 2 + n->nalt; k++)
    if (nip_same(location, nip_list(n, k)->url)) {
      nip_edition(n, k, md, anew);
      ours = 1;
    }
  if (ours)
    nip_emit(n);
  else
    nip_not_needed(n, location, md);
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
  m->since = NIP_NOW(n);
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
      nip_copy(a->codecs, sizeof(a->codecs), r->codecs);
      a->dflt = r->main;
      audios++;
    }
  }
  for (i = 0; audios > 0 && i < hm->nvariants; i++)
    nip_copy(hm->variant[i].audio, sizeof(hm->variant[i].audio), "audio");
  if (n->port != 0)
    nip_choose(n);
}

/* Remember a segment that is older than the list: one that leaves the list
 * at its front, or one that came too late to get into it. */
static void
nip_rep_past_add ( nip_rep_t *rp, int64_t seq, const nip_id_t *file )
{
  struct nip_rep_past *pa = &rp->past[rp->pastpos];

  pa->seq = seq;
  pa->file = *file;
  rp->pastpos = (rp->pastpos + 1) % NIP_REP_PAST;
  if (rp->npast < NIP_REP_PAST)
    rp->npast++;
}

/* The file of a segment older than the list, or NULL when the segment is
 * not remembered. */
static nip_id_t *
nip_rep_past_find ( nip_rep_t *rp, int64_t seq )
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
nip_rep_late ( const nip_rep_t *rp, const flute_file_t *f, int64_t seq )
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
nip_rep_back ( const nip_t *n, nip_rep_t *rp, const flute_file_t *f, int64_t seq, int64_t step )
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

/* The numbers of the presentation began anew, and are at seq now: what its
 * representations (all of them: one packager makes them) have from there
 * on is of the time before. The next segment of each one is passed on
 * as the first one after that. */
static void
nip_rep_trim ( nip_master_t *m, int64_t seq )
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
    rp->anew = 1;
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
  nip_id_t *past = NULL;
  nip_id_t id;
  char url[HLS_URL];
  uint64_t num;
  int64_t seq;
  int64_t step;
  int anew = 0;
  int i;
  int k;
  int j;

  nip_id_of(&id, f);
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
        step = dash_ms(r) ? dash_ms(r) * INT64_C(1500) : 10000000;
      }
      seq = (int64_t)(num & (uint64_t)HLS_NUMBER);
      if (md->by_time != r->by_time) {          /* (the MPD names them another way now) */
        md->nsegments = 0;
        md->by_time = r->by_time;
        rp->npast = rp->pastpos = 0;
      }
      for (j = 0; j < md->nsegments && md->segment[j].seq != seq; j++)
        ;
      if (j < md->nsegments) {
        if (nip_id_same(&rp->file[j], &id) != 0) {
          rp->file[j] = id;
          return;                               /* (told before: a table lists it again) */
        }
        anew = 1;
        md->nsegments = j;                      /* (it comes in there again) */
      } else if (md->nsegments > 0 && seq < md->segment[md->nsegments - 1].seq) {
        past = nip_rep_past_find(rp, seq);
        if (past != NULL && nip_id_same(past, &id) == 1) {
          *past = id;
          return;                               /* (older than the list, and a table lists it again) */
        }
        if (past != NULL && nip_id_same(past, &id) == 0) {
          anew = 1;
        } else if (!nip_rep_late(rp, f, seq)) {
          /* (far behind what it has, or the numbers go on from there) */
          anew = seq + 2 * HLS_SEGMENTS * step < md->segment[0].seq || nip_rep_back(n, rp, f, seq, step);
        }
      } else {
        rp->nback = 0;
      }
      if (anew) {
        nip_rep_trim(m, seq + step / 2);
        past = NULL;
      }
      if (md->nsegments == HLS_SEGMENTS) {
        if (seq < md->segment[0].seq) {
          if (past != NULL)
            *past = id;
          else
            nip_rep_past_add(rp, seq, &id);
          return;
        }
        nip_rep_past_add(rp, md->segment[0].seq, &rp->file[0]);
        memmove(&md->segment[0], &md->segment[1], (HLS_SEGMENTS - 1) * sizeof(md->segment[0]));
        memmove(&rp->file[0], &rp->file[1], (HLS_SEGMENTS - 1) * sizeof(rp->file[0]));
        md->nsegments--;
      }
      for (j = md->nsegments; j > 0 && md->segment[j - 1].seq > seq; j--) {
        md->segment[j] = md->segment[j - 1];
        rp->file[j] = rp->file[j - 1];
      }
      nip_copy(md->segment[j].url, sizeof(md->segment[j].url), f->location);
      md->segment[j].seq = seq;
      md->segment[j].ms = dash_ms(r);
      rp->file[j] = id;
      md->nsegments++;
      nip_copy(md->map, sizeof(md->map), r->init);
      /* (an MPD says this for all of its segments) */
      for (j = 0; j < md->nsegments; j++)
        md->segment[j].encrypted = m->dash->encrypted;
      if ((s = nip_session(n, f->group, f->port, 1)) == NULL)
        return;
      anew = rp->anew;
      rp->anew = 0;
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
    m->since = NIP_NOW(n);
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

/* An initialisation segment: that of the variant (k 0) or of its audio
 * rendition (k 1). That of a variant may have two tracks, the picture and the
 * sound; the sound counts if the variant has no rendition of its own for it.
 * If it has no picture that is known, the service is the sound alone. What is
 * not known is remembered for the playlist: another rendition may be better,
 * or another variant as long as the service has not started. */
static void
nip_init_read ( nip_t *n, int k, const char *location, const uint8_t *d, size_t len )
{
  const char *name = n->name[0] ? n->name : "service";
  mp4_track_t t[2];
  const int has = mp4_init(d, len, t);
  const int own = n->trk[1].list.url[0] != '\0';
  int rank;

  if (k == 1) {
    nip_track_is(&n->trk[1], &t[1]);
    mp4_track_clear(&t[0]);
    if ((has & MP4_AUDIO) || !nip_unreadable(n, n->trk[1].list.url, 0))
      return;
    nip_sound(n);
    nip_log(n, 4, "nip: %s: nothing known in the initialisation segment %s of its sound: %s", name, location,
            n->trk[1].list.url[0] ? "another rendition is taken" : "there is no other rendition");
    if (n->trk[1].list.url[0] == '\0')
      nip_sound_within(n);
    else
      flute_ask_again(n->flute);
    return;
  }
  if (has & MP4_VIDEO) {
    nip_track_is(&n->trk[0], &t[0]);
    if (own)
      mp4_track_clear(&t[1]);
    else
      nip_track_is(&n->trk[1], &t[1]);
    rank = !own && (has & MP4_AUDIO_UNKNOWN) && !(has & MP4_AUDIO) ? 2 : 3;
  } else {
    nip_track_is(&n->trk[0], &t[1]);
    if (own)
      mp4_track_clear(&t[0]);
    else
      nip_track_is(&n->trk[1], &t[0]);
    rank = !(has & MP4_AUDIO) ? 0 : (has & MP4_VIDEO_UNKNOWN) ? 1 : 3;
  }
  if (!nip_unreadable(n, n->trk[0].list.url, rank))
    return;
  if (rank == 0)
    nip_log(n, 4, "nip: %s: nothing known in the initialisation segment %s", name, location);
  else if (rank == 1)
    nip_log(n, 4, "nip: %s: its picture is of a kind that is not known: the sound goes out alone", name);
  else if (rank == 2)
    nip_log(n, 4, "nip: %s: its sound is of a kind that is not known: the picture goes out alone", name);
  if (rank < 3 && !n->started)
    nip_choose(n);
}

/* A segment came whole: it waits for its turn. One that went out, or
 * that waits already, may come again as another object. Another file with the
 * name of one that waits takes its place. */
static void
nip_segment ( nip_t *n, const flute_file_t *f, const uint8_t *data, size_t len )
{
  nip_done_t *done = nip_done(n, f->location);
  const uint32_t sum = nip_sum(data, len);
  nip_pending_t *p;
  nip_id_t id;
  size_t held = 0;
  int j;

  nip_id_of(&id, f);
  if (done != NULL && done->sum == sum) {
    done->id = id;
    return;
  }
  if ((j = nip_pending_find(n, f->location)) >= 0) {
    if (n->pending[j].sum == sum) {
      n->pending[j].id = id;
      return;
    }
    nip_pending_drop(n, j);
  }
  /* (the segments that wait are limited in number and in bytes: one that no
   * playlist has goes first, else the one that came first) */
  for (j = 0; j < n->npending; j++)
    held += n->pending[j].len;
  while (n->npending > 0 && (n->npending == NIP_PENDING || held + len > NIP_PENDING_BYTES)) {
    for (j = 0; j < n->npending && nip_turn(n, j) > 0; j++)
      ;
    if (j == n->npending)
      j = 0;
    held -= n->pending[j].len;
    nip_pending_drop(n, j);
  }
  p = &n->pending[n->npending];
  if ((p->data = malloc(len ? len : 1)) == NULL)
    return;
  memcpy(p->data, data, len);
  p->len = len;
  p->since = NIP_NOW(n);
  p->id = id;
  p->sum = sum;
  p->again = done != NULL;
  nip_copy(p->url, sizeof(p->url), f->location);
  n->npending++;
  nip_emit(n);
}

static void
nip_file ( void *opaque, const flute_file_t *f, const uint8_t *data, size_t len )
{
  nip_t *n = opaque;
  nip_track_t *t;
  uint32_t sum;
  int k;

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
    nip_segment(n, f, data, len);
    break;
  case NIP_F_INIT:
    /* (both streams of the service may have the same one) */
    sum = nip_sum(data, len);
    for (k = 0; k < 2; k++) {
      t = &n->trk[k];
      if (!nip_same(t->init_url, f->location))
        continue;
      nip_id_of(&t->init_id, f);
      t->init_next = 0;
      if (t->init_sum == sum)
        continue;
      t->init_sum = sum;
      nip_init_read(n, k, f->location, data, len);
    }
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
  nip_guide_doc_t *doc = NULL;
  int i;

  for (i = 0; i < n->ndocs && doc == NULL; i++)
    if (nip_same(n->doc[i].file, f->location) && (n->doc[i].length == f->length || n->doc[i].length == 0) &&
        !strncmp(n->doc[i].md5, f->md5, sizeof(n->doc[i].md5) - 1))
      doc = &n->doc[i];
  if (doc == NULL || doc->former)
    return 1;                   /* no longer a document of the guide, or an old edition */
  if (f->length > NIP_STORE_FILE) {
    nip_guide_more(n, "bytes");
    return 1;
  }
  doc->length = f->length;
  doc->listed = NIP_NOW(n);
  if (nip_store_piece(doc->file, doc->md5, f->length, f->symbol, offset, data, len) != 1) {
    /* (how far it is, for the log: a round of its carousel takes long) */
    if ((++doc->pieces & 0x3f) == 0) {
      const int tenth = nip_store_have(doc->file, doc->md5, f->length) / 100;
      if (tenth > doc->told) {
        doc->told = tenth;
        nip_log(n, 7, "nip: %d %% of the guide %s", tenth * 10, nip_tail(doc->file));
      }
    }
    return 0;
  }
  doc->whole = 1;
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
  nip_list_set(&n->trk[0].list, "");
  nip_list_set(&n->trk[1].list, "");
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

  if (n == NULL)
    return;
  flute_destroy(n->flute);
  for (i = 0; i < n->npending; i++)
    free(n->pending[i].data);
  mp4_track_clear(&n->trk[0].mp4);
  mp4_track_clear(&n->trk[1].mp4);
  for (i = 0; i < n->ndocs; i++)
    nip_guide_clear(&n->doc[i].guide);
  free(n->doc);
  nip_eit_clear(&n->eit);
  free(n->logo);
  free(n->notes);
  free(n->descs);
  free(n->alt);
  for (i = 0; i < n->nmasters; i++)
    nip_master_clear(&n->masters[i]);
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
