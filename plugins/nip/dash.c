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

#include "dash.h"
#include "niputil.h"
#include "nipxml.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* what of a SegmentTemplate is said at a level: a level below takes what an
 * upper one says and says some of it anew (ISO/IEC 23009-1 5.3.9.1) */
typedef struct dash_tmpl {
  char     media[HLS_URL];
  char     init[HLS_URL];
  uint32_t timescale;
  uint64_t duration;
  uint64_t first_d;
} dash_tmpl_t;

int
dash_is_mpd ( const char *txt, size_t n )
{
  size_t i;

  /* the root element, behind the declaration and comments: "<MPD" or with
   * a prefix ("<mpd:MPD") */
  for (i = 0; i + 4 <= n && i < 4096; i++) {
    if (txt[i] != '<')
      continue;
    if (i + 4 <= n && !strncmp(txt + i, "<MPD", 4) && (i + 4 == n || !isalnum((unsigned char)txt[i + 4])))
      return 1;
    if (txt[i + 1] != '?' && txt[i + 1] != '!') {
      /* the first element: with a prefix, its name behind the ':' */
      size_t j = i + 1;
      while (j < n && (isalnum((unsigned char)txt[j]) || txt[j] == '-' || txt[j] == '_'))
        j++;
      return j + 4 <= n && txt[j] == ':' && !strncmp(txt + j + 1, "MPD", 3) &&
             (j + 4 == n || !isalnum((unsigned char)txt[j + 4]));
    }
  }
  return 0;
}

/* what is in s before the first element of the name (its head: what an
 * element says of itself before its children of that kind), s whole when
 * there is none */
static xml_span_t
dash_head ( xml_span_t s, const char *name )
{
  xml_span_t c = s;
  xml_span_t tag;
  xml_span_t body;

  if (xml_next(&c, name, &tag, &body))
    s.end = tag.p;
  return s;
}

/* the BaseURL of a level (in its head) resolved against the base of the level above */
static void
dash_base ( xml_span_t head, char *base, size_t len )
{
  char v[HLS_URL];
  char out[HLS_URL];

  if (!xml_child_text(head, "BaseURL", v, sizeof(v)) || v[0] == '\0')
    return;
  hls_resolve(base, v, out, sizeof(out));
  nip_copy(base, len, out);
}

static uint64_t
dash_u64 ( xml_span_t tag, const char *name, uint64_t dflt )
{
  char v[32];

  return xml_attr(tag, name, v, sizeof(v)) && v[0] ? strtoull(v, NULL, 10) : dflt;
}

/* the SegmentTemplate in the head of a level, over what the level above said */
static void
dash_tmpl ( xml_span_t head, dash_tmpl_t *t )
{
  xml_span_t c = head;
  xml_span_t tag;
  xml_span_t body;
  xml_span_t s;
  char v[HLS_URL];

  if (!xml_next(&c, "SegmentTemplate", &tag, &body))
    return;
  if (xml_attr(tag, "media", v, sizeof(v)))
    nip_copy(t->media, sizeof(t->media), v);
  if (xml_attr(tag, "initialization", v, sizeof(v)))
    nip_copy(t->init, sizeof(t->init), v);
  t->timescale = (uint32_t)dash_u64(tag, "timescale", t->timescale);
  t->duration = dash_u64(tag, "duration", t->duration);
  c = body;
  if (xml_next(&c, "S", &s, &body))
    t->first_d = dash_u64(s, "d", t->first_d);
}

/* a template with the identifiers of the representation filled in;
 * $Number$ and $Time$ (with a format or not) stay */
static void
dash_fill ( const char *tmpl, const dash_rep_t *r, char *out, size_t len )
{
  const char *p = tmpl;
  const char *e;
  char v[32];
  size_t n;

  out[0] = '\0';
  while (*p) {
    if (*p != '$' || (e = strchr(p + 1, '$')) == NULL) {
      n = strlen(out);
      if (n + 1 < len) {
        out[n] = *p;
        out[n + 1] = '\0';
      }
      p++;
      continue;
    }
    n = (size_t)(e - p - 1);
    if (n == 0) {                                           /* "$$" is a '$' */
      nip_cat(out, len, "$");
    } else if (n == 16 && !strncmp(p + 1, "RepresentationID", 16)) {
      nip_cat(out, len, r->id);
    } else if (!strncmp(p + 1, "Bandwidth", 9)) {
      snprintf(v, sizeof(v), "%u", r->bandwidth);
      nip_cat(out, len, v);
    } else {
      /* $Number$, $Time$ and what this reader does not know: as they are */
      size_t have = strlen(out);
      nip_copyn(out + have, len - have, p, n + 2);
    }
    p = e + 1;
  }
}

static int
dash_kind ( const char *content, const char *mime, const char *codecs )
{
  if (!strcmp(content, "video") || !strncmp(mime, "video/", 6))
    return DASH_VIDEO;
  if (!strcmp(content, "audio") || !strncmp(mime, "audio/", 6))
    return DASH_AUDIO;
  if (!strcmp(content, "text") || !strncmp(mime, "text/", 5) ||
      !strncmp(codecs, "stpp", 4) || !strncmp(codecs, "wvtt", 4))
    return DASH_TEXT;
  return DASH_OTHER;
}

void
dash_mpd ( const char *txt, size_t n, const char *url, dash_mpd_t *m )
{
  xml_span_t doc = { txt, txt + n };
  xml_span_t tag;
  xml_span_t mpd;
  xml_span_t period;
  xml_span_t as;
  xml_span_t asbody;
  xml_span_t rep;
  xml_span_t repbody;
  xml_span_t head;
  xml_span_t c;
  dash_tmpl_t ast;
  dash_tmpl_t rt;
  dash_rep_t *r;
  char base[HLS_URL];
  char asbase[HLS_URL];
  char rbase[HLS_URL];
  char content[32];
  char mime[64];
  char lang[16];
  char role[32];
  char v[HLS_URL];
  int main;

  memset(m, 0, sizeof(*m));
  if (!xml_next(&doc, "MPD", &tag, &mpd))
    return;
  c = mpd;
  m->encrypted = xml_next(&c, "ContentProtection", &tag, &as);
  nip_copy(base, sizeof(base), url);
  dash_base(dash_head(mpd, "Period"), base, sizeof(base));
  /* the first period: the one a stream of NIP has (a live presentation) */
  c = mpd;
  if (!xml_next(&c, "Period", &tag, &period))
    return;
  dash_base(dash_head(period, "AdaptationSet"), base, sizeof(base));
  c = period;
  while (xml_next(&c, "AdaptationSet", &tag, &asbody)) {
    content[0] = mime[0] = lang[0] = '\0';
    xml_attr(tag, "contentType", content, sizeof(content));
    xml_attr(tag, "mimeType", mime, sizeof(mime));
    xml_attr(tag, "lang", lang, sizeof(lang));
    head = dash_head(asbody, "Representation");
    main = 0;
    as = head;
    while (xml_next(&as, "Role", &tag, &rep))
      if (xml_attr(tag, "value", role, sizeof(role)) && !strcmp(role, "main"))
        main = 1;
    memset(&ast, 0, sizeof(ast));
    ast.timescale = 1;
    dash_tmpl(head, &ast);
    nip_copy(asbase, sizeof(asbase), base);
    dash_base(head, asbase, sizeof(asbase));
    as = asbody;
    while (m->nreps < DASH_REPS && xml_next(&as, "Representation", &tag, &repbody)) {
      r = &m->rep[m->nreps];
      memset(r, 0, sizeof(*r));
      xml_attr(tag, "id", r->id, sizeof(r->id));
      r->bandwidth = (uint32_t)dash_u64(tag, "bandwidth", 0);
      r->width = (int)dash_u64(tag, "width", 0);
      r->height = (int)dash_u64(tag, "height", 0);
      xml_attr(tag, "codecs", r->codecs, sizeof(r->codecs));
      v[0] = '\0';
      xml_attr(tag, "mimeType", v, sizeof(v));
      r->kind = dash_kind(content, v[0] ? v : mime, r->codecs);
      nip_copy(r->lang, sizeof(r->lang), lang);
      r->main = main;
      rt = ast;
      dash_tmpl(repbody, &rt);
      nip_copy(rbase, sizeof(rbase), asbase);
      dash_base(repbody, rbase, sizeof(rbase));
      if (rt.media[0] == '\0')
        continue;
      r->timescale = rt.timescale ? rt.timescale : 1;
      r->duration = rt.duration;
      r->first_d = rt.first_d;
      dash_fill(rt.media, r, v, sizeof(v));
      hls_resolve(rbase, v, r->media, sizeof(r->media));
      r->by_time = strstr(r->media, "$Time") != NULL;
      if (rt.init[0] != '\0') {
        dash_fill(rt.init, r, v, sizeof(v));
        hls_resolve(rbase, v, r->init, sizeof(r->init));
      }
      m->nreps++;
    }
  }
}

/* an address from its host on (see nip_tail in nip.c) */
static const char *
dash_tail ( const char *url )
{
  const char *p = strstr(url, "://");

  if (p != NULL)
    return p + 3;
  while (*url == '/')
    url++;
  return url;
}

int
dash_match ( const dash_rep_t *r, const char *location, uint64_t *num )
{
  const char *t = dash_tail(r->media);
  const char *l = dash_tail(location);
  const char *var = strstr(t, r->by_time ? "$Time" : "$Number");
  const char *suffix;
  size_t pre;
  size_t ln;
  size_t sl;
  size_t i;

  if (var == NULL || (suffix = strchr(var + 1, '$')) == NULL)
    return 0;
  suffix++;
  pre = (size_t)(var - t);
  ln = strlen(l);
  sl = strlen(suffix);
  if (ln <= pre + sl || strncmp(l, t, pre) || strcmp(l + ln - sl, suffix))
    return 0;
  for (i = pre; i < ln - sl; i++)
    if (!isdigit((unsigned char)l[i]))
      return 0;
  *num = strtoull(l + pre, NULL, 10);
  return 1;
}

uint64_t
dash_us ( const dash_rep_t *r, uint64_t t )
{
  const uint64_t ts = r->timescale ? r->timescale : 1;

  return t / ts * 1000000 + t % ts * 1000000 / ts;
}

uint32_t
dash_ms ( const dash_rep_t *r )
{
  const uint64_t d = r->duration ? r->duration : r->first_d;

  return r->timescale && d ? (uint32_t)(d * 1000 / r->timescale) : 0;
}
