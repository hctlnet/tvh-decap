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

/* the stages there are: built in, and of plugins */

#include "tvh_decap_host.h"

#include <dirent.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DECAP_STAGES_MAX 64

extern const decap_stage_t decap_stage_bbf_ts;
extern const decap_stage_t decap_stage_gse;
extern const decap_stage_t decap_stage_mpe;
extern const decap_stage_t decap_stage_udp_ts;

/* the stages built in come first: one more is one more entry here (their
 * number is that of the list) */
#define BUILTIN_STAGES &decap_stage_bbf_ts, &decap_stage_gse, &decap_stage_mpe, &decap_stage_udp_ts

static const decap_stage_t *stages[DECAP_STAGES_MAX + 1] = { BUILTIN_STAGES };
static char *origins[DECAP_STAGES_MAX];
static int nstages = sizeof((const decap_stage_t *[]){ BUILTIN_STAGES }) / sizeof(const decap_stage_t *);

const decap_stage_t *const *
decap_stages ( void )
{
  return stages;
}

const decap_stage_t *
decap_stage_find ( const char *name )
{
  int i;

  for (i = 0; i < nstages; i++)
    if (!strcmp(stages[i]->name, name))
      return stages[i];
  return NULL;
}

const char *
decap_stage_origin ( const decap_stage_t *s )
{
  int i;

  for (i = 0; i < nstages; i++)
    if (stages[i] == s)
      return origins[i];
  return NULL;
}

/* a name a host can store in a chain ("<name> <address>/<name> ..."):
 * lower case letters, digits and "-" */
static int
decap_stage_name_ok ( const char *name )
{
  const char *p;

  for (p = name; *p; p++)
    if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '-'))
      return 0;
  return p != name && p - name < 32;
}

/* the name of a stage as a line of the log may hold it: no control
 * characters, a short one ("?": none) */
static const char *
decap_name_shown ( const char *name, char *buf, size_t len )
{
  size_t i;

  if (name == NULL)
    return "?";
  for (i = 0; name[i] && i + 1 < len; i++)
    buf[i] = (unsigned char)name[i] < 0x20 || name[i] == 0x7f ? '?' : name[i];
  buf[i] = '\0';
  return buf;
}

/* why a stage of a plugin is not taken (into why, len bytes), NULL: it is */
static const char *
decap_stage_refused ( const decap_stage_t *s, char *why, size_t len )
{
  const decap_stage_t *there;
  const char *origin;

  if (s->abi != TVH_DECAP_ABI)
    return "built for another ABI";
  if (s->size < offsetof(decap_stage_t, in_pids) || s->name == NULL || s->title == NULL ||
      s->probe_open == NULL || s->probe_feed == NULL || s->probe_close == NULL ||
      s->open == NULL || s->feed == NULL || s->close == NULL)
    return "a function every stage has is missing";
  if (!decap_stage_name_ok(s->name))
    return "its name is none for a chain";
  if (s->in < DECAP_TS || s->in > DECAP_IQ || s->out < DECAP_TS || s->out > DECAP_IQ)
    return "an unknown kind of stream";
  if ((there = decap_stage_find(s->name)) != NULL) {
    origin = decap_stage_origin(there);
    snprintf(why, len, "a stage of this name is there (%s)", origin ? origin : "built in");
    return why;
  }
  if (nstages == DECAP_STAGES_MAX)
    return "too many stages";
  return NULL;
}

int
decap_plugin_load ( const char *path, char *err, size_t errlen )
{
  const decap_stage_t *const *(*entry)(int);
  const decap_stage_t *const *list;
  const char *why;
  char because[1100];
  char name[40];
  size_t k;
  void *lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  int n = 0;

  err[0] = '\0';
  if (lib == NULL) {
    snprintf(err, errlen, "%s", dlerror());
    return -1;
  }
  entry = (const decap_stage_t *const *(*)(int))dlsym(lib, "tvh_decap_stages");
  list = entry ? entry(TVH_DECAP_ABI) : NULL;
  if (list == NULL) {
    snprintf(err, errlen, "%s", entry ? "it does not serve this ABI" : "no tvh_decap_stages()");
    dlclose(lib);
    return -1;
  }
  if (*list == NULL)
    snprintf(err, errlen, "it has no stages");
  for ( ; *list; list++) {
    why = decap_stage_refused(*list, because, sizeof(because));
    if (why) {
      /* each one refused, one after the other */
      k = strlen(err);
      if (k < errlen)
        snprintf(err + k, errlen - k, "%sstage '%s' refused: %s", k ? "; " : "",
                 decap_name_shown((*list)->name, name, sizeof(name)), why);
      continue;
    }
    origins[nstages] = strdup(path);
    stages[nstages++] = *list;
    n++;
  }
  /* the library stays loaded while its stages are there; with none it goes */
  if (n == 0)
    dlclose(lib);
  return n;
}

int
decap_plugins_load ( const char *dir, void (*log)(int level, const char *line) )
{
  struct dirent **e;
  char path[1024];
  char err[2048];
  char line[3200];
  size_t l;
  int ne;
  int i;
  int n;
  int total = 0;

  /* by name: of two libraries with a stage of the same name, the first one
   * is taken - not whichever the directory lists first */
  if ((ne = scandir(dir, &e, NULL, alphasort)) < 0)
    return 0;
  for (i = 0; i < ne; i++) {
    l = strlen(e[i]->d_name);
    if (l < 4 || strcmp(e[i]->d_name + l - 3, ".so")) {
      free(e[i]);
      continue;
    }
    snprintf(path, sizeof(path), "%s/%s", dir, e[i]->d_name);
    free(e[i]);
    n = decap_plugin_load(path, err, sizeof(err));
    if (n > 0)
      total += n;
    if (log == NULL)
      continue;
    /* the stages added, and why not all: a warning then (a library that
     * does not load any more after an update of what it needs, say) */
    snprintf(line, sizeof(line), "%s: %d stage%s%s%s", path, n > 0 ? n : 0, n == 1 ? "" : "s",
             err[0] ? "; " : "", err);
    log(n < 0 || err[0] ? 4 : 6, line);
  }
  free(e);
  return total;
}

size_t
decap_addr_identity ( const decap_stage_t *st, const char *address, char *buf, size_t len )
{
  const char *opts = st != NULL && st->size >= offsetof(decap_stage_t, options) + sizeof(st->options)
                     ? st->options : NULL;
  const char *p = address ? address : "";
  const char *o;
  size_t n, k, used = 0;
  int option;

  if (len)
    buf[0] = '\0';
  while (*p) {
    n = strcspn(p, ";");
    k = strcspn(p, "=;");
    option = 0;
    /* (a field without "=" is no option: it has no key) */
    for (o = opts; !option && k < n && o != NULL && *o; o += strcspn(o, ","), o += *o == ',')
      option = strcspn(o, ",") == k && !strncmp(o, p, k);
    if (!option) {
      if (used + (used != 0) + n < len) {
        if (used)
          buf[used] = ';';
        memcpy(buf + used + (used != 0), p, n);
        buf[used + (used != 0) + n] = '\0';
      }
      used += (used != 0) + n;
    }
    p += n;
    if (*p == ';')
      p++;
  }
  return used;
}
