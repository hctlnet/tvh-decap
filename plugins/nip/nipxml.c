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

#include "nipxml.h"

#include <stdint.h>
#include <string.h>

static int
xml_space ( char c )
{
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static int
xml_namechar ( char c )
{
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
         c == '_' || c == '-' || c == '.' || c == ':';
}

/* the name at p (after a '<' or "</") is name, with any prefix: the bytes
 * of the whole name, 0 if it is another */
static size_t
xml_name_is ( const char *p, const char *end, const char *name )
{
  const char *q = p;
  const char *local = p;
  const size_t n = strlen(name);

  while (q < end && xml_namechar(*q)) {
    if (*q == ':')
      local = q + 1;
    q++;
  }
  return (size_t)(q - local) == n && !memcmp(local, name, n) ? (size_t)(q - p) : 0;
}

/* the end of a tag that starts at p ('<'): behind its '>' (quotes may hold
 * one); NULL when it does not end */
static const char *
xml_tag_end ( const char *p, const char *end )
{
  char quote = 0;

  for (; p < end; p++) {
    if (quote) {
      if (*p == quote)
        quote = 0;
    } else if (*p == '"' || *p == '\'') {
      quote = *p;
    } else if (*p == '>') {
      return p + 1;
    }
  }
  return NULL;
}

int
xml_next ( xml_span_t *s, const char *name, xml_span_t *tag, xml_span_t *body )
{
  const char *p = s->p;
  const char *te;
  const char *q;
  const char *ce;

  while (p < s->end && (p = memchr(p, '<', (size_t)(s->end - p))) != NULL) {
    if (p + 1 >= s->end)
      break;
    if (p[1] == '/' || p[1] == '?' || p[1] == '!' || !xml_name_is(p + 1, s->end, name)) {
      p++;
      continue;
    }
    if ((te = xml_tag_end(p, s->end)) == NULL)
      break;
    tag->p = p;
    tag->end = te;
    if (te - p >= 2 && te[-2] == '/') {         /* <name/> */
      body->p = body->end = te;
      s->p = te;
      return 1;
    }
    /* its end tag: the next </name> */
    for (q = te; q < s->end && (q = memchr(q, '<', (size_t)(s->end - q))) != NULL; q++)
      if (q + 2 < s->end && q[1] == '/' && xml_name_is(q + 2, s->end, name))
        break;
    if (q == NULL || q >= s->end) {             /* cut off: what there is */
      body->p = te;
      body->end = s->end;
      s->p = s->end;
      return 1;
    }
    body->p = te;
    body->end = q;
    ce = xml_tag_end(q, s->end);
    s->p = ce ? ce : s->end;
    return 1;
  }
  s->p = s->end;
  return 0;
}

/* a character reference at p ("&#233;", "&#xE9;"): its character as UTF-8
 * into u (4 bytes), and how many bytes that is; the bytes of the reference
 * in *l. 0 when it is none, or no character XML allows to name so */
static size_t
xml_charref ( const char *p, const char *end, char *u, size_t *l )
{
  const char *q = p + 2;
  const int hex = q < end && *q == 'x';
  uint32_t v = 0;
  int digits = 0;
  int d;

  for (q += hex; q < end && *q != ';'; q++) {
    if (*q >= '0' && *q <= '9')
      d = *q - '0';
    else if (hex && *q >= 'a' && *q <= 'f')
      d = *q - 'a' + 10;
    else if (hex && *q >= 'A' && *q <= 'F')
      d = *q - 'A' + 10;
    else
      return 0;
    if (++digits > 8)
      return 0;
    v = v * (hex ? 16 : 10) + (uint32_t)d;
  }
  if (q >= end || digits == 0 || v == 0 || v > 0x10ffff || (v >= 0xd800 && v <= 0xdfff))
    return 0;
  *l = (size_t)(q + 1 - p);
  if (v < 0x80) {
    u[0] = (char)v;
    return 1;
  }
  if (v < 0x800) {
    u[0] = (char)(0xc0 | (v >> 6));
    u[1] = (char)(0x80 | (v & 0x3f));
    return 2;
  }
  if (v < 0x10000) {
    u[0] = (char)(0xe0 | (v >> 12));
    u[1] = (char)(0x80 | ((v >> 6) & 0x3f));
    u[2] = (char)(0x80 | (v & 0x3f));
    return 3;
  }
  u[0] = (char)(0xf0 | (v >> 18));
  u[1] = (char)(0x80 | ((v >> 12) & 0x3f));
  u[2] = (char)(0x80 | ((v >> 6) & 0x3f));
  u[3] = (char)(0x80 | (v & 0x3f));
  return 4;
}

/* a piece of text with its entities and character references undone into
 * buf; returns the bytes written (without the 0), cut at a UTF-8 character
 * when it does not fit */
static size_t
xml_unescape ( const char *p, const char *end, char *buf, size_t len )
{
  static const struct { const char *e; char c; } ent[] = {
    { "&amp;", '&' }, { "&lt;", '<' }, { "&gt;", '>' }, { "&quot;", '"' }, { "&apos;", '\'' },
  };
  size_t n = 0;
  size_t i;
  size_t l;
  size_t k;
  char u[4];

  if (len == 0)
    return 0;
  while (p < end && n + 1 < len) {
    if (*p == '&' && end - p > 1 && p[1] == '#' && (k = xml_charref(p, end, u, &l)) != 0) {
      if (n + k + 1 > len)
        break;                  /* (the character does not fit) */
      memcpy(buf + n, u, k);
      n += k;
      p += l;
      continue;
    }
    if (*p == '&') {
      for (i = 0; i < sizeof(ent) / sizeof(ent[0]); i++) {
        l = strlen(ent[i].e);
        if ((size_t)(end - p) >= l && !memcmp(p, ent[i].e, l))
          break;
      }
      if (i < sizeof(ent) / sizeof(ent[0])) {
        buf[n++] = ent[i].c;
        p += strlen(ent[i].e);
        continue;
      }
    }
    buf[n++] = *p++;
  }
  /* (not in the middle of a character) */
  if (p < end)
    while (n > 0 && ((unsigned char)buf[n - 1] & 0xc0) == 0x80)
      n--;
  if (p < end && n > 0 && ((unsigned char)buf[n - 1] & 0xc0) == 0xc0)
    n--;
  buf[n] = '\0';
  return n;
}

int
xml_attr ( xml_span_t tag, const char *name, char *buf, size_t len )
{
  const size_t n = strlen(name);
  const char *p = tag.p;
  const char *v;
  char quote;

  if (len)
    buf[0] = '\0';
  /* behind the name of the element */
  while (p < tag.end && !xml_space(*p) && *p != '>')
    p++;
  while (p < tag.end) {
    while (p < tag.end && xml_space(*p))
      p++;
    if (p >= tag.end || *p == '>' || *p == '/')
      break;
    v = p;
    while (p < tag.end && *p != '=' && !xml_space(*p) && *p != '>')
      p++;
    {
      const char *ne = p;
      while (p < tag.end && xml_space(*p))
        p++;
      if (p >= tag.end || *p != '=')
        continue;
      p++;
      while (p < tag.end && xml_space(*p))
        p++;
      if (p >= tag.end || (*p != '"' && *p != '\''))
        break;
      quote = *p++;
      {
        const char *vs = p;
        const char *ve = memchr(p, quote, (size_t)(tag.end - p));
        if (ve == NULL)
          break;
        p = ve + 1;
        if ((size_t)(ne - v) == n && !memcmp(v, name, n)) {
          xml_unescape(vs, ve, buf, len);
          return 1;
        }
      }
    }
  }
  return 0;
}

void
xml_text ( xml_span_t body, char *buf, size_t len )
{
  const char *p = body.p;
  const char *q;
  size_t n = 0;

  if (len == 0)
    return;
  buf[0] = '\0';
  while (p < body.end && n + 1 < len) {
    if (*p == '<') {
      if ((size_t)(body.end - p) >= 9 && !memcmp(p, "<![CDATA[", 9)) {
        const char *e = p + 9;
        while (e + 2 < body.end && memcmp(e, "]]>", 3))
          e++;
        for (q = p + 9; q < e && n + 1 < len; q++)
          buf[n++] = *q;
        if (q < e) {
          /* (cut: not in the middle of a character) */
          while (n > 0 && ((unsigned char)buf[n - 1] & 0xc0) == 0x80)
            n--;
          if (n > 0 && ((unsigned char)buf[n - 1] & 0xc0) == 0xc0)
            n--;
          break;
        }
        p = e + 3 <= body.end ? e + 3 : body.end;
        continue;
      }
      q = xml_tag_end(p, body.end);
      p = q ? q : body.end;
      continue;
    }
    q = memchr(p, '<', (size_t)(body.end - p));
    if (q == NULL)
      q = body.end;
    n += xml_unescape(p, q, buf + n, len - n);
    p = q;
  }
  buf[n] = '\0';
  /* blanks at both ends */
  while (n > 0 && xml_space(buf[n - 1]))
    buf[--n] = '\0';
  for (q = buf; xml_space(*q); q++)
    ;
  if (q != buf)
    memmove(buf, q, n - (size_t)(q - buf) + 1);
}

int
xml_child_text ( xml_span_t s, const char *name, char *buf, size_t len )
{
  xml_span_t tag;
  xml_span_t body;

  if (len)
    buf[0] = '\0';
  if (!xml_next(&s, name, &tag, &body))
    return 0;
  xml_text(body, buf, len);
  return 1;
}
