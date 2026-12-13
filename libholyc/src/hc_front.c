/* hc_front.c -- preprocessor, lexer, types, parser, AST, diagnostics.
 *
 * The front end is a pure function of its input: everything it builds (nodes,
 * names, source text, types) comes from the program's bump arena, which means
 * HcProgramReset is O(1) and a REPL can discard a broken parse without
 * leaking. The one exception is the macro table, which is malloc'd because it
 * is rebuilt by every HcLex call.
 *
 * Order of work in HcLex:
 *   preprocess (directives, macros, includes) -> one flat character buffer
 *   lex that buffer                            -> p->tok
 * The preprocessor is line oriented and string/comment aware, so a macro is
 * never expanded inside a literal or a comment.
 */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "hc_front.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* arena                                                               */
/* ------------------------------------------------------------------ */

#define HC_BLOCK_MIN ((size_t)65536)

void *HcAlloc(HcProgram *p, size_t n) {
  HcBlock *b;
  size_t need = (n + 15u) & ~(size_t)15u;

  if (!p) return NULL;
  if (need == 0) need = 16;

  b = p->blocks;
  if (!b || b->cap - b->used < need) {
    size_t cap = need > HC_BLOCK_MIN ? need : HC_BLOCK_MIN;
    HcBlock *nb = (HcBlock *)calloc(1, sizeof(HcBlock) + cap);
    if (!nb) HcError(p, "out of memory");
    nb->next = p->blocks;
    nb->cap = cap;
    nb->used = 0;
    p->blocks = nb;
    p->arena_nblocks++;
    p->arena_bytes += cap;
    b = nb;
  }
  {
    void *r = (U8 *)(b + 1) + b->used;
    b->used += need;
    return r;
  }
}

char *HcStrNDup(HcProgram *p, const char *s, size_t n) {
  char *r = (char *)HcAlloc(p, n + 1);
  if (n) memcpy(r, s, n);
  r[n] = 0;
  return r;
}

char *HcStrDup(HcProgram *p, const char *s) {
  return HcStrNDup(p, s, s ? strlen(s) : 0);
}

/* The macro table is the only malloc'd state the front end keeps. */
typedef struct HcMacro {
  char *name;
  char *body;
  int   funclike;
  struct HcMacro *next;
} HcMacro;

static void pp_clear(HcProgram *p) {
  HcMacro *m = p->macros;
  while (m) {
    HcMacro *next = m->next;
    free(m->name);
    free(m->body);
    free(m);
    m = next;
  }
  p->macros = NULL;
}

void HcProgramReset(HcProgram *p) {
  HcBlock *b;
  if (!p) return;
  b = p->blocks;
  while (b) {
    HcBlock *next = b->next;
    free(b);
    b = next;
  }
  p->blocks = NULL;
  p->arena_bytes = 0;
  p->arena_nblocks = 0;

  free(p->tok);
  p->tok = NULL;
  p->ntok = 0;
  p->tpos = 0;

  p->funs = NULL;
  p->top = NULL;
  p->top_tail = &p->top;

  p->types = NULL;
  p->ptr_types = NULL;
  p->nprim = 0;

  pp_clear(p);

  p->file = NULL;
  p->cur_line = 0;
  p->in_parse = 0;
  p->err_at_eof = 0;
  p->err_line = 0;
  p->err_count = 0;
  p->err_active = 0;
  p->err_msg[0] = 0;
}

HcProgram *HcProgramNew(void) {
  HcProgram *p = (HcProgram *)calloc(1, sizeof(HcProgram));
  if (!p) {
    fprintf(stderr, "libholyc: out of memory\n");
    exit(1);
  }
  p->err_prefix = "holyc";
  p->top_tail = &p->top;
  return p;
}

void HcProgramFree(HcProgram *p) {
  if (!p) return;
  HcProgramReset(p);
  free(p->err_trap);
  free(p);
}

void HcProgramSetErrorPrefix(HcProgram *p, const char *prefix) {
  if (p) p->err_prefix = prefix ? prefix : "holyc";
}

/* ------------------------------------------------------------------ */
/* errors                                                              */
/* ------------------------------------------------------------------ */

void HcErrorEnter(HcProgram *p) {
  if (!p) return;
  if (!p->err_trap) {
    p->err_trap = calloc(1, sizeof(jmp_buf));
    if (!p->err_trap) {
      fprintf(stderr, "libholyc: out of memory\n");
      exit(1);
    }
  }
  p->err_active = 1;
}

jmp_buf *HcErrorTrap(HcProgram *p) {
  /* HcErrorEnter() has already allocated it; HC_TRY calls it first. */
  return (jmp_buf *)p->err_trap;
}

void HcErrorLeave(HcProgram *p) {
  if (!p) return;
  p->err_active = 0;
}

void HcError(HcProgram *p, const char *fmt, ...) {
  va_list ap;

  if (p) {
    /* An error raised while the parser sits on T_EOF is "the input stopped
     * mid-construct", which a line-at-a-time reader treats as "need more". */
    p->err_at_eof =
        (p->in_parse && p->tok && p->tpos >= 0 && p->tpos < p->ntok &&
         p->tok[p->tpos].kind == T_EOF)
            ? 1
            : 0;
    p->err_line = p->cur_line;
    va_start(ap, fmt);
    vsnprintf(p->err_msg, sizeof(p->err_msg), fmt, ap);
    va_end(ap);
    p->err_count++;
  }
  if (p && p->err_active) longjmp(*(jmp_buf *)p->err_trap, 1);

  fprintf(stderr, "%s: ", (p && p->err_prefix) ? p->err_prefix : "libholyc");
  if (p) fprintf(stderr, "%s\n", p->err_msg);
  else fprintf(stderr, "out of memory\n");
  exit(1);
}

/* ------------------------------------------------------------------ */
/* files                                                               */
/* ------------------------------------------------------------------ */

char *HcReadFile(HcProgram *p, const char *path) {
  FILE *f = fopen(path, "rb");
  long n;
  char *buf;

  if (!f) HcError(p, "cannot open %s", path);
  if (fseek(f, 0, SEEK_END) != 0) { fclose(f); HcError(p, "cannot read %s", path); }
  n = ftell(f);
  if (n < 0) { fclose(f); HcError(p, "cannot read %s", path); }
  if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); HcError(p, "cannot read %s", path); }
  buf = (char *)HcAlloc(p, (size_t)n + 1);
  if (n > 0 && fread(buf, 1, (size_t)n, f) != (size_t)n) {
    fclose(f);
    HcError(p, "cannot read %s", path);
  }
  buf[n] = 0;
  fclose(f);
  return buf;
}

/* Does this path name an existing regular file? */
static int file_exists(const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  fclose(f);
  return 1;
}

int HcAddrInArena(const HcProgram *p, const void *addr) {
  const HcBlock *b;
  const U8 *a = (const U8 *)addr;
  if (!p || !addr) return 0;
  for (b = p->blocks; b; b = b->next) {
    const U8 *lo = (const U8 *)(b + 1);
    const U8 *hi = lo + b->cap;
    if (a >= lo && a < hi) return 1;
  }
  return 0;
}

/* ------------------------------------------------------------------ */
/* types                                                               */
/* ------------------------------------------------------------------ */

static HcType *type_new(HcProgram *p, TyKind k) {
  HcType *t = (HcType *)HcAlloc(p, sizeof(HcType));
  t->k = k;
  t->align = 1;
  t->complete = 1;
  return t;
}

static HcType *prim_make(HcProgram *p, const char *name, TyKind k, int size,
                         int sign) {
  HcType *t = type_new(p, k);
  t->name = HcStrDup(p, name);
  t->size = size;
  t->align = size > 0 ? size : 1;
  if (t->align > 8) t->align = 8;
  t->sign = sign;
  if (p->nprim < (int)(sizeof(p->prim) / sizeof(p->prim[0]))) {
    p->prim[p->nprim++] = t;
    t->next = p->types;
    p->types = t;
  }
  return t;
}

HcType *HcTypePrim(HcProgram *p, const char *name) {
  int i;
  if (!p || !name) return NULL;
  for (i = 0; i < p->nprim; i++)
    if (!strcmp(p->prim[i]->name, name)) return p->prim[i];

  if (!strcmp(name, "U0") || !strcmp(name, "I0")) return prim_make(p, name, TY_VOID, 0, 1);
  if (!strcmp(name, "U8")) return prim_make(p, name, TY_INT, 1, 0);
  if (!strcmp(name, "I8")) return prim_make(p, name, TY_INT, 1, 1);
  if (!strcmp(name, "U16")) return prim_make(p, name, TY_INT, 2, 0);
  if (!strcmp(name, "I16")) return prim_make(p, name, TY_INT, 2, 1);
  if (!strcmp(name, "U32")) return prim_make(p, name, TY_INT, 4, 0);
  if (!strcmp(name, "I32")) return prim_make(p, name, TY_INT, 4, 1);
  if (!strcmp(name, "U64")) return prim_make(p, name, TY_INT, 8, 0);
  if (!strcmp(name, "I64")) return prim_make(p, name, TY_INT, 8, 1);
  if (!strcmp(name, "F64")) return prim_make(p, name, TY_FLT, 8, 1);
  if (!strcmp(name, "Bool")) return prim_make(p, name, TY_INT, 4, 1);
  if (!strcmp(name, "char")) return prim_make(p, name, TY_INT, 1, 1);
  return NULL;
}

HcType *HcTypeNamed(HcProgram *p, const char *name) {
  HcType *t;
  if (!p || !name) return NULL;
  for (t = p->types; t; t = t->next)
    if (t->name && t->k == TY_STRUCT && !strcmp(t->name, name)) return t;
  return NULL;
}

HcType *HcTypePtr(HcProgram *p, HcType *base) {
  HcType *t;
  if (!p) return NULL;
  for (t = p->ptr_types; t; t = t->next)
    if (t->base == base) return t;
  t = type_new(p, TY_PTR);
  t->base = base;
  t->size = 8;
  t->align = 8;
  t->next = p->ptr_types;
  p->ptr_types = t;
  return t;
}

HcType *HcTypeArray(HcProgram *p, HcType *base, I64 n) {
  HcType *t = type_new(p, TY_ARRAY);
  int esize = (base && base->size > 0) ? base->size : 1;
  t->base = base;
  t->nelem = n < 0 ? 0 : n;
  t->size = (int)(t->nelem * (I64)esize);
  t->align = base ? base->align : 1;
  return t;
}

HcField *HcTypeField(HcType *t, const char *name) {
  int i;
  if (!t || t->k != TY_STRUCT || !name) return NULL;
  for (i = 0; i < t->nfields; i++)
    if (t->fields[i].name && !strcmp(t->fields[i].name, name)) return &t->fields[i];
  return NULL;
}

HcType *HcTypeDecay(HcType *t) {
  if (t && t->k == TY_ARRAY) return t->base;
  return t;
}

int HcTypeIsVoid(const HcType *t) { return !t || t->k == TY_VOID; }
int HcTypeIsInt(const HcType *t) { return t && t->k == TY_INT; }
int HcTypeIsPtr(const HcType *t) { return t && (t->k == TY_PTR || t->k == TY_ARRAY); }

/* ------------------------------------------------------------------ */
/* preprocessor                                                        */
/* ------------------------------------------------------------------ */

#define PP_MAX_DEPTH   40   /* nested #include */
#define PP_MAX_COND    64   /* nested #ifdef */
#define PP_MAX_EXPAND  16   /* macro expansion depth */
#define PP_MAX_ACTIVE  16

typedef struct PPBuf {
  char  *d;
  size_t n, cap;
} PPBuf;

static void ppb_put(HcProgram *p, PPBuf *b, const char *s, size_t n) {
  if (b->n + n + 1 > b->cap) {
    size_t cap = b->cap ? b->cap : 4096;
    char *grown;
    while (cap < b->n + n + 1) cap *= 2;
    grown = (char *)realloc(b->d, cap);
    if (!grown) { free(b->d); b->d = NULL; b->n = b->cap = 0; HcError(p, "out of memory"); }
    b->d = grown;
    b->cap = cap;
  }
  if (n) memcpy(b->d + b->n, s, n);
  b->n += n;
  b->d[b->n] = 0;
}

static void ppb_puts(HcProgram *p, PPBuf *b, const char *s) {
  ppb_put(p, b, s, strlen(s));
}

static void ppb_free(PPBuf *b) {
  free(b->d);
  b->d = NULL;
  b->n = b->cap = 0;
}

static HcMacro *macro_find(HcProgram *p, const char *name, size_t n) {
  HcMacro *m;
  for (m = p->macros; m; m = m->next)
    if (strlen(m->name) == n && !strncmp(m->name, name, n)) return m;
  return NULL;
}

static int is_ident_start(int c) { return isalpha(c) || c == '_'; }
static int is_ident_char(int c) { return isalnum(c) || c == '_'; }

/* Expand the macros of one line into `out`, leaving string, char and comment
 * text untouched. `active` holds the macros currently being expanded so a
 * self-referential definition terminates. */
static void pp_expand(HcProgram *p, const char *s, size_t n, PPBuf *out,
                      char *active[], int nactive, int *in_block) {
  size_t i = 0;

  while (i < n) {
    if (*in_block) {
      if (i + 1 < n && s[i] == '*' && s[i + 1] == '/') {
        ppb_put(p, out, "*/", 2);
        i += 2;
        *in_block = 0;
      } else {
        ppb_put(p, out, s + i, 1);
        i++;
      }
      continue;
    }
    if (i + 1 < n && s[i] == '/' && s[i + 1] == '/') {
      ppb_put(p, out, s + i, n - i);      /* rest of the line is comment */
      return;
    }
    if (i + 1 < n && s[i] == '/' && s[i + 1] == '*') {
      ppb_put(p, out, "/*", 2);
      i += 2;
      *in_block = 1;
      continue;
    }
    if (s[i] == '"' || s[i] == '\'') {
      char q = s[i];
      ppb_put(p, out, s + i, 1);
      i++;
      while (i < n) {
        if (s[i] == '\\' && i + 1 < n) {
          ppb_put(p, out, s + i, 2);
          i += 2;
          continue;
        }
        ppb_put(p, out, s + i, 1);
        if (s[i] == q) { i++; break; }
        i++;
      }
      continue;
    }
    if (is_ident_start((unsigned char)s[i])) {
      size_t start = i;
      HcMacro *m;
      int k, skip = 0;
      while (i < n && is_ident_char((unsigned char)s[i])) i++;
      m = macro_find(p, s + start, i - start);
      if (!m || m->funclike || nactive >= PP_MAX_ACTIVE) {
        ppb_put(p, out, s + start, i - start);
        continue;
      }
      for (k = 0; k < nactive; k++)
        if (!strcmp(active[k], m->name)) { skip = 1; break; }
      if (skip) {
        ppb_put(p, out, s + start, i - start);
        continue;
      }
      active[nactive++] = m->name;
      /* An empty body is a flag macro and stands for 1 in code. */
      if (m->body[0]) pp_expand(p, m->body, strlen(m->body), out, active, nactive, in_block);
      else ppb_put(p, out, "1", 1);
      nactive--;
      continue;
    }
    ppb_put(p, out, s + i, 1);
    i++;
  }
}

/* Directory part of a path, with the trailing separator removed: "a/b/c.HC"
 * becomes "a/b", "c.HC" becomes "". */
static char *path_dir(HcProgram *p, const char *path) {
  const char *slash = strrchr(path, '/');
  const char *bslash = strrchr(path, '\\');
  const char *sep = (slash > bslash) ? slash : bslash;
  if (!sep) return HcStrDup(p, "");
  return HcStrNDup(p, path, (size_t)(sep - path));
}

static int path_eq(const char *a, const char *b) {
#if defined(_WIN32)
  for (;;) {
    int ca = tolower((unsigned char)*a), cb = tolower((unsigned char)*b);
    /* treat / and \ as the same character on Windows */
    if (ca == '\\') ca = '/';
    if (cb == '\\') cb = '/';
    if (ca != cb) return 0;
    if (!ca) return 1;
    a++;
    b++;
  }
#else
  return strcmp(a, b) == 0;
#endif
}

/* Resolve an included name: beside the including file first, then as given. */
static char *pp_resolve(HcProgram *p, const char *name, const char *cur_file) {
  char *dir, *joined;
  if (!cur_file || !*cur_file) return file_exists(name) ? HcStrDup(p, name) : NULL;
  dir = path_dir(p, cur_file);
  if (!dir[0]) return file_exists(name) ? HcStrDup(p, name) : NULL;
  joined = (char *)HcAlloc(p, strlen(dir) + strlen(name) + 2);
  sprintf(joined, "%s/%s", dir, name);
  if (file_exists(joined)) return joined;
  return file_exists(name) ? HcStrDup(p, name) : NULL;
}

/* Trim leading and trailing blanks of a [start,end) slice into the arena. */
static char *slice_trim(HcProgram *p, const char *s, size_t n) {
  size_t a = 0;
  while (a < n && (s[a] == ' ' || s[a] == '\t')) a++;
  while (n > a && (s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
  return HcStrNDup(p, s + a, n - a);
}

/* A macro body, with a trailing line comment or a block comment removed.
 * The body is later spliced into a line of code; leaving a comment in it would
 * comment out the rest of that line at the call site. */
static char *macro_body(HcProgram *p, const char *s, size_t n) {
  size_t i = 0, out = 0;
  char *r = (char *)HcAlloc(p, n + 1);

  while (i < n) {
    if (i + 1 < n && s[i] == '/' && s[i + 1] == '/') break;
    if (i + 1 < n && s[i] == '/' && s[i + 1] == '*') {
      i += 2;
      while (i + 1 < n && !(s[i] == '*' && s[i + 1] == '/')) i++;
      i += 2;
      r[out++] = ' ';
      continue;
    }
    if (s[i] == '"' || s[i] == '\'') {
      char q = s[i];
      r[out++] = s[i++];
      while (i < n) {
        if (s[i] == '\\' && i + 1 < n) { r[out++] = s[i++]; r[out++] = s[i++]; continue; }
        r[out++] = s[i];
        if (s[i] == q) { i++; break; }
        i++;
      }
      continue;
    }
    r[out++] = s[i++];
  }
  r[out] = 0;
  return slice_trim(p, r, out);
}

/* Preprocess `src` into `out`. `stack` holds the files being included, so a
 * cycle is reported instead of looping. */
static void pp_run(HcProgram *p, const char *src, const char *file, PPBuf *out,
                   char *stack[], int nstack, int *in_block) {
  const char *q = src;
  int cond[PP_MAX_COND];
  int ncond = 0;
  int active = 1;

  if (nstack > PP_MAX_DEPTH)
    HcError(p, "line %d: #include nested too deeply (%d)", p->cur_line, nstack);

  while (*q) {
    /* one physical line, honouring backslash continuation for directives */
    const char *line = q;
    const char *eol;
    size_t len;

    while (*q && *q != '\n') q++;
    eol = q;
    len = (size_t)(eol - line);
    if (len && line[len - 1] == '\r') len--;
    if (*q == '\n') q++;

    /* A directive may be indented; leading blanks are not significant. */
    {
      size_t lead = 0;
      while (lead < len && (line[lead] == ' ' || line[lead] == '\t')) lead++;
      if (lead > 0 && lead < len && line[lead] == '#') { line += lead; len -= lead; }
    }

    /* A directive line may continue with a trailing backslash. */
    if (len && line[0] == '#') {
      char *joined = NULL;
      size_t jn = len;
      while (jn && line[jn - 1] == '\\') {
        const char *cont = q;
        size_t cn;
        while (*q && *q != '\n') q++;
        cn = (size_t)(q - cont);
        if (cn && cont[cn - 1] == '\r') cn--;
        if (*q == '\n') q++;
        joined = (char *)HcAlloc(p, jn + cn + 8);
        memcpy(joined, line, jn);
        memset(joined + jn, ' ', 1);
        memcpy(joined + jn + 1, cont, cn);
        jn = jn + 1 + cn;
        line = joined;
        len = jn;
        if (len && line[len - 1] == '\r') len--;
      }

      {
        size_t i = 1;
        char *word;
        while (i < len && (line[i] == ' ' || line[i] == '\t')) i++;
        {
          size_t ws = i;
          while (i < len && is_ident_char((unsigned char)line[i])) i++;
          word = HcStrNDup(p, line + ws, i - ws);
        }

        if (!strcmp(word, "ifdef") || !strcmp(word, "ifndef")) {
          size_t i2 = i;
          char *name;
          int found;
          while (i2 < len && (line[i2] == ' ' || line[i2] == '\t')) i2++;
          {
            size_t ns = i2;
            while (i2 < len && is_ident_char((unsigned char)line[i2])) i2++;
            name = HcStrNDup(p, line + ns, i2 - ns);
          }
          found = macro_find(p, name, strlen(name)) != NULL;
          if (!strcmp(word, "ifndef")) found = !found;
          if (ncond >= PP_MAX_COND)
            HcError(p, "line %d: #ifdef nested too deeply", p->cur_line);
          cond[ncond++] = active ? (found ? 1 : 0) : 0;
          active = cond[ncond - 1];
          ppb_puts(p, out, "\n");
          continue;
        }

        if (!strcmp(word, "else")) {
          if (!ncond) HcError(p, "line %d: #else without #ifdef", p->cur_line);
          active = (ncond >= 2 ? cond[ncond - 2] : 1) ? !cond[ncond - 1] : 0;
          cond[ncond - 1] = active;
          ppb_puts(p, out, "\n");
          continue;
        }

        if (!strcmp(word, "endif")) {
          if (!ncond) HcError(p, "line %d: #endif without #ifdef", p->cur_line);
          ncond--;
          active = ncond ? cond[ncond - 1] : 1;
          ppb_puts(p, out, "\n");
          continue;
        }

        if (!active) { ppb_puts(p, out, "\n"); continue; }

        if (!strcmp(word, "define")) {
          size_t i2 = i;
          char *name;
          int funclike = 0;
          while (i2 < len && (line[i2] == ' ' || line[i2] == '\t')) i2++;
          {
            size_t ns = i2;
            while (i2 < len && is_ident_char((unsigned char)line[i2])) i2++;
            name = HcStrNDup(p, line + ns, i2 - ns);
          }
          if (!name[0]) HcError(p, "line %d: #define needs a name", p->cur_line);
          if (i2 < len && line[i2] == '(') funclike = 1;
          {
            HcMacro *m = macro_find(p, name, strlen(name));
            if (!m) {
              m = (HcMacro *)calloc(1, sizeof(HcMacro));
              if (!m) HcError(p, "out of memory");
              m->name = (char *)malloc(strlen(name) + 1);
              if (!m->name) { free(m); HcError(p, "out of memory"); }
              strcpy(m->name, name);
              m->next = p->macros;
              p->macros = m;
            }
            free(m->body);
            m->body = NULL;
            if (funclike) {
              /* Parameter list is accepted and not expanded: Stage 0 needs
               * object-like macros, and a function-like definition must still
               * lex cleanly. */
              m->body = (char *)malloc(1);
              if (!m->body) HcError(p, "out of memory");
              m->body[0] = 0;
              m->funclike = 1;
            } else {
              char *body = macro_body(p, line + i2, len - i2);
              m->body = (char *)malloc(strlen(body) + 1);
              if (!m->body) HcError(p, "out of memory");
              strcpy(m->body, body);
              m->funclike = 0;
            }
          }
          ppb_puts(p, out, "\n");
          continue;
        }

        if (!strcmp(word, "undef")) {
          size_t i2 = i;
          HcMacro **link = &p->macros;
          char *name;
          while (i2 < len && (line[i2] == ' ' || line[i2] == '\t')) i2++;
          {
            size_t ns = i2;
            while (i2 < len && is_ident_char((unsigned char)line[i2])) i2++;
            name = HcStrNDup(p, line + ns, i2 - ns);
          }
          while (*link) {
            if (!strcmp((*link)->name, name)) {
              HcMacro *dead = *link;
              *link = dead->next;
              free(dead->name);
              free(dead->body);
              free(dead);
              break;
            }
            link = &(*link)->next;
          }
          ppb_puts(p, out, "\n");
          continue;
        }

        if (!strcmp(word, "include")) {
          size_t i2 = i;
          char *name;
          char close;
          while (i2 < len && (line[i2] == ' ' || line[i2] == '\t')) i2++;
          if (i2 >= len || (line[i2] != '"' && line[i2] != '<'))
            HcError(p, "line %d: #include needs \"file\" or <file>", p->cur_line);
          close = (line[i2] == '"') ? '"' : '>';
          i2++;
          {
            size_t ns = i2;
            while (i2 < len && line[i2] != close) i2++;
            name = HcStrNDup(p, line + ns, i2 - ns);
          }
          {
            char *path = pp_resolve(p, name, file);
            int k;
            if (!path)
              HcError(p, "line %d: #include: cannot find \"%s\"", p->cur_line, name);
            for (k = 0; k < nstack; k++)
              if (path_eq(stack[k], path))
                HcError(p, "line %d: #include cycle: \"%s\"", p->cur_line, name);
            if (nstack >= PP_MAX_DEPTH)
              HcError(p, "line %d: #include nested too deeply", p->cur_line);
            {
              char *sub = HcReadFile(p, path);
              stack[nstack] = path;
              pp_run(p, sub, path, out, stack, nstack + 1, in_block);
            }
            ppb_puts(p, out, "\n");
          }
          continue;
        }

        if (!strcmp(word, "error")) {
          char *msg = slice_trim(p, line + i, len - i);
          HcError(p, "line %d: #error %s", p->cur_line, msg);
        }

        /* Unknown directive: carried through as a blank line so that the
         * line numbering of the rest of the file is untouched. */
        ppb_puts(p, out, "\n");
        continue;
      }
    }

    if (!active) { ppb_puts(p, out, "\n"); continue; }

    {
      char *active_names[PP_MAX_ACTIVE];
      int nactive = 0;
      pp_expand(p, line, len, out, active_names, nactive, in_block);
      ppb_puts(p, out, "\n");
    }
  }
}

/* ------------------------------------------------------------------ */
/* lexer                                                               */
/* ------------------------------------------------------------------ */

typedef struct { const char *text; Tk kind; } Punct;

static const Punct kPunct[] = {
  {"<<=", T_SHL}, {">>=", T_SHR},
  {"++", T_INC}, {"--", T_DEC},
  {"+=", T_PLUSEQ}, {"-=", T_MINUSEQ}, {"*=", T_STAREQ},
  {"/=", T_SLASHEQ}, {"%=", T_PERCENTEQ},
  {"==", T_EQ}, {"!=", T_NE}, {"<=", T_LE}, {">=", T_GE},
  {"&&", T_ANDAND}, {"||", T_OROR}, {"<<", T_SHL}, {">>", T_SHR},
  {"->", T_ARROW}, {"::", T_DCOLON},
  {"(", T_LP}, {")", T_RP}, {"[", T_LB}, {"]", T_RB},
  {"{", T_LC}, {"}", T_RC},
  {";", T_SEMI}, {",", T_COMMA}, {"=", T_ASSIGN},
  {"?", T_QUESTION}, {":", T_COLON},
  {"+", T_PLUS}, {"-", T_MINUS}, {"*", T_STAR}, {"/", T_SLASH}, {"%", T_PERCENT},
  {"<", T_LT}, {">", T_GT}, {"!", T_NOT},
  {"&", T_AMP}, {"|", T_PIPE}, {"^", T_CARET}, {"~", T_TILDE},
  {".", T_DOT}
};

static void push_tok(HcProgram *p, Token t) {
  if (p->ntok % 256 == 0) {
    Token *grown = (Token *)realloc(p->tok, sizeof(Token) * (size_t)(p->ntok + 256));
    if (!grown) HcError(p, "out of memory");
    p->tok = grown;
  }
  p->tok[p->ntok++] = t;
}

static int hexval(int c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

/* Lex one already-preprocessed buffer into p->tok. */
static void lex_buffer(HcProgram *p, const char *src, const char *filename) {
  int line = 1;
  const char *q = src;

  while (*q) {
    if (*q == '\n') { line++; p->cur_line = line; q++; continue; }
    if (isspace((unsigned char)*q)) { q++; continue; }

    /* comments */
    if (q[0] == '/' && q[1] == '/') { while (*q && *q != '\n') q++; continue; }
    if (q[0] == '/' && q[1] == '*') {
      q += 2;
      while (*q && !(q[0] == '*' && q[1] == '/')) {
        if (*q == '\n') { line++; p->cur_line = line; }
        q++;
      }
      if (*q) q += 2;
      continue;
    }

    /* a directive the preprocessor chose to keep: skip it defensively */
    if (*q == '#') {
      for (;;) {
        while (*q && *q != '\n') q++;
        if (*q == '\n' && q > src && q[-1] == '\\') { line++; p->cur_line = line; q++; continue; }
        break;
      }
      continue;
    }

    /* line continuation */
    if (*q == '\\' && q[1] == '\n') { q += 2; line++; p->cur_line = line; continue; }

    /* HolyC '@' prefix (address / directive marker): lexically transparent */
    if (*q == '@') { q++; continue; }

    /* HolyC dollar string: $...$ (ASCII art, and $LK,"x",A="y"$ links) */
    if (*q == '$') {
      const char *start = ++q;
      while (*q && *q != '$') {
        if (*q == '\n') { line++; p->cur_line = line; }
        q++;
      }
      if (*q == '$') {
        Token t;
        t.kind = T_STR; t.line = line; t.f = 0;
        t.s = HcStrNDup(p, start, (size_t)(q - start));
        t.i = (I64)strlen(t.s);
        push_tok(p, t);
        q++;
      }
      continue;
    }

    /* string literal */
    if (*q == '"') {
      size_t cap = strlen(q) + 1;
      char *buf = (char *)HcAlloc(p, cap);
      size_t n = 0;
      Token t;
      q++;
      while (*q && *q != '"') {
        if (*q == '\\' && q[1]) {
          q++;
          switch (*q) {
            case 'n': buf[n++] = '\n'; break;
            case 't': buf[n++] = '\t'; break;
            case 'r': buf[n++] = '\r'; break;
            case '0': buf[n++] = '\0'; break;
            case '\\': buf[n++] = '\\'; break;
            case '"': buf[n++] = '"'; break;
            default: buf[n++] = *q; break;
          }
          q++;
        } else {
          if (*q == '\n') { line++; p->cur_line = line; }
          buf[n++] = *q++;
        }
      }
      if (*q != '"') HcError(p, "%s:%d: unterminated string", filename, line);
      q++;
      buf[n] = 0;
      t.kind = T_STR; t.line = line; t.i = (I64)n; t.f = 0; t.s = buf;
      push_tok(p, t);
      continue;
    }

    /* char constant: 1..8 bytes packed little-endian, as HolyC's
     * TK_CHAR_CONST (Compiler/Lex.HC). 'AB' is 0x4241. */
    if (*q == '\'') {
      Token t;
      U64 v = 0;
      int n = 0;
      q++;
      while (*q && *q != '\'') {
        int ch;
        if (n >= 8)
          HcError(p, "%s:%d: char constant limited to 8 characters", filename, line);
        if (*q == '\\') {
          q++;
          switch (*q) {
            case 'n':  ch = '\n'; q++; break;
            case 't':  ch = '\t'; q++; break;
            case 'r':  ch = '\r'; q++; break;
            case '0':  ch = 0;    q++; break;
            case '\\': ch = '\\'; q++; break;
            case '\'': ch = '\''; q++; break;
            case '"':  ch = '"';  q++; break;
            case 'x': case 'X':
              q++;
              ch = 0;
              if (hexval((unsigned char)*q) >= 0) { ch = hexval((unsigned char)*q); q++; }
              if (hexval((unsigned char)*q) >= 0) { ch = ch * 16 + hexval((unsigned char)*q); q++; }
              break;
            default: ch = (unsigned char)*q; if (*q) q++; break;
          }
        } else {
          ch = (unsigned char)*q++;
        }
        v |= (U64)(unsigned char)ch << (8 * n);
        n++;
      }
      if (*q != '\'')
        HcError(p, "%s:%d: unterminated char constant", filename, line);
      q++;
      t.kind = T_CHAR; t.line = line; t.i = (I64)v; t.f = 0; t.s = NULL;
      push_tok(p, t);
      continue;
    }

    /* number: decimal, 0x hex, 0b binary, float */
    if (isdigit((unsigned char)*q)) {
      Token t;
      t.line = line; t.i = 0; t.f = 0; t.s = NULL;
      if (q[0] == '0' && (q[1] == 'x' || q[1] == 'X')) {
        I64 v = 0;
        q += 2;
        while (hexval((unsigned char)*q) >= 0) { v = v * 16 + hexval((unsigned char)*q); q++; }
        t.kind = T_INT; t.i = v;
      } else if (q[0] == '0' && (q[1] == 'b' || q[1] == 'B')) {
        I64 v = 0;
        q += 2;
        while (*q == '0' || *q == '1') { v = v * 2 + (*q - '0'); q++; }
        t.kind = T_INT; t.i = v;
      } else {
        const char *start = q;
        int isflt = 0;
        char numbuf[64];
        size_t nn;
        while (isdigit((unsigned char)*q)) q++;
        if (*q == '.' && isdigit((unsigned char)q[1])) {
          isflt = 1;
          q++;
          while (isdigit((unsigned char)*q)) q++;
        }
        if (*q == 'e' || *q == 'E') {
          isflt = 1;
          q++;
          if (*q == '+' || *q == '-') q++;
          while (isdigit((unsigned char)*q)) q++;
        }
        nn = (size_t)(q - start);
        if (nn >= sizeof(numbuf)) nn = sizeof(numbuf) - 1;
        memcpy(numbuf, start, nn);
        numbuf[nn] = 0;
        if (isflt) {
          t.kind = T_FLT;
          t.f = atof(numbuf);
        } else {
          t.kind = T_INT;
          t.i = (I64)strtoll(numbuf, NULL, 10);
        }
      }
      push_tok(p, t);
      continue;
    }

    /* identifier / keyword */
    if (isalpha((unsigned char)*q) || *q == '_') {
      const char *start = q;
      Token t;
      while (isalnum((unsigned char)*q) || *q == '_') q++;
      t.kind = T_IDENT; t.line = line; t.i = 0; t.f = 0;
      t.s = HcStrNDup(p, start, (size_t)(q - start));
      push_tok(p, t);
      continue;
    }

    /* punctuation, longest match first */
    {
      size_t i;
      int matched = 0;
      for (i = 0; i < sizeof(kPunct) / sizeof(kPunct[0]); i++) {
        size_t n = strlen(kPunct[i].text);
        if (n > 1 && !strncmp(q, kPunct[i].text, n)) {
          Token t;
          t.kind = kPunct[i].kind; t.line = line; t.i = 0; t.f = 0; t.s = NULL;
          push_tok(p, t);
          q += n;
          matched = 1;
          break;
        }
      }
      if (matched) continue;
      for (i = 0; i < sizeof(kPunct) / sizeof(kPunct[0]); i++) {
        if (strlen(kPunct[i].text) == 1 && *q == kPunct[i].text[0]) {
          Token t;
          t.kind = kPunct[i].kind; t.line = line; t.i = 0; t.f = 0; t.s = NULL;
          push_tok(p, t);
          q++;
          matched = 1;
          break;
        }
      }
      if (matched) continue;
    }

    HcError(p, "%s:%d: unexpected character '%c'", filename, line, *q);
  }

  {
    Token t;
    t.kind = T_EOF; t.line = line; t.i = 0; t.f = 0; t.s = NULL;
    push_tok(p, t);
  }
}

void HcLex(HcProgram *p, const char *src, const char *filename) {
  PPBuf out;
  char *stack[PP_MAX_DEPTH + 2];
  int in_block = 0;

  if (!p || !src) return;
  free(p->tok);
  p->tok = NULL;
  p->ntok = 0;
  p->tpos = 0;
  p->file = filename;
  p->cur_line = 1;

  pp_clear(p);

  memset(&out, 0, sizeof(out));
  ppb_put(p, &out, "", 0);
  stack[0] = HcStrDup(p, filename ? filename : "");
  pp_run(p, src, filename ? filename : "", &out, stack, 1, &in_block);

  p->cur_line = 1;
  lex_buffer(p, out.d ? out.d : "", filename);
  ppb_free(&out);
}

int HcTokenCount(const HcProgram *p) { return p ? p->ntok : 0; }

const Token *HcTokenAt(const HcProgram *p, int i) {
  if (!p || i < 0 || i >= p->ntok) return NULL;
  return &p->tok[i];
}

const char *HcTokenName(Tk k) {
  static const char *n[] = {
    "EOF", "IDENT", "INT", "FLT", "STR", "CHAR",
    "(", ")", "[", "]", "{", "}",
    ";", ",", "=", "?", ":",
    "+", "-", "*", "/", "%",
    "==", "!=", "<", "<=", ">", ">=",
    "&&", "||", "!", "&", "|", "^", "~",
    "<<", ">>", "++", "--",
    "+=", "-=", "*=", "/=", "%=", ".", "->", "::"
  };
  if (k < 0 || (size_t)k >= sizeof(n) / sizeof(n[0])) return "?";
  return n[k];
}

/* ------------------------------------------------------------------ */
/* parser                                                              */
/* ------------------------------------------------------------------ */

typedef struct PSym {
  char *name;
  HcType *t;
  struct PSym *next;
} PSym;

typedef struct PScope {
  PSym *vars;
  struct PScope *up;
} PScope;

typedef struct Ctx {
  HcProgram *p;
  PScope    *sc;
  HcType    *ret;        /* return type of the function being parsed */
  int        in_fun;
} Ctx;

static Token *cur(HcProgram *p) { return &p->tok[p->tpos]; }

static void advance(HcProgram *p) {
  if (p->tok[p->tpos].kind != T_EOF) p->tpos++;
}

static int accept(HcProgram *p, Tk k) {
  if (cur(p)->kind == k) { advance(p); return 1; }
  return 0;
}

static void expect(HcProgram *p, Tk k, const char *what) {
  if (!accept(p, k))
    HcError(p, "line %d: expected %s", cur(p)->line, what);
}

static int is_ident(HcProgram *p, const char *s) {
  return cur(p)->kind == T_IDENT && !strcmp(cur(p)->s, s);
}

static int accept_ident(HcProgram *p, const char *s) {
  if (is_ident(p, s)) { advance(p); return 1; }
  return 0;
}

/* `class`, `struct` and `union` all introduce a named record type; `union`
 * changes the layout rule, `class` and `struct` are the same thing. */
static int is_record_kw(HcProgram *p) {
  return cur(p)->kind == T_IDENT &&
         (!strcmp(cur(p)->s, "class") || !strcmp(cur(p)->s, "struct") ||
          !strcmp(cur(p)->s, "union"));
}

static int is_type_start(HcProgram *p) {
  if (cur(p)->kind != T_IDENT) return 0;
  if (HcTypePrim(p, cur(p)->s)) return 1;
  if (HcTypeNamed(p, cur(p)->s)) return 1;
  return 0;
}

/* `Foo x;` at statement or top level, where Foo is not a known type. C reports
 * that as an unknown type name; saying so is far better than parsing it as an
 * expression and failing on the next token. */
static int looks_like_undeclared_decl(HcProgram *p) {
  const Token *a = HcTokenAt(p, p->tpos);
  const Token *b = HcTokenAt(p, p->tpos + 1);
  if (!a || !b || a->kind != T_IDENT || b->kind != T_IDENT) return 0;
  if (HcTypePrim(p, a->s) || HcTypeNamed(p, a->s)) return 0;
  if (!strcmp(a->s, "return") || !strcmp(a->s, "else")) return 0;
  /* `sizeof x` is an expression that also starts with two identifiers. */
  if (!strcmp(a->s, "sizeof")) return 0;
  return 1;
}

static Ex *new_ex(HcProgram *p, Ek k, int line) {
  Ex *e = (Ex *)HcAlloc(p, sizeof(Ex));
  e->k = k;
  e->line = line;
  return e;
}

static St *new_st(HcProgram *p, Sk k, int line) {
  St *s = (St *)HcAlloc(p, sizeof(St));
  s->k = k;
  s->line = line;
  return s;
}

static void scope_push(Ctx *c, PScope *s) { s->up = c->sc; c->sc = s; }
static void scope_pop(Ctx *c, PScope *s) { c->sc = s->up; }

static void declare_var(Ctx *c, const char *name, HcType *t) {
  PSym *s = (PSym *)HcAlloc(c->p, sizeof(PSym));
  s->name = HcStrDup(c->p, name);
  s->t = t;
  s->next = c->sc->vars;
  c->sc->vars = s;
}

static HcType *find_var(Ctx *c, const char *name) {
  PScope *sc;
  for (sc = c->sc; sc; sc = sc->up) {
    PSym *s;
    for (s = sc->vars; s; s = s->next)
      if (!strcmp(s->name, name)) return s->t;
  }
  return NULL;
}

static Ex *parse_assign(Ctx *c);
static Ex *parse_expr(Ctx *c);
static St *parse_stmt(Ctx *c);
static St *parse_block(Ctx *c);
static HcType *parse_type_spec(Ctx *c);

/* Fold a constant expression: array bounds and case labels need one. */
static I64 const_eval(Ctx *c, Ex *e) {
  switch (e->k) {
    case E_INT: case E_CHAR: return e->i;
    case E_SIZEOF: {
      HcType *t = e->type;
      if (!t) return 0;
      return t->size;
    }
    case E_CAST: return const_eval(c, e->l);
    case E_UN:
      if (e->s[0] == '-') return -const_eval(c, e->l);
      if (e->s[0] == '~') return ~const_eval(c, e->l);
      return !const_eval(c, e->l);
    case E_BIN: {
      I64 a = const_eval(c, e->l), b = const_eval(c, e->r);
      if (!strcmp(e->s, "+")) return a + b;
      if (!strcmp(e->s, "-")) return a - b;
      if (!strcmp(e->s, "*")) return a * b;
      if (!strcmp(e->s, "/")) {
        if (!b) HcError(c->p, "line %d: division by zero in a constant", e->line);
        return a / b;
      }
      if (!strcmp(e->s, "%")) {
        if (!b) HcError(c->p, "line %d: modulo by zero in a constant", e->line);
        return a % b;
      }
      if (!strcmp(e->s, "<<")) return a << b;
      if (!strcmp(e->s, ">>")) return a >> b;
      if (!strcmp(e->s, "&")) return a & b;
      if (!strcmp(e->s, "|")) return a | b;
      if (!strcmp(e->s, "^")) return a ^ b;
      break;
    }
    default: break;
  }
  HcError(c->p, "line %d: expected a constant expression", e->line);
}

/* Type specifier: a primitive, a declared record, or an inline record
 * definition such as `class Node { ... }`. */
static HcType *parse_type_spec(Ctx *c) {
  HcProgram *p = c->p;

  if (is_record_kw(p)) {
    int is_union = !strcmp(cur(p)->s, "union");
    HcType *t;
    advance(p);
    if (cur(p)->kind != T_IDENT)
      HcError(p, "line %d: expected a type name after '%s'", cur(p)->line,
              is_union ? "union" : "class");
    t = HcTypeNamed(p, cur(p)->s);
    if (!t) {
      /* Register it before the body so a member may point at it. */
      t = (HcType *)HcAlloc(p, sizeof(HcType));
      t->k = TY_STRUCT;
      t->name = HcStrDup(p, cur(p)->s);
      t->align = 1;
      t->is_union = is_union;
      t->complete = 0;
      t->next = p->types;
      p->types = t;
    } else if (t->complete) {
      HcError(p, "line %d: '%s' is already defined", cur(p)->line, t->name);
    }
    t->is_union = is_union;
    advance(p);
    if (cur(p)->kind != T_LC)
      HcError(p, "line %d: expected '{' in a %s body", cur(p)->line,
              is_union ? "union" : "class");

    /* Members. Each is `Type declarator;`; the parser's variable scope is
     * not involved because members are not addressable by name here.
     * A member function declaration (`U0 Draw(I64 x, I64 y);`) has no storage
     * and therefore no offset, so it is accepted and skipped: Stage 0 lays out
     * data only, and the front end must still read a real HolyC class. */
    {
      HcField *fields = NULL;
      int n = 0, cap = 0;
      advance(p);
      while (cur(p)->kind != T_RC && cur(p)->kind != T_EOF) {
        HcType *ft = parse_type_spec(c);
        if (cur(p)->kind == T_SEMI) {       /* a nested record, no member */
          advance(p);
          continue;
        }
        for (;;) {
          HcType *mt = ft;
          char *fname;
          while (accept(p, T_STAR)) mt = HcTypePtr(p, mt);
          if (cur(p)->kind != T_IDENT)
            HcError(p, "line %d: expected a member name", cur(p)->line);
          fname = cur(p)->s;
          advance(p);
          if (cur(p)->kind == T_LP) {      /* a method declaration: no storage */
            int depth = 0;
            do {
              if (cur(p)->kind == T_LP) depth++;
              else if (cur(p)->kind == T_RP) depth--;
              advance(p);
            } while (depth > 0 && cur(p)->kind != T_EOF);
            break;
          }
          while (cur(p)->kind == T_LB) {
            I64 n2;
            advance(p);
            n2 = const_eval(c, parse_expr(c));
            expect(p, T_RB, "']'");
            mt = HcTypeArray(p, mt, n2);
          }
          if (n == cap) {
            HcField *grown;
            cap = cap ? cap * 2 : 8;
            grown = (HcField *)HcAlloc(p, sizeof(HcField) * (size_t)cap);
            if (fields && n) memcpy(grown, fields, sizeof(HcField) * (size_t)n);
            fields = grown;
          }
          fields[n].name = fname;
          fields[n].type = mt;
          fields[n].offset = 0;
          n++;
          if (!accept(p, T_COMMA)) break;
        }
        expect(p, T_SEMI, "';' after a class member");
      }
      expect(p, T_RC, "'}'");
      /* The trailing ';' belongs to the declaration that uses this type, not
       * to the type itself, so it is left for the caller. */

      /* Layout: each member aligned to its own alignment, the record to the
       * largest one. A union puts every member at offset 0. */
      {
        int i, off = 0, align = 1;
        for (i = 0; i < n; i++) {
          HcType *mt = fields[i].type;
          int a = mt ? mt->align : 1;
          if (a < 1) a = 1;
          if (a > align) align = a;
          if (t->is_union) {
            fields[i].offset = 0;
            if (mt && mt->size > off) off = mt->size;
          } else {
            off = (off + a - 1) & ~(a - 1);
            fields[i].offset = off;
            off += mt ? mt->size : 0;
          }
        }
        off = (off + align - 1) & ~(align - 1);
        if (off <= 0) off = align;
        t->fields = fields;
        t->nfields = n;
        t->size = off;
        t->align = align;
        t->complete = 1;
      }
    }
    return t;
  }

  if (cur(p)->kind != T_IDENT)
    HcError(p, "line %d: expected a type", cur(p)->line);
  {
    HcType *t = HcTypePrim(p, cur(p)->s);
    if (!t) t = HcTypeNamed(p, cur(p)->s);
    if (!t) HcError(p, "line %d: unknown type '%s'", cur(p)->line, cur(p)->s);
    advance(p);
    return t;
  }
}

/* Declarator: `*`s, a name, then `[N]` suffixes. Returns the full type. */
static HcType *parse_declarator(Ctx *c, HcType *base, char **out_name) {
  HcProgram *p = c->p;
  HcType *t = base;
  while (accept(p, T_STAR)) t = HcTypePtr(p, t);
  if (cur(p)->kind != T_IDENT)
    HcError(p, "line %d: expected a name", cur(p)->line);
  *out_name = cur(p)->s;
  advance(p);
  while (cur(p)->kind == T_LB) {
    I64 n;
    advance(p);
    n = const_eval(c, parse_expr(c));
    expect(p, T_RB, "']'");
    t = HcTypeArray(p, t, n);
  }
  return t;
}

/* Does the token at `pos` begin a type, i.e. is `( ... )` a cast? */
static int looks_like_type(HcProgram *p, int pos) {
  const Token *t = HcTokenAt(p, pos);
  if (!t || t->kind != T_IDENT) return 0;
  if (HcTypePrim(p, t->s)) return 1;
  if (HcTypeNamed(p, t->s)) return 1;
  if (!strcmp(t->s, "class") || !strcmp(t->s, "struct") || !strcmp(t->s, "union"))
    return 1;
  return 0;
}

static Ex *parse_primary(Ctx *c) {
  HcProgram *p = c->p;
  Ex *e;
  Token *t = cur(p);

  switch (t->kind) {
    case T_INT:
      e = new_ex(p, E_INT, t->line);
      e->i = t->i;
      e->type = HcTypePrim(p, "I64");
      advance(p);
      return e;
    case T_FLT:
      e = new_ex(p, E_FLT, t->line);
      e->f = t->f;
      e->type = HcTypePrim(p, "F64");
      advance(p);
      return e;
    case T_CHAR:
      e = new_ex(p, E_CHAR, t->line);
      e->i = t->i;
      e->type = HcTypePrim(p, "I64");
      advance(p);
      return e;
    case T_STR:
      e = new_ex(p, E_STR, t->line);
      e->s = t->s;
      e->type = HcTypePtr(p, HcTypePrim(p, "U8"));
      advance(p);
      return e;
    case T_IDENT:
      /* HolyC constants, not variables */
      if (!strcmp(t->s, "TRUE")) {
        e = new_ex(p, E_INT, t->line);
        e->i = 1;
        e->type = HcTypePrim(p, "I64");
        advance(p);
        return e;
      }
      if (!strcmp(t->s, "FALSE") || !strcmp(t->s, "NULL")) {
        e = new_ex(p, E_INT, t->line);
        e->i = 0;
        e->type = HcTypePrim(p, "I64");
        advance(p);
        return e;
      }
      e = new_ex(p, E_ID, t->line);
      e->s = t->s;
      e->type = find_var(c, t->s);
      advance(p);
      return e;
    case T_LP:
      advance(p);
      e = parse_expr(c);
      expect(p, T_RP, "')'");
      return e;
    default:
      HcError(p, "line %d: unexpected token in expression", t->line);
  }
}

static Ex *parse_unary(Ctx *c) {
  HcProgram *p = c->p;
  Ex *e;
  int line = cur(p)->line;

  if (accept(p, T_MINUS)) {
    e = new_ex(p, E_UN, line); e->s = "-"; e->l = parse_unary(c);
    e->type = e->l->type; return e;
  }
  if (accept(p, T_PLUS))  { return parse_unary(c); }
  if (accept(p, T_NOT))   {
    e = new_ex(p, E_UN, line); e->s = "!"; e->l = parse_unary(c);
    e->type = HcTypePrim(p, "I64"); return e;
  }
  if (accept(p, T_TILDE)) {
    e = new_ex(p, E_UN, line); e->s = "~"; e->l = parse_unary(c);
    e->type = e->l->type; return e;
  }
  if (accept(p, T_AMP)) {
    e = new_ex(p, E_ADDR, line);
    e->l = parse_unary(c);
    e->type = HcTypePtr(p, HcTypeDecay(e->l->type));
    return e;
  }
  if (accept(p, T_STAR)) {
    e = new_ex(p, E_DEREF, line);
    e->l = parse_unary(c);
    if (e->l->type && e->l->type->k == TY_PTR) e->type = e->l->type->base;
    else e->type = HcTypePrim(p, "I64");
    return e;
  }
  if (accept(p, T_INC)) {
    e = new_ex(p, E_PREINC, line);
    e->l = parse_unary(c);
    e->type = e->l->type;
    return e;
  }
  if (accept(p, T_DEC)) {
    e = new_ex(p, E_PREDEC, line);
    e->l = parse_unary(c);
    e->type = e->l->type;
    return e;
  }
  if (is_ident(p, "sizeof")) {
    advance(p);
    e = new_ex(p, E_SIZEOF, line);
    if (cur(p)->kind == T_LP && looks_like_type(p, p->tpos + 1)) {
      advance(p);
      e->type = parse_type_spec(c);
      while (accept(p, T_STAR)) e->type = HcTypePtr(p, e->type);
      expect(p, T_RP, "')' after sizeof type");
    } else {
      e->l = parse_unary(c);
      e->type = e->l->type;
    }
    return e;
  }

  /* C-style cast: (Type)expr, (Type *)expr, ... */
  if (cur(p)->kind == T_LP && looks_like_type(p, p->tpos + 1)) {
    int save = p->tpos;
    HcType *target;
    advance(p);                       /* '(' */
    target = parse_type_spec(c);
    while (accept(p, T_STAR)) target = HcTypePtr(p, target);
    if (cur(p)->kind == T_RP) {
      advance(p);
      e = new_ex(p, E_CAST, line);
      e->type = target;
      e->l = parse_unary(c);
      return e;
    }
    p->tpos = save;                   /* not a cast after all */
  }

  e = parse_primary(c);

  /* postfix: call, index, member, increment */
  for (;;) {
    if (cur(p)->kind == T_LP) {
      Ex *call = new_ex(p, E_CALL, line);
      advance(p);
      call->l = e;
      if (cur(p)->kind != T_RP) {
        Ex **tail = &call->args;
        for (;;) {
          *tail = parse_assign(c);
          tail = &(*tail)->next;
          if (!accept(p, T_COMMA)) break;
        }
      }
      expect(p, T_RP, "')' after call arguments");
      call->type = NULL;
      if (e->k == E_ID) {
        Fun *f = HcFindFun(p, e->s);
        if (f) call->type = f->ret;
      }
      e = call;
      continue;
    }
    if (cur(p)->kind == T_LB) {
      Ex *ix = new_ex(p, E_INDEX, line);
      advance(p);
      ix->l = e;
      ix->r = parse_expr(c);
      expect(p, T_RB, "']'");
      if (e->type && e->type->k == TY_ARRAY) ix->type = e->type->base;
      else if (e->type && e->type->k == TY_PTR) ix->type = e->type->base;
      else ix->type = HcTypePrim(p, "I64");
      e = ix;
      continue;
    }
    if (cur(p)->kind == T_DOT || cur(p)->kind == T_ARROW) {
      int arrow = cur(p)->kind == T_ARROW;
      Ex *m = new_ex(p, arrow ? E_ARROW : E_MEMBER, line);
      HcType *bt = e->type;
      HcField *fld;
      advance(p);
      if (cur(p)->kind != T_IDENT)
        HcError(p, "line %d: expected a member name after '%s'", cur(p)->line,
                arrow ? "->" : ".");
      m->s = cur(p)->s;
      advance(p);
      if (arrow) {
        if (bt && bt->k == TY_PTR) bt = bt->base;
        else if (bt && bt->k == TY_ARRAY) bt = bt->base;
        else bt = NULL;
      }
      fld = bt ? HcTypeField(bt, m->s) : NULL;
      if (!fld)
        HcError(p, "line %d: no member '%s' in that type", cur(p)->line, m->s);
      m->i = fld->offset;
      m->type = fld->type;
      m->l = e;
      e = m;
      continue;
    }
    if (cur(p)->kind == T_INC) {
      Ex *q = new_ex(p, E_POSTINC, line);
      advance(p);
      q->l = e;
      q->type = e->type;
      e = q;
      continue;
    }
    if (cur(p)->kind == T_DEC) {
      Ex *q = new_ex(p, E_POSTDEC, line);
      advance(p);
      q->l = e;
      q->type = e->type;
      e = q;
      continue;
    }
    break;
  }
  return e;
}

typedef struct { Tk kind; const char *op; int prec; } OpInfo;

static const OpInfo kOps[] = {
  {T_STAR, "*", 10}, {T_SLASH, "/", 10}, {T_PERCENT, "%", 10},
  {T_PLUS, "+", 9}, {T_MINUS, "-", 9},
  {T_SHL, "<<", 8}, {T_SHR, ">>", 8},
  {T_LT, "<", 7}, {T_LE, "<=", 7}, {T_GT, ">", 7}, {T_GE, ">=", 7},
  {T_EQ, "==", 6}, {T_NE, "!=", 6},
  {T_AMP, "&", 5}, {T_CARET, "^", 4}, {T_PIPE, "|", 3},
  {T_ANDAND, "&&", 2}, {T_OROR, "||", 1},
  {T_EOF, NULL, 0}
};

/* Result type of `a op b`, with C's pointer arithmetic rules. */
static HcType *bin_type(HcProgram *p, Ex *l, Ex *r, const char *op) {
  HcType *lt = l->type, *rt = r->type;
  int lptr = lt && (lt->k == TY_PTR), rptr = rt && (rt->k == TY_PTR);

  if (!strcmp(op, "+")) {
    if (lptr) return lt;
    if (rptr) return rt;
  } else if (!strcmp(op, "-")) {
    if (lptr && rptr) return HcTypePrim(p, "I64");
    if (lptr) return lt;
  } else if (!strcmp(op, "==") || !strcmp(op, "!=") || !strcmp(op, "<") ||
             !strcmp(op, "<=") || !strcmp(op, ">") || !strcmp(op, ">=") ||
             !strcmp(op, "&&") || !strcmp(op, "||")) {
    return HcTypePrim(p, "I64");
  }
  if (lt && lt->k == TY_FLT) return lt;
  if (rt && rt->k == TY_FLT) return rt;
  if (lt && lt->k == TY_INT && !lt->sign) return lt;
  if (rt && rt->k == TY_INT && !rt->sign) return rt;
  return HcTypePrim(p, "I64");
}

static Ex *parse_bin(Ctx *c, int minprec) {
  HcProgram *p = c->p;
  Ex *l = parse_unary(c);
  for (;;) {
    int i, prec = 0;
    const char *op = NULL;
    for (i = 0; kOps[i].op; i++)
      if (kOps[i].kind == cur(p)->kind) { prec = kOps[i].prec; op = kOps[i].op; break; }
    if (!op || prec < minprec) break;
    {
      int line = cur(p)->line;
      Ex *e;
      advance(p);
      e = new_ex(p, E_BIN, line);
      e->s = (char *)op;
      e->l = l;
      e->r = parse_bin(c, prec + 1);
      e->type = bin_type(p, e->l, e->r, op);
      l = e;
    }
  }
  return l;
}

static Ex *parse_ternary(Ctx *c) {
  HcProgram *p = c->p;
  Ex *cond = parse_bin(c, 1);
  if (cur(p)->kind == T_QUESTION) {
    Ex *e = new_ex(p, E_TERNARY, cur(p)->line);
    int line = cur(p)->line;
    advance(p);
    e->l = cond;
    e->r = parse_assign(c);
    if (!accept(p, T_COLON))
      HcError(p, "line %d: expected ':' in a ?: expression", line);
    e->c = parse_assign(c);
    e->type = e->r->type ? e->r->type : e->c->type;
    return e;
  }
  return cond;
}

static Ex *parse_assign(Ctx *c) {
  HcProgram *p = c->p;
  Ex *l = parse_ternary(c);
  Tk k = cur(p)->kind;
  if (k == T_ASSIGN || k == T_PLUSEQ || k == T_MINUSEQ || k == T_STAREQ ||
      k == T_SLASHEQ || k == T_PERCENTEQ) {
    Ex *e = new_ex(p, E_ASSIGN, cur(p)->line);
    switch (k) {
      case T_ASSIGN:    e->s = "="; break;
      case T_PLUSEQ:    e->s = "+="; break;
      case T_MINUSEQ:   e->s = "-="; break;
      case T_STAREQ:    e->s = "*="; break;
      case T_SLASHEQ:   e->s = "/="; break;
      default:          e->s = "%="; break;
    }
    advance(p);
    e->l = l;
    e->r = parse_assign(c);
    e->type = l->type ? l->type : e->r->type;
    return e;
  }
  return l;
}

static Ex *parse_expr(Ctx *c) { return parse_assign(c); }

/* One declared name: type, name, optional initializer. */
static St *parse_one_decl(Ctx *c, HcType *base) {
  HcProgram *p = c->p;
  St *d = new_st(p, S_DECL, cur(p)->line);
  char *name = NULL;
  d->type = parse_declarator(c, base, &name);
  d->name = name;
  if (accept(p, T_ASSIGN)) {
    if (cur(p)->kind == T_LC) {
      /* Brace initializer, for an array or a class. Elements are stored in a
       * chain on `args`; nested braces are rejected rather than half-handled. */
      Ex *init = new_ex(p, E_INIT, cur(p)->line);
      Ex **tail = &init->args;
      init->type = d->type;
      advance(p);
      while (cur(p)->kind != T_RC && cur(p)->kind != T_EOF) {
        *tail = parse_assign(c);
        tail = &(*tail)->next;
        if (!accept(p, T_COMMA)) break;
      }
      expect(p, T_RC, "'}' after an initializer list");
      d->e = init;
    } else {
      d->e = parse_assign(c);
    }
  }
  declare_var(c, name, d->type);
  return d;
}

static St *parse_decl(Ctx *c, HcType *base) {
  HcProgram *p = c->p;
  St *head = parse_one_decl(c, base);
  St *last = head;
  while (accept(p, T_COMMA)) {
    St *d = parse_one_decl(c, base);
    last->body = d;
    last = d;
  }
  expect(p, T_SEMI, "';' after declaration");
  return head;
}

static St *parse_block(Ctx *c) {
  HcProgram *p = c->p;
  PScope scope;
  St *b = new_st(p, S_BLOCK, cur(p)->line), **tail = &b->body;

  memset(&scope, 0, sizeof(scope));
  expect(p, T_LC, "'{'");
  scope_push(c, &scope);
  while (cur(p)->kind != T_RC && cur(p)->kind != T_EOF) {
    *tail = parse_stmt(c);
    tail = &(*tail)->next;
  }
  scope_pop(c, &scope);
  expect(p, T_RC, "'}'");
  return b;
}

/* switch body: a brace list of `case C:` / `dft:` labels and statements. */
static St *parse_switch_body(Ctx *c) {
  HcProgram *p = c->p;
  St *sw = NULL;
  St *curcase = NULL;
  St *head = new_st(p, S_BLOCK, cur(p)->line);
  St **tail = &head->body;
  (void)sw;

  expect(p, T_LC, "'{'");
  while (cur(p)->kind != T_RC && cur(p)->kind != T_EOF) {
    int is_case = is_ident(p, "case");
    int is_dft = is_ident(p, "dft") || is_ident(p, "default");
    if (is_case || is_dft) {
      St *cs = new_st(p, S_CASE, cur(p)->line);
      advance(p);
      if (is_case) cs->e = parse_ternary(c);
      if (!accept(p, T_COLON))
        HcError(p, "line %d: expected ':' after case label", cur(p)->line);
      /* case labels form a chain on the switch statement itself */
      if (!curcase) head->cases = cs;
      else curcase->next = cs;
      curcase = cs;
      continue;
    }
    if (!curcase)
      HcError(p, "line %d: statement before the first case label", cur(p)->line);
    {
      St *st = parse_stmt(c);
      St **ct = &curcase->body;
      while (*ct) ct = &(*ct)->next;
      *ct = st;
    }
    (void)tail;
  }
  expect(p, T_RC, "'}'");
  return head;
}

static St *parse_stmt(Ctx *c) {
  HcProgram *p = c->p;
  int line = cur(p)->line;

  if (cur(p)->kind == T_LC) return parse_block(c);

  if (accept(p, T_SEMI)) return new_st(p, S_BLOCK, line);   /* empty statement */

  if (is_record_kw(p) || is_type_start(p)) {
    HcType *t = parse_type_spec(c);
    if (cur(p)->kind == T_SEMI) {      /* a record declaration, no variable */
      advance(p);
      return new_st(p, S_BLOCK, line);
    }
    return parse_decl(c, t);
  }

  if (looks_like_undeclared_decl(p))
    HcError(p, "line %d: unknown type '%s' (declare the class before using it)",
            line, cur(p)->s);

  if (accept_ident(p, "if")) {
    St *s = new_st(p, S_IF, line);
    expect(p, T_LP, "'(' after if");
    s->e = parse_expr(c);
    expect(p, T_RP, "')' after if condition");
    s->body = parse_stmt(c);
    if (accept_ident(p, "else")) s->els = parse_stmt(c);
    return s;
  }

  if (accept_ident(p, "while")) {
    St *s = new_st(p, S_WHILE, line);
    expect(p, T_LP, "'(' after while");
    s->e = parse_expr(c);
    expect(p, T_RP, "')' after while condition");
    s->body = parse_stmt(c);
    return s;
  }

  if (accept_ident(p, "do")) {
    St *s = new_st(p, S_DO, line);
    s->body = parse_stmt(c);
    if (!accept_ident(p, "while"))
      HcError(p, "line %d: expected 'while' after do-body", cur(p)->line);
    expect(p, T_LP, "'(' after while");
    s->e = parse_expr(c);
    expect(p, T_RP, "')' after do-while condition");
    expect(p, T_SEMI, "';' after do-while");
    return s;
  }

  if (accept_ident(p, "for")) {
    St *s = new_st(p, S_FOR, line);
    PScope scope;
    memset(&scope, 0, sizeof(scope));
    scope_push(c, &scope);
    expect(p, T_LP, "'(' after for");
    if (cur(p)->kind != T_SEMI) {
      if (is_record_kw(p) || is_type_start(p)) {
        HcType *t = parse_type_spec(c);
        s->init = parse_decl(c, t);
      } else {
        s->init = new_st(p, S_EXPR, cur(p)->line);
        s->init->e = parse_expr(c);
        expect(p, T_SEMI, "';' in for-init");
      }
    } else {
      advance(p);
    }
    if (cur(p)->kind != T_SEMI) s->e = parse_expr(c);
    expect(p, T_SEMI, "';' in for-condition");
    if (cur(p)->kind != T_RP) {
      s->step = new_st(p, S_EXPR, cur(p)->line);
      s->step->e = parse_expr(c);
    }
    expect(p, T_RP, "')' after for");
    s->body = parse_stmt(c);
    scope_pop(c, &scope);
    return s;
  }

  if (accept_ident(p, "switch")) {
    St *s = new_st(p, S_SWITCH, line);
    St *body;
    expect(p, T_LP, "'(' after switch");
    s->e = parse_expr(c);
    expect(p, T_RP, "')' after switch selector");
    body = parse_switch_body(c);
    s->cases = body->cases;
    return s;
  }

  if (accept_ident(p, "return")) {
    St *s = new_st(p, S_RETURN, line);
    if (cur(p)->kind != T_SEMI) s->e = parse_expr(c);
    expect(p, T_SEMI, "';' after return");
    return s;
  }

  if (accept_ident(p, "break")) {
    St *s = new_st(p, S_BREAK, line);
    expect(p, T_SEMI, "';' after break");
    return s;
  }

  if (accept_ident(p, "continue")) {
    St *s = new_st(p, S_CONTINUE, line);
    expect(p, T_SEMI, "';' after continue");
    return s;
  }

  /* HolyC: a statement beginning with a string literal prints it.
   *   "Hello\n";            -> Print("Hello\n");
   *   "%d\n",x;             -> Print("%d\n",x);
   */
  if (cur(p)->kind == T_STR) {
    St *s = new_st(p, S_PRINT, line);
    Ex **tail = &s->e;
    *tail = parse_assign(c);
    tail = &(*tail)->next;
    while (accept(p, T_COMMA)) {
      *tail = parse_assign(c);
      tail = &(*tail)->next;
    }
    expect(p, T_SEMI, "';' after print statement");
    return s;
  }

  {
    St *s = new_st(p, S_EXPR, line);
    s->e = parse_expr(c);
    expect(p, T_SEMI, "';' after expression");
    return s;
  }
}

/* A function definition: `Type [*] Name ( params ) { body }`. */
static Fun *parse_function(Ctx *c, HcType *ret, const char *name) {
  HcProgram *p = c->p;
  Fun *f = (Fun *)HcAlloc(p, sizeof(Fun));
  PScope scope;
  HcType **types = NULL;
  char **names = NULL;
  int n = 0, cap = 0;

  f->name = (char *)name;
  f->ret = ret;

  memset(&scope, 0, sizeof(scope));
  advance(p);                        /* '(' */
  if (cur(p)->kind != T_RP) {
    for (;;) {
      HcType *pt;
      char *pname;
      if (cur(p)->kind != T_IDENT)
        HcError(p, "line %d: expected a parameter type", cur(p)->line);
      pt = parse_type_spec(c);
      pt = parse_declarator(c, pt, &pname);
      if (n == cap) {
        HcType **nt;
        char **nn;
        cap = cap ? cap * 2 : 8;
        nt = (HcType **)realloc(types, sizeof(HcType *) * (size_t)cap);
        if (!nt) HcError(p, "out of memory");
        types = nt;
        nn = (char **)realloc(names, sizeof(char *) * (size_t)cap);
        if (!nn) HcError(p, "out of memory");
        names = nn;
      }
      types[n] = pt;
      names[n++] = pname;
      if (!accept(p, T_COMMA)) break;
    }
  }
  expect(p, T_RP, "')' after parameters");

  if (cur(p)->kind != T_LC) {
    free(types);
    free(names);
    HcError(p, "line %d: function '%s' has no body (prototypes are not supported)",
            cur(p)->line, name);
  }

  f->nparams = n;
  if (n) {
    f->params = (char **)HcAlloc(p, sizeof(char *) * (size_t)n);
    f->param_types = (HcType **)HcAlloc(p, sizeof(HcType *) * (size_t)n);
    {
      int i;
      for (i = 0; i < n; i++) {
        f->params[i] = names[i];
        f->param_types[i] = types[i];
      }
    }
  }
  free(types);
  free(names);

  {
    HcType *saved_ret = c->ret;
    int saved_in = c->in_fun;
    int i;
    c->ret = ret;
    c->in_fun = 1;
    scope_push(c, &scope);
    for (i = 0; i < n; i++) declare_var(c, f->params[i], f->param_types[i]);
    f->body = parse_block(c);
    scope_pop(c, &scope);
    c->ret = saved_ret;
    c->in_fun = saved_in;
  }
  return f;
}

Fun *HcParse(HcProgram *p, const char *filename, St **first_new_top) {
  Ctx c;
  St *first = NULL;
  St **top_tail;
  PScope gscope;

  if (!p) return NULL;
  p->file = filename;
  p->in_parse = 1;
  p->err_at_eof = 0;
  p->tpos = 0;

  memset(&c, 0, sizeof(c));
  memset(&gscope, 0, sizeof(gscope));
  c.p = p;
  c.sc = NULL;
  scope_push(&c, &gscope);      /* the global scope is the root */

  top_tail = p->top_tail;

  while (cur(p)->kind != T_EOF) {
    if (accept(p, T_SEMI)) continue;

    /* A record definition has a side effect (it registers a type), so it is
     * parsed exactly once and never rewound. */
    if (is_record_kw(p)) {
      HcType *base = parse_type_spec(&c);
      if (cur(p)->kind == T_SEMI) { advance(p); continue; }
      {
        St *s = parse_decl(&c, base);
        *top_tail = s;
        top_tail = &s->next;
        if (!first) first = s;
      }
      continue;
    }

    /* A primitive or already-declared type may start a function definition, a
     * declaration or a statement; looking it up twice is harmless, so the
     * function-definition probe can rewind. */
    if (is_type_start(p)) {
      int save = p->tpos;
      HcType *base = parse_type_spec(&c);
      if (cur(p)->kind == T_STAR || cur(p)->kind == T_IDENT) {
        int save2 = p->tpos;
        HcType *rt = base;
        char *name = NULL;
        while (accept(p, T_STAR)) rt = HcTypePtr(p, rt);
        if (cur(p)->kind == T_IDENT) {
          name = cur(p)->s;
          advance(p);
          if (cur(p)->kind == T_LP) {
            Fun *f = parse_function(&c, rt, name);
            f->next = p->funs;
            p->funs = f;
            continue;
          }
        }
        p->tpos = save2;
      }
      p->tpos = save;
    }

    {
      St *s = parse_stmt(&c);
      *top_tail = s;
      top_tail = &s->next;
      if (!first) first = s;
    }
  }

  p->top_tail = top_tail;
  p->in_parse = 0;
  p->cur_line = cur(p)->line;
  if (first_new_top) *first_new_top = first;
  return p->funs;
}

Fun *HcLoad(HcProgram *p, const char *src, const char *filename,
            St **first_new_top) {
  HcLex(p, src, filename);
  return HcParse(p, filename, first_new_top);
}

Fun *HcFindFun(HcProgram *p, const char *name) {
  Fun *f;
  if (!p || !name) return NULL;
  for (f = p->funs; f; f = f->next)
    if (!strcmp(f->name, name)) return f;
  return NULL;
}

/* ------------------------------------------------------------------ */
/* brace counter                                                       */
/* ------------------------------------------------------------------ */

int HcBraceDepth(const char *text) {
  int depth = 0;
  const char *q = text;

  if (!text) return 0;

  while (*q) {
    if (*q == '\n') { q++; continue; }
    if (q[0] == '/' && q[1] == '/') { while (*q && *q != '\n') q++; continue; }
    if (q[0] == '/' && q[1] == '*') {
      q += 2;
      while (*q && !(q[0] == '*' && q[1] == '/')) q++;
      if (*q) q += 2;
      continue;
    }
    if (*q == '#' && (q == text || q[-1] == '\n')) {
      while (*q && *q != '\n') q++;
      continue;
    }
    if (*q == '"') {
      q++;
      while (*q && *q != '"') { if (*q == '\\' && q[1]) q++; q++; }
      if (*q) q++;
      continue;
    }
    if (*q == '\'') {
      q++;
      while (*q && *q != '\'') { if (*q == '\\' && q[1]) q++; q++; }
      if (*q) q++;
      continue;
    }
    if (*q == '$') {
      q++;
      while (*q && *q != '$') q++;
      if (*q) q++;
      continue;
    }
    if (*q == '{') { depth++; q++; continue; }
    if (*q == '}') { depth--; q++; continue; }
    q++;
  }
  return depth;
}
