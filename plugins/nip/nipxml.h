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

#ifndef NIP_XML_H
#define NIP_XML_H

#include <stddef.h>

/*
 * As much of XML as the files of a DVB-NIP stream need: the elements of a
 * name in a piece of text, their attributes and their text. No tree, no
 * validation; a namespace prefix of a name is not looked at ("tva:Title" is
 * "Title"). Elements of one name inside each other are not told apart: the
 * files read here have none.
 */

/* a piece of a document: from p up to end */
typedef struct xml_span {
  const char *p;
  const char *end;
} xml_span_t;

/* the next element <name ...> in s: its start tag in tag (from the '<' to
 * after the '>'), what is inside it in body (empty for <name/>), and s moves
 * behind it. 0: none */
int xml_next ( xml_span_t *s, const char *name, xml_span_t *tag, xml_span_t *body );

/* the attribute of a start tag as text, its entities and character
 * references undone, into buf (len bytes with the 0, cut to fit); 1 when
 * it is there */
int xml_attr ( xml_span_t tag, const char *name, char *buf, size_t len );

/* what is inside an element as text: entities and character references
 * undone, tags inside it left out, blanks at both ends dropped, into buf
 * (len bytes with the 0, cut to fit at a character - CDATA too) */
void xml_text ( xml_span_t body, char *buf, size_t len );

/* the text of the first element <name> in s (not moved); 1 when it is there */
int xml_child_text ( xml_span_t s, const char *name, char *buf, size_t len );

#endif /* NIP_XML_H */
