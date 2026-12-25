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

#include "hls.h"
#include "niputil.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void
hls_resolve ( const char *base, const char *ref, char *out, size_t len )
{
  const char *p;
  const char *root;
  size_t n;

  if (strstr(ref, "://") != NULL) {
    nip_copy(out, len, ref);
    return;
  }
  /* the root of the base: behind its host */
  root = strstr(base, "://");
  root = root ? strchr(root + 3, '/') : NULL;
  if (ref[0] == '/') {
    nip_copyn(out, len, base, root ? (size_t)(root - base) : strlen(base));
    nip_cat(out, len, ref);
    return;
  }
  /* beside the base: up to its last '/' (the query of the base is no part
   * of its path) */
  p = strchr(base, '?');
  n = p ? (size_t)(p - base) : strlen(base);
  while (n > 0 && base[n - 1] != '/')
    n--;
  if (root == NULL || n < (size_t)(root - base) + 1) {
    nip_copy(out, len, base);
    nip_cat(out, len, "/");
    nip_cat(out, len, ref);
    return;
  }
  /* "../" steps of the reference go up from there */
  while (!strncmp(ref, "../", 3) && n > (size_t)(root - base) + 1) {
    ref += 3;
    n--;
    while (n > 0 && base[n - 1] != '/')
      n--;
  }
  while (!strncmp(ref, "./", 2))
    ref += 2;
  nip_copyn(out, len, base, n);
  nip_cat(out, len, ref);
}

/* the next line of the text (without its end, blanks at its end dropped)
 * into buf; 0 at the end */
static int
hls_line ( const char **p, const char *end, char *buf, size_t len )
{
  const char *q = *p;
  const char *e;
  size_t n;

  if (q >= end)
    return 0;
  e = memchr(q, '\n', (size_t)(end - q));
  if (e == NULL)
    e = end;
  *p = e < end ? e + 1 : end;
  n = (size_t)(e - q);
  while (n > 0 && (q[n - 1] == '\r' || q[n - 1] == ' ' || q[n - 1] == '\t'))
    n--;
  if (n >= len)
    n = len - 1;
  memcpy(buf, q, n);
  buf[n] = '\0';
  return 1;
}

/* the value of an attribute of a tag line ("NAME=value" or NAME="value",
 * separated by commas) into buf; 1 when it is there */
static int
hls_attr ( const char *line, const char *name, char *buf, size_t len )
{
  const size_t n = strlen(name);
  const char *p = strchr(line, ':');
  const char *e;
  size_t l;

  buf[0] = '\0';
  if (p == NULL)
    return 0;
  p++;
  while (*p) {
    while (*p == ' ' || *p == ',')
      p++;
    e = p;
    while (*e && *e != '=' && *e != ',')
      e++;
    if (*e != '=')
      break;
    if ((size_t)(e - p) == n && !memcmp(p, name, n)) {
      p = e + 1;
      if (*p == '"') {
        p++;
        e = strchr(p, '"');
        if (e == NULL)
          e = p + strlen(p);
      } else {
        e = p;
        while (*e && *e != ',')
          e++;
      }
      l = (size_t)(e - p);
      if (l >= len)
        l = len - 1;
      memcpy(buf, p, l);
      buf[l] = '\0';
      return 1;
    }
    /* over the value of another attribute */
    p = e + 1;
    if (*p == '"') {
      p = strchr(p + 1, '"');
      if (p == NULL)
        break;
      p++;
    } else {
      while (*p && *p != ',')
        p++;
    }
  }
  return 0;
}

int
hls_kind ( const char *txt, size_t n )
{
  const char *p = txt;
  const char *end = txt + n;
  char line[1024];
  int first = 1;

  while (hls_line(&p, end, line, sizeof(line))) {
    if (first) {
      /* (a byte order mark before it is allowed) */
      if (strncmp(line, "#EXTM3U", 7) && strncmp(line, "\xef\xbb\xbf#EXTM3U", 10))
        return 0;
      first = 0;
      continue;
    }
    if (!strncmp(line, "#EXT-X-STREAM-INF", 17))
      return 1;
    if (!strncmp(line, "#EXTINF", 7) || !strncmp(line, "#EXT-X-TARGETDURATION", 21))
      return 2;
  }
  return 0;
}

void
hls_master ( const char *txt, size_t n, const char *url, hls_master_t *m )
{
  const char *p = txt;
  const char *end = txt + n;
  char line[2048];
  char v[HLS_URL];
  hls_variant_t var;
  int have = 0;
  int low;
  int i;
  hls_audio_t *a;

  memset(m, 0, sizeof(*m));
  while (hls_line(&p, end, line, sizeof(line))) {
    if (!strncmp(line, "#EXT-X-MEDIA:", 13)) {
      if (!hls_attr(line, "TYPE", v, sizeof(v)) || strcmp(v, "AUDIO") || m->naudios == HLS_AUDIOS)
        continue;
      a = &m->audio[m->naudios++];
      if (hls_attr(line, "URI", v, sizeof(v)))
        hls_resolve(url, v, a->url, sizeof(a->url));
      hls_attr(line, "GROUP-ID", a->group, sizeof(a->group));
      hls_attr(line, "LANGUAGE", a->lang, sizeof(a->lang));
      a->dflt = hls_attr(line, "DEFAULT", v, sizeof(v)) && !strcmp(v, "YES");
    } else if (!strncmp(line, "#EXT-X-STREAM-INF:", 18)) {
      have = 1;
      memset(&var, 0, sizeof(var));
      if (hls_attr(line, "BANDWIDTH", v, sizeof(v)))
        var.bandwidth = (uint32_t)strtoul(v, NULL, 10);
      if (hls_attr(line, "RESOLUTION", v, sizeof(v)))
        sscanf(v, "%dx%d", &var.width, &var.height);
      hls_attr(line, "AUDIO", var.audio, sizeof(var.audio));
      hls_attr(line, "CODECS", var.codecs, sizeof(var.codecs));
    } else if (line[0] != '#' && line[0] != '\0' && have) {
      /* the address of the variant: the line after its tag */
      hls_resolve(url, line, var.url, sizeof(var.url));
      have = 0;
      if (m->nvariants < HLS_VARIANTS) {
        m->variant[m->nvariants++] = var;
        continue;
      }
      /* (more than there is room for: the one with the lowest rate goes) */
      for (i = 1, low = 0; i < HLS_VARIANTS; i++)
        if (m->variant[i].bandwidth < m->variant[low].bandwidth)
          low = i;
      if (m->variant[low].bandwidth < var.bandwidth)
        m->variant[low] = var;
    }
  }
}

void
hls_media ( const char *txt, size_t n, const char *url, hls_media_t *m )
{
  const char *p = txt;
  const char *end = txt + n;
  char line[2048];
  char v[HLS_URL];
  uint64_t seq = 0;
  uint32_t ms = 0;
  int encrypted = 0;
  int begun = 0;
  double d;
  hls_segment_t *s;
  size_t skip = 0;
  const char *q;

  memset(m, 0, sizeof(*m));
  /* (a list longer than the table: its last entries stay - those before
   * them are counted first, and only numbered then) */
  for (q = txt; hls_line(&q, end, line, sizeof(line)); )
    if (line[0] != '#' && line[0] != '\0')
      skip++;
  skip = skip > HLS_SEGMENTS ? skip - HLS_SEGMENTS : 0;
  while (hls_line(&p, end, line, sizeof(line))) {
    if (!strncmp(line, "#EXT-X-MEDIA-SEQUENCE:", 22)) {
      /* (it gives the number of the first segment and comes once, before it) */
      if (!begun)
        seq = strtoull(line + 22, NULL, 10);
    } else if (!strncmp(line, "#EXT-X-MAP:", 11)) {
      if (hls_attr(line, "URI", v, sizeof(v)))
        hls_resolve(url, v, m->map, sizeof(m->map));
    } else if (!strncmp(line, "#EXT-X-KEY:", 11)) {
      /* (it applies to the segments after it, up to the next such tag) */
      if (hls_attr(line, "METHOD", v, sizeof(v)))
        encrypted = strcmp(v, "NONE") != 0;
    } else if (!strncmp(line, "#EXTINF:", 8)) {
      /* (a duration that is none - below 0, beyond what the number holds: 0) */
      d = strtod(line + 8, NULL);
      ms = d > 0 && d < 4e6 ? (uint32_t)(d * 1000.0 + 0.5) : 0;
    } else if (line[0] != '#' && line[0] != '\0') {
      begun = 1;
      if (skip > 0) {
        skip--;
        seq++;
        ms = 0;
        continue;
      }
      s = &m->segment[m->nsegments++];
      hls_resolve(url, line, s->url, sizeof(s->url));
      s->seq = (int64_t)(seq++ & (uint64_t)HLS_NUMBER);
      s->ms = ms;
      s->encrypted = encrypted;
      ms = 0;
    }
  }
}
