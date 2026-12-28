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
#include "guide.h"
#include "nipxml.h"
#include "niputil.h"
#include "crc32.h"

#include <stdlib.h>
#include <string.h>

#define GUIDE_EVENTS   8192             /* of a service */
#define GUIDE_TITLE    256
#define GUIDE_TEXT     4096

/* **************************************************************************
 * Times
 * *************************************************************************/

static int
iso_num ( const char **p, int digits, int *v )
{
  int i;

  *v = 0;
  for (i = 0; i < digits; i++) {
    if ((*p)[i] < '0' || (*p)[i] > '9')
      return 0;
    *v = *v * 10 + ((*p)[i] - '0');
  }
  *p += digits;
  return 1;
}

/* days since 1970-01-01 of a date of the Gregorian calendar */
static int64_t
iso_days ( int y, int m, int d )
{
  int64_t era;
  int64_t yoe;
  int64_t doy;
  int64_t doe;

  y -= m <= 2;
  era = (y >= 0 ? y : y - 399) / 400;
  yoe = y - era * 400;
  doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

int
nip_iso_time ( const char *s, int64_t *t )
{
  int y;
  int mo;
  int d;
  int h;
  int mi;
  int sec = 0;
  int zh = 0;
  int zm = 0;
  int sign = 0;

  if (!iso_num(&s, 4, &y) || *s++ != '-' || !iso_num(&s, 2, &mo) || *s++ != '-' ||
      !iso_num(&s, 2, &d) || *s++ != 'T' || !iso_num(&s, 2, &h) || *s++ != ':' ||
      !iso_num(&s, 2, &mi))
    return 0;
  if (*s == ':') {
    s++;
    if (!iso_num(&s, 2, &sec))
      return 0;
  }
  if (*s == '.' || *s == ',') {
    s++;
    while (*s >= '0' && *s <= '9')
      s++;
  }
  if (*s == '+' || *s == '-') {
    sign = *s++ == '+' ? 1 : -1;
    if (!iso_num(&s, 2, &zh))
      return 0;
    if (*s == ':')
      s++;
    if (*s && !iso_num(&s, 2, &zm))
      return 0;
  }
  if (y < 1970 || mo < 1 || mo > 12 || d < 1 || d > 31 || h > 24 || mi > 59 || sec > 60)
    return 0;
  *t = iso_days(y, mo, d) * 86400 + h * 3600 + mi * 60 + sec - sign * (zh * 3600 + zm * 60);
  return 1;
}

uint32_t
nip_iso_duration ( const char *s )
{
  uint64_t total = 0;
  uint64_t v;
  int in_time = 0;

  if (*s++ != 'P')
    return 0;
  while (*s) {
    if (*s == 'T') {
      in_time = 1;
      s++;
      continue;
    }
    if (*s < '0' || *s > '9')
      return 0;
    for (v = 0; *s >= '0' && *s <= '9'; s++)
      if (v < 100000000)
        v = v * 10 + (uint64_t)(*s - '0');
    if (*s == '.' || *s == ',')         /* a fraction of the last unit */
      for (s++; *s >= '0' && *s <= '9'; s++)
        ;
    switch (*s++) {
    case 'D': total += v * 86400; break;
    case 'H': total += v * 3600; break;
    case 'M': total += in_time ? v * 60 : 0; break;     /* (months: no schedule event has them) */
    case 'S': total += v; break;
    default:  return 0;
    }
  }
  return total > 0xffffffffu ? 0xffffffffu : (uint32_t)total;
}

/* **************************************************************************
 * The document
 * *************************************************************************/

/* the two letter codes of the languages seen so far as a transport stream
 * names them (ISO 639-2); three letters are taken as they are */
static void
guide_lang ( const char *lang, char out[4] )
{
  static const char *const two[][2] = {
    { "en", "eng" }, { "fr", "fra" }, { "de", "deu" }, { "it", "ita" }, { "es", "spa" },
    { "ar", "ara" }, { "pt", "por" }, { "nl", "nld" }, { "pl", "pol" }, { "tr", "tur" },
  };
  size_t i;

  memcpy(out, "und", 4);
  if (strlen(lang) == 3) {
    memcpy(out, lang, 3);
    return;
  }
  for (i = 0; i < sizeof(two) / sizeof(two[0]); i++)
    if (!strncmp(lang, two[i][0], 2) && (lang[2] == '\0' || lang[2] == '-'))
      memcpy(out, two[i][1], 3);
}

/* blanks at both ends of an id are none of it (it is a URI) */
static void
guide_trim ( char *s )
{
  size_t n = strlen(s);
  size_t i = 0;

  while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\n' || s[n - 1] == '\r'))
    s[--n] = '\0';
  while (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')
    i++;
  if (i)
    memmove(s, s + i, n - i + 1);
}

/* line ends and tabs of a text are blanks in a descriptor */
static char *
guide_dup ( const char *s )
{
  char *d = strdup(s);
  char *p;

  for (p = d; p && *p; p++)
    if ((unsigned char)*p < 0x20)
      *p = ' ';
  return d;
}

typedef struct guide_raw {
  int64_t  start;
  uint32_t duration;
  char    *crid;
} guide_raw_t;

static int
guide_raw_by_crid ( const void *a, const void *b )
{
  return strcmp(((const guide_raw_t *)a)->crid, ((const guide_raw_t *)b)->crid);
}

/* whether it is known what a programme is called */
static int
guide_titled ( const nip_prog_t *p )
{
  int i;

  for (i = 0; i < p->nt; i++)
    if (p->t[i].title != NULL)
      return 1;
  return 0;
}

/* (of two that start together the one with a title comes first) */
static int
guide_ev_by_start ( const void *a, const void *b )
{
  const nip_event_t *x = a;
  const nip_event_t *y = b;
  const int tx = guide_titled(x->prog);
  const int ty = guide_titled(y->prog);

  if (x->start != y->start)
    return x->start < y->start ? -1 : 1;
  if (tx != ty)
    return tx ? -1 : 1;
  return x->prog < y->prog ? -1 : x->prog > y->prog;
}

static int
guide_prog_find ( const nip_prog_t *p, int n, const char *crid )
{
  int lo = 0;
  int hi = n - 1;
  int mid;
  int c;

  while (lo <= hi) {
    mid = (lo + hi) / 2;
    c = strcmp(p[mid].crid, crid);
    if (c == 0)
      return mid;
    if (c < 0)
      lo = mid + 1;
    else
      hi = mid - 1;
  }
  return -1;
}

/* the texts of a programme in a language (made when it has none yet);
 * NULL: more languages than are kept */
static nip_prog_text_t *
guide_prog_lang ( nip_prog_t *p, const char *lang )
{
  char code[4];
  int i;

  guide_lang(lang, code);
  for (i = 0; i < p->nt; i++)
    if (!strcmp(p->t[i].lang, code))
      return &p->t[i];
  if (p->nt == NIP_GUIDE_LANGS)
    return NULL;
  memset(&p->t[p->nt], 0, sizeof(p->t[0]));
  memcpy(p->t[p->nt].lang, code, 4);
  return &p->t[p->nt++];
}

/* a genre of the scheme of DVB for it (urn:dvb:metadata:cs:ContentSubject,
 * "defined in EN 300 468 for the content descriptor"): its term "a.b" is
 * the two nibbles of the descriptor, in decimal; "a" alone is "a.0". 0: of
 * another scheme, or no term of it */
static uint8_t
guide_genre ( const char *href )
{
  static const char scheme[] = "urn:dvb:metadata:cs:ContentSubject:";
  const char *p;
  char *end;
  unsigned long a;
  unsigned long b = 0;

  if (strncmp(href, scheme, sizeof(scheme) - 1))
    return 0;
  /* (behind the year of the scheme) */
  if ((p = strchr(href + sizeof(scheme) - 1, ':')) == NULL || p[1] < '0' || p[1] > '9')
    return 0;
  a = strtoul(p + 1, &end, 10);
  if (*end == '.') {
    if (end[1] < '0' || end[1] > '9')
      return 0;
    b = strtoul(end + 1, &end, 10);
  }
  if (*end != '\0' || a == 0 || a > 15 || b > 15)
    return 0;
  return (uint8_t)((a << 4) | b);
}

/* what a programme is: its titles and synopses in each language it has
 * them in, and its genre. A synopsis said to be short is the brief one, of
 * the others the longest is the text */
static void
guide_prog_fill ( nip_prog_t *p, xml_span_t body )
{
  nip_prog_text_t *t;
  xml_span_t s;
  xml_span_t tag;
  xml_span_t in;
  char lang[16];
  char v[160];
  char *txt;

  if (p->told)
    return;                     /* (described twice: the first counts) */
  if ((txt = malloc(GUIDE_TEXT)) == NULL)
    return;
  p->told = 1;
  s = body;
  while (xml_next(&s, "Title", &tag, &in)) {
    xml_attr(tag, "type", v, sizeof(v));
    xml_attr(tag, "xml:lang", lang, sizeof(lang));
    xml_text(in, txt, GUIDE_TITLE);
    if (txt[0] == '\0' || (t = guide_prog_lang(p, lang)) == NULL)
      continue;
    if (!strcmp(v, "secondary")) {
      if (t->second == NULL)
        t->second = guide_dup(txt);
    } else if (t->title == NULL) {
      t->title = guide_dup(txt);
    }
  }
  s = body;
  while (xml_next(&s, "Synopsis", &tag, &in)) {
    xml_attr(tag, "length", v, sizeof(v));
    xml_attr(tag, "xml:lang", lang, sizeof(lang));
    xml_text(in, txt, GUIDE_TEXT);
    if (txt[0] == '\0' || (t = guide_prog_lang(p, lang)) == NULL)
      continue;
    if (!strcmp(v, "short")) {
      if (t->brief == NULL)
        t->brief = guide_dup(txt);
    } else if (t->text == NULL || strlen(txt) > strlen(t->text)) {
      free(t->text);
      t->text = guide_dup(txt);
    }
  }
  s = body;
  while (p->genre == 0 && xml_next(&s, "Genre", &tag, &in))
    if (xml_attr(tag, "href", v, sizeof(v)))
      p->genre = guide_genre(v);
  free(txt);
}

static void
guide_prog_clear ( nip_prog_t *p )
{
  int i;

  free(p->crid);
  for (i = 0; i < p->nt; i++) {
    free(p->t[i].title);
    free(p->t[i].second);
    free(p->t[i].brief);
    free(p->t[i].text);
  }
}

static size_t
guide_size ( const char *s )
{
  return s != NULL ? strlen(s) + 1 : 0;
}

int
nip_guide_read ( nip_guide_t *g, const char *xml, size_t len, const char *service )
{
  xml_span_t doc = { xml, xml + len };
  xml_span_t table;
  xml_span_t tag;
  xml_span_t sched;
  xml_span_t evs;
  xml_span_t ev;
  xml_span_t ptag;
  xml_span_t pbody;
  guide_raw_t *raw = NULL;
  char ref[256];
  char crid[256];
  char v[64];
  int nraw = 0;
  int cap = 0;
  int i;
  int j;
  int64_t start;

  /* its schedule events */
  if (!xml_next(&doc, "ProgramLocationTable", &tag, &table))
    return 0;
  while (xml_next(&table, "Schedule", &tag, &sched)) {
    xml_attr(tag, "serviceIDRef", ref, sizeof(ref));
    guide_trim(ref);
    if (strcmp(ref, service))
      continue;
    evs = sched;
    while (nraw < GUIDE_EVENTS && xml_next(&evs, "ScheduleEvent", &tag, &ev)) {
      xml_span_t e2 = ev;
      if (!xml_next(&e2, "Program", &ptag, &pbody) || !xml_attr(ptag, "crid", crid, sizeof(crid)))
        continue;
      if (!xml_child_text(ev, "PublishedStartTime", v, sizeof(v)) || !nip_iso_time(v, &start))
        continue;
      if (nraw == cap) {
        guide_raw_t *r = realloc(raw, sizeof(*raw) * (size_t)(cap ? cap * 2 : 256));
        if (r == NULL)
          goto nomem;
        raw = r;
        cap = cap ? cap * 2 : 256;
      }
      xml_child_text(ev, "PublishedDuration", v, sizeof(v));
      raw[nraw].start = start;
      raw[nraw].duration = nip_iso_duration(v);
      if ((raw[nraw].crid = strdup(crid)) == NULL)
        goto nomem;
      nraw++;
    }
  }
  if (nraw == 0) {
    free(raw);
    return 0;
  }

  /* their programmes: each once, in the order of the ids */
  qsort(raw, (size_t)nraw, sizeof(*raw), guide_raw_by_crid);
  g->prog = calloc((size_t)nraw, sizeof(*g->prog));
  g->ev = calloc((size_t)nraw, sizeof(*g->ev));
  if (g->prog == NULL || g->ev == NULL)
    goto nomem;
  for (i = 0; i < nraw; i++) {
    if (g->nprog == 0 || strcmp(raw[i].crid, g->prog[g->nprog - 1].crid))
      g->prog[g->nprog++].crid = raw[i].crid;
    else
      free(raw[i].crid);
    g->ev[i].start = raw[i].start;
    g->ev[i].duration = raw[i].duration;
    g->ev[i].prog = &g->prog[g->nprog - 1];
  }
  g->nev = nraw;
  free(raw);

  /* what the programmes are */
  doc.p = xml;
  doc.end = xml + len;
  if (xml_next(&doc, "ProgramInformationTable", &tag, &table))
    while (xml_next(&table, "ProgramInformation", &ptag, &pbody)) {
      if (!xml_attr(ptag, "programId", crid, sizeof(crid)))
        continue;
      if ((i = guide_prog_find(g->prog, g->nprog, crid)) >= 0)
        guide_prog_fill(&g->prog[i], pbody);
    }

  /* in the order of their start; of two with the same start (told twice)
   * the first one counts */
  qsort(g->ev, (size_t)g->nev, sizeof(*g->ev), guide_ev_by_start);
  for (i = 1, j = 1; i < g->nev; i++)
    if (g->ev[i].start != g->ev[j - 1].start)
      g->ev[j++] = g->ev[i];
  g->nev = j;
  g->bytes = (size_t)nraw * (sizeof(*g->ev) + sizeof(*g->prog));
  for (i = 0; i < g->nprog; i++) {
    const nip_prog_t *p = &g->prog[i];
    g->bytes += guide_size(p->crid);
    for (j = 0; j < p->nt; j++)
      g->bytes += guide_size(p->t[j].title) + guide_size(p->t[j].second) +
                  guide_size(p->t[j].brief) + guide_size(p->t[j].text);
  }
  return g->nev;

nomem:
  for (i = 0; i < nraw; i++)
    free(raw[i].crid);
  free(raw);
  nip_guide_clear(g);
  return -1;
}

void
nip_guide_clear ( nip_guide_t *g )
{
  int i;

  for (i = 0; i < g->nprog; i++)
    guide_prog_clear(&g->prog[i]);
  free(g->prog);
  free(g->ev);
  memset(g, 0, sizeof(*g));
}

/* **************************************************************************
 * All documents
 * *************************************************************************/

int
nip_schedule_add ( nip_schedule_t *s, const nip_guide_t *g, int64_t today )
{
  nip_event_t *ev;
  const nip_event_t *e;
  int64_t before = INT64_MIN;   /* of the events in s: the start of the last one that starts no later ... */
  int64_t until = INT64_MIN;    /* ... and the latest end of those up to it */
  int64_t end;
  int n = 0;
  int i = 0;
  int j;

  if (g->nev == 0)
    return 1;
  if ((ev = malloc(sizeof(*ev) * ((size_t)s->nev + (size_t)g->nev))) == NULL)
    return 0;
  for (j = 0; j < g->nev; j++) {
    e = &g->ev[j];
    end = e->start + (int64_t)e->duration;
    if (end <= today * 86400)
      continue;
    if (!guide_titled(e->prog)) {
      s->untold++;
      continue;
    }
    for (; i < s->nev && s->ev[i].start <= e->start; i++) {
      before = s->ev[i].start;
      if (before + (int64_t)s->ev[i].duration > until)
        until = before + (int64_t)s->ev[i].duration;
      ev[n++] = s->ev[i];
    }
    if (before != e->start && until <= e->start && (i == s->nev || s->ev[i].start >= end))
      ev[n++] = *e;
  }
  for (; i < s->nev; i++)
    ev[n++] = s->ev[i];
  free(s->ev);
  s->ev = ev;
  s->nev = n;
  return 1;
}

void
nip_schedule_clear ( nip_schedule_t *s )
{
  free(s->ev);
  memset(s, 0, sizeof(*s));
}

/* **************************************************************************
 * The sections
 * *************************************************************************/

#define EIT_SECTION    4096             /* a section at most */
#define EIT_EVENTS     (EIT_SECTION - 14 - 4)
#define EIT_TABLES     16               /* 0x50 ... 0x5f, four days each */
#define EIT_EVENT_MAX  3600             /* an event with all its descriptors */
#define EIT_TEXT       1500             /* of the text in a language */

/* a section while it is filled */
typedef struct eit_sec {
  uint8_t  table;
  uint8_t  number;
  uint8_t *ev;
  size_t   evlen;
} eit_sec_t;

static uint8_t
eit_bcd ( unsigned v )
{
  return (uint8_t)(((v / 10) << 4) | (v % 10));
}

/* a text in UTF-8 (the table 0x15 of EN 300 468) of max bytes at most with
 * the byte that says so, cut at a character; *used: the bytes of s taken */
static size_t
eit_text ( uint8_t *d, const char *s, size_t max, size_t *used )
{
  const size_t all = strlen(s);
  size_t n = all;

  *used = 0;
  if (max < 2 || all == 0)
    return 0;
  if (n > max - 1) {
    n = max - 1;
    while (n > 0 && ((unsigned char)s[n] & 0xc0) == 0x80)
      n--;
  }
  if (n == 0)
    return 0;
  d[0] = 0x15;
  memcpy(d + 1, s, n);
  *used = n;
  return n + 1;
}

/* a long text as extended event descriptors of a language: pieces of 248
 * bytes at most, each cut at a character, max bytes of the text at most.
 * Returns the bytes written */
static size_t
eit_long ( uint8_t *d, const char *lang, const char *s, size_t max )
{
  const size_t all = strlen(s);
  size_t start[16];
  size_t end[16];
  size_t pos = 0;
  size_t take;
  size_t n = 0;
  int count = 0;
  int i;

  if (max > all)
    max = all;
  while (count < 16 && pos < max) {
    take = max - pos > 248 ? 248 : max - pos;
    /* (not in the middle of a character) */
    while (take > 0 && pos + take < all && ((unsigned char)s[pos + take] & 0xc0) == 0x80)
      take--;
    if (take == 0)
      break;
    start[count] = pos;
    end[count] = pos + take;
    pos += take;
    count++;
  }
  for (i = 0; i < count; i++) {
    const size_t l = end[i] - start[i];
    d[n] = 0x4e;
    d[n + 1] = (uint8_t)(7 + l);
    d[n + 2] = (uint8_t)((i << 4) | (count - 1));
    memcpy(d + n + 3, lang, 3);
    d[n + 6] = 0;               /* no items */
    d[n + 7] = (uint8_t)(1 + l);
    d[n + 8] = 0x15;
    memcpy(d + n + 9, s + start[i], l);
    n += 9 + l;
  }
  return n;
}

/* an event as the loop of a section has it: for each language of its
 * programme a short event descriptor - its title, and its secondary title
 * or else its brief synopsis - and the text as extended event descriptors;
 * its genre. brief: without the texts. Returns its length, 0 for an event
 * without a title in any language */
static size_t
eit_event ( uint8_t *d, const nip_event_t *e, const nip_prog_t *p, uint16_t id, int brief )
{
  const int64_t day = e->start / 86400;
  const unsigned sec = (unsigned)(e->start % 86400);
  const unsigned mjd = (unsigned)(day + 40587);
  unsigned dur = e->duration;
  const nip_prog_text_t *t;
  const char *shorttext;
  size_t n = 12;
  size_t l;
  size_t used;
  size_t at;
  size_t room;
  int titles = 0;
  int texts = 0;
  int i;

  for (i = 0; i < p->nt; i++) {
    titles += p->t[i].title != NULL;
    texts += p->t[i].title != NULL && p->t[i].text != NULL;
  }
  if (titles == 0)
    return 0;
  if (dur > 99 * 3600 + 59 * 60 + 59)
    dur = 99 * 3600 + 59 * 60 + 59;
  d[0] = (uint8_t)(id >> 8);
  d[1] = (uint8_t)id;
  d[2] = (uint8_t)(mjd >> 8);
  d[3] = (uint8_t)mjd;
  d[4] = eit_bcd(sec / 3600);
  d[5] = eit_bcd(sec / 60 % 60);
  d[6] = eit_bcd(sec % 60);
  d[7] = eit_bcd(dur / 3600);
  d[8] = eit_bcd(dur / 60 % 60);
  d[9] = eit_bcd(dur % 60);
  for (i = 0; i < p->nt; i++) {
    t = &p->t[i];
    if (t->title == NULL)
      continue;
    shorttext = t->second ? t->second : t->brief;
    d[n] = 0x4d;
    memcpy(d + n + 2, t->lang, 3);
    at = n + 5;
    l = eit_text(d + at + 1, t->title, 121, &used);
    d[at] = (uint8_t)l;
    at += 1 + l;
    /* (a descriptor holds 255 bytes: the language, two lengths, the name
     * and the text) */
    l = shorttext ? eit_text(d + at + 1, shorttext, 250 - l, &used) : 0;
    d[at] = (uint8_t)l;
    at += 1 + l;
    d[n + 1] = (uint8_t)(at - n - 2);
    n = at;
  }
  if (p->genre) {
    d[n++] = 0x54;
    d[n++] = 2;
    d[n++] = p->genre;
    d[n++] = 0;
  }
  /* the texts share what an event may take, so that it fits a section
   * whatever its languages (each piece of 248 bytes has 9 around it) */
  if (!brief && texts > 0) {
    room = (EIT_EVENT_MAX - n) / (size_t)texts;
    room -= (room / 257 + 1) * 9;
    if (room > EIT_TEXT)
      room = EIT_TEXT;
    for (i = 0; i < p->nt; i++)
      if (p->t[i].title != NULL && p->t[i].text != NULL)
        n += eit_long(d + n, p->t[i].lang, p->t[i].text, room);
  }
  /* (running status not defined, not scrambled) */
  d[10] = (uint8_t)((n - 12) >> 8);
  d[11] = (uint8_t)(n - 12);
  return n;
}

void
nip_eit_clear ( nip_eit_t *e )
{
  int i;

  for (i = 0; i < e->n; i++)
    free(e->sec[i]);
  free(e->sec);
  free(e->len);
  memset(e, 0, sizeof(*e));
}

int
nip_eit_build ( const nip_schedule_t *s, uint16_t sid, uint16_t tsid, uint16_t onid, int64_t today,
                nip_eit_t *e )
{
  eit_sec_t *secs = NULL;
  eit_sec_t *cur;
  eit_sec_t *ns;
  uint8_t *evbuf;
  uint8_t last_in_table[EIT_TABLES];
  uint8_t last_in_seg[EIT_TABLES][32];
  uint32_t crc = 0xffffffffu;
  uint16_t id;
  int prev_id = -1;
  int64_t day0;
  int64_t day;
  int64_t start;
  size_t l;
  unsigned nsec = 0;            /* (counts: not below 0, which a compiler else reckons with) */
  unsigned cap = 0;
  int table = 0;
  int seg = 0;
  int idx = 0;
  int last_table = 0;
  int version;
  int t;
  int sg;
  int i;
  unsigned k;
  int ok = 0;
  const uint32_t sum_before = e->sum;
  const int version_before = e->version;

  nip_eit_clear(e);
  e->sum = sum_before;
  e->version = version_before;
  e->untold = s->untold;
  if (s->nev == 0)
    return 1;
  if ((evbuf = malloc(EIT_EVENT_MAX + 4096)) == NULL)
    return 0;
  /* (the first segment is the first three hours of today, UTC: where an
   * event is goes with the day - it is part of what the version is of) */
  day0 = today;
  crc = decap_crc32_mpeg(crc, (const uint8_t *)&day0, sizeof(day0));

#define EIT_OPEN()                                                                      \
  do {                                                                                  \
    if (nsec == cap) {                                                                  \
      if ((ns = realloc(secs, sizeof(*secs) * (size_t)(cap ? cap * 2 : 64))) == NULL)   \
        goto done;                                                                      \
      secs = ns;                                                                        \
      cap = cap ? cap * 2 : 64;                                                         \
    }                                                                                   \
    cur = &secs[nsec];                                                                  \
    cur->table = (uint8_t)table;                                                        \
    cur->number = (uint8_t)(seg * 8 + idx);                                             \
    cur->evlen = 0;                                                                     \
    if ((cur->ev = malloc(EIT_EVENTS)) == NULL)                                         \
      goto done;                                                                        \
    nsec++;                                                                             \
  } while (0)

  /* every three hours from today on have a segment of eight sections; one
   * without events has an empty section */
  EIT_OPEN();
  for (i = 0; i < s->nev; i++) {
    const nip_event_t *ev = &s->ev[i];
    /* (one that ended before today is past; one that began before and
     * goes on is in the first segment) */
    if (ev->start + (int64_t)ev->duration <= day0 * 86400)
      continue;
    start = ev->start < day0 * 86400 ? day0 * 86400 : ev->start;
    day = start / 86400 - day0;
    if (day >= EIT_TABLES * 4) {
      e->dropped += s->nev - i;
      break;
    }
    t = (int)(day / 4);
    sg = (int)(day % 4) * 8 + (int)(start % 86400 / 10800);
    while (table < t || (table == t && seg < sg)) {
      if (++seg == 32) {
        seg = 0;
        table++;
      }
      idx = 0;
      EIT_OPEN();
    }
    /* (the id: the minute it starts in, which stays when the guide is sent
     * anew; two of a service do not start in one) */
    id = (uint16_t)(ev->start / 60);
    if (id == prev_id)
      id++;
    l = eit_event(evbuf, ev, ev->prog, id, 0);
    if (l == 0) {
      /* (an event the guide says nothing of but its time is left out) */
      e->untold++;
      continue;
    }
    prev_id = id;
    if (cur->evlen + l > EIT_EVENTS) {
      if (idx < 7) {
        idx++;
        EIT_OPEN();
      } else {
        /* the last section of its three hours: without the long text, or
         * not at all */
        l = eit_event(evbuf, ev, ev->prog, id, 1);
        if (cur->evlen + l > EIT_EVENTS) {
          e->dropped++;
          continue;
        }
      }
    }
    memcpy(cur->ev + cur->evlen, evbuf, l);
    cur->evlen += l;
    crc = decap_crc32_mpeg(crc, evbuf, l);
    e->events++;
  }
#undef EIT_OPEN

  /* what a section says of the others */
  memset(last_in_table, 0, sizeof(last_in_table));
  memset(last_in_seg, 0, sizeof(last_in_seg));
  for (k = 0; k < nsec; k++) {
    cur = &secs[k];
    if (cur->number > last_in_table[cur->table])
      last_in_table[cur->table] = cur->number;
    if (cur->number > last_in_seg[cur->table][cur->number / 8])
      last_in_seg[cur->table][cur->number / 8] = cur->number;
    if (cur->table > last_table)
      last_table = cur->table;
  }
  /* (the version: a guide that did not change keeps it, one that changed
   * has the next one) */
  if (crc != e->sum) {
    e->sum = crc;
    e->version = (e->version + 1) & 0x1f;
  }
  version = e->version;
  if ((e->sec = calloc(nsec, sizeof(*e->sec))) == NULL ||
      (e->len = calloc(nsec, sizeof(*e->len))) == NULL)
    goto done;
  for (k = 0; k < nsec; k++) {
    uint8_t *s;
    size_t n;
    uint32_t c;

    cur = &secs[k];
    n = 14 + cur->evlen;
    if ((s = malloc(n + 4)) == NULL)
      goto done;
    s[0] = (uint8_t)(0x50 + cur->table);
    s[1] = (uint8_t)(0xf0 | ((n + 4 - 3) >> 8));
    s[2] = (uint8_t)(n + 4 - 3);
    s[3] = (uint8_t)(sid >> 8);
    s[4] = (uint8_t)sid;
    s[5] = (uint8_t)(0xc1 | (version << 1));
    s[6] = cur->number;
    s[7] = last_in_table[cur->table];
    s[8] = (uint8_t)(tsid >> 8);
    s[9] = (uint8_t)tsid;
    s[10] = (uint8_t)(onid >> 8);
    s[11] = (uint8_t)onid;
    s[12] = last_in_seg[cur->table][cur->number / 8];
    s[13] = (uint8_t)(0x50 + last_table);
    memcpy(s + 14, cur->ev, cur->evlen);
    c = decap_crc32_mpeg(0xffffffffu, s, n);
    s[n] = (uint8_t)(c >> 24);
    s[n + 1] = (uint8_t)(c >> 16);
    s[n + 2] = (uint8_t)(c >> 8);
    s[n + 3] = (uint8_t)c;
    e->sec[e->n] = s;
    e->len[e->n] = n + 4;
    e->n++;
  }
  ok = 1;

done:
  for (k = 0; k < nsec; k++)
    free(secs[k].ev);
  free(secs);
  free(evbuf);
  if (!ok) {
    nip_eit_clear(e);
    e->sum = sum_before;
    e->version = version_before;
  }
  return ok;
}
