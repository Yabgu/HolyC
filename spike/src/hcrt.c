/* hcrt.c -- Phase 0 host runtime for the standalone HolyC compiler.
 *
 * Bounded scope: exactly the symbols in docs/PLAN.md section 2 that are leaf
 * utilities. Not implemented here on purpose, because they are not leaves:
 *   Call, ExeCmdLine, SysSymImportsResolve, PutSrcLink, DolDoc.
 * Those are Phase 3 design work.
 */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
/* -std=c99 defines __STRICT_ANSI__, which hides POSIX declarations.
   This must precede every system header. */
#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700          /* realpath */
#endif
#include "hcrt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <sys/stat.h>

#if defined(_WIN32)
#include <io.h>
#include <direct.h>
#define access _access
#ifndef F_OK
#define F_OK 0
#endif
#else
#include <unistd.h>
#include <limits.h>
#endif

#define ALLOC_HDR 16

static U8 *alloc_impl(I64 size, Bool zero) {
  I64 *h;
  U8  *p;
  if (size < 0) return NULL;
  h = (I64 *)malloc((size_t)(size + ALLOC_HDR));
  if (!h) return NULL;
  h[0] = size;   /* read back by MSize2 */
  h[1] = 0;
  p = (U8 *)h + ALLOC_HDR;
  if (zero) memset(p, 0, (size_t)size);
  return p;
}

U8 *MAlloc(I64 size, CTask *mem_task) { (void)mem_task; return alloc_impl(size, FALSE); }
U8 *CAlloc(I64 size, CTask *mem_task) { (void)mem_task; return alloc_impl(size, TRUE); }
void Free(U8 *addr) { if (addr) free((U8 *)addr - ALLOC_HDR); }
I64 MSize2(U8 *addr) { if (!addr) return 0; return ((I64 *)((U8 *)addr - ALLOC_HDR))[0]; }

U8 *StrNew(U8 *src) {
  I64 n;
  U8 *res;
  if (!src) return NULL;
  n = (I64)strlen((char *)src) + 1;
  res = MAlloc(n, NULL);
  if (res) memcpy(res, src, (size_t)n);
  return res;
}

U8 *AStrNew(U8 *src) { return StrNew(src); }

U8 *MAllocIdent(U8 *src, CTask *mem_task) {
  I64 n;
  U8 *res;
  (void)mem_task;
  if (!src) return NULL;
  n = MSize2(src);
  res = MAlloc(n, NULL);
  if (res) memcpy(res, src, (size_t)n);
  return res;
}

void MemCpy(U8 *dst, U8 *src, I64 cnt) {
  if (cnt > 0) memmove(dst, src, (size_t)cnt);
}

void MemSet(U8 *dst, I64 val, I64 cnt) {
  if (cnt > 0) memset(dst, (int)val, (size_t)cnt);
}

void MemSetI64(U8 *dst, I64 val, I64 cnt) {
  I64 i;
  for (i = 0; i < cnt; i++) ((I64 *)dst)[i] = val;
}

/* ---------------- queues ---------------- */

static U8 **qn(U8 *e) { return (U8 **)e; }
static U8 **qp(U8 *e) { return ((U8 **)e) + 1; }

void QueInit(U8 *head) {
  *qn(head) = head;
  *qp(head) = head;
}

void QueIns(U8 *entry, U8 *pred) {
  U8 *succ = *qn(pred);
  *qn(entry) = succ;
  *qp(entry) = pred;
  *qn(pred)  = entry;
  *qp(succ)  = entry;
}

void QueRem(U8 *entry) {
  U8 *p = *qp(entry);
  U8 *s = *qn(entry);
  *qn(p) = s;
  *qp(s) = p;
}

void QueDel(CQue *head, Bool querem) {
  CQue *q = head->next, *q1;
  while (q != head) {
    q1 = q->next;
    if (querem) QueRem((U8 *)q);
    Free((U8 *)q);
    q = q1;
  }
}

I64 LinkedLstSize(U8 **_lst) {
  I64 res = 0;
  while (_lst) {
    res += MSize2((U8 *)_lst);
    _lst = (U8 **)*_lst;
  }
  return res;
}

void LinkedLstDel(U8 **_lst) {
  U8 **tmpl;
  while (_lst) {
    tmpl = (U8 **)*_lst;
    Free((U8 *)_lst);
    _lst = tmpl;
  }
}

/* ---------------- strings ---------------- */

I64 StrLen(U8 *st) { return st ? (I64)strlen((char *)st) : 0; }
I64 StrCmp(U8 *s1, U8 *s2) { return (I64)strcmp((char *)s1, (char *)s2); }
#if defined(_WIN32)
#define str_icmp _stricmp
#else
#include <strings.h>               /* strcasecmp */
#define str_icmp strcasecmp
#endif

I64 StrIMatch(U8 *s1, U8 *s2) { return (I64)str_icmp((char *)s1, (char *)s2); }

I64 StrOcc(U8 *st, U8 ch) {
  I64 n = 0;
  if (!st) return 0;
  while (*st) { if (*st == ch) n++; st++; }
  return n;
}

U8 *StrCpy(U8 *dst, U8 *src) { return (U8 *)strcpy((char *)dst, (char *)src); }

U8 *StrPrint(U8 *dst, U8 *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsprintf((char *)dst, (char *)fmt, ap);
  va_end(ap);
  return dst;
}

U8 *CatPrint(U8 *dst, U8 *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsprintf((char *)dst + strlen((char *)dst), (char *)fmt, ap);
  va_end(ap);
  return dst;
}

U8 *MStrPrint(U8 *fmt, ...) {
  va_list ap;
  int n;
  U8 *res;
  va_start(ap, fmt);
  n = vsnprintf(NULL, 0, (char *)fmt, ap);
  va_end(ap);
  if (n < 0) return NULL;
  res = MAlloc((I64)n + 1, NULL);
  if (!res) return NULL;
  va_start(ap, fmt);
  vsnprintf((char *)res, (size_t)n + 1, (char *)fmt, ap);
  va_end(ap);
  return res;
}

/* ADAPTED: substitutes %s from argv only; other conversions are copied
 * verbatim. Good enough for ExePrint-style text assembly, nothing more. */
U8 *StrPrintJoin(U8 *dst, U8 *fmt, I64 argc, U8 **argv) {
  char *d = (char *)dst;
  char *f = (char *)fmt;
  I64   a = 0;
  while (*f) {
    if (f[0] == '%' && f[1] == 's') {
      if (a < argc && argv && argv[a]) {
        size_t n = strlen((char *)argv[a]);
        memcpy(d, argv[a], n);
        d += n;
        a++;
      }
      f += 2;
    } else {
      *d++ = *f++;
    }
  }
  *d = 0;
  return dst;
}

void Print(U8 *fmt, ...)    { va_list ap; va_start(ap, fmt); vfprintf(stdout, (char *)fmt, ap); va_end(ap); }
void PrintWarn(U8 *fmt, ...){ va_list ap; fprintf(stdout, "Warn: "); va_start(ap, fmt); vfprintf(stdout, (char *)fmt, ap); va_end(ap); }
void PrintErr(U8 *fmt, ...) { va_list ap; fprintf(stderr, "Err: ");  va_start(ap, fmt); vfprintf(stderr, (char *)fmt, ap); va_end(ap); }

/* ---------------- files ---------------- */

U8 *FileRead(U8 *filename, I64 *_size, I64 *_attr) {
  FILE *f;
  long  n;
  U8   *buf;
  if (_attr) *_attr = 0;
  if (_size) *_size = 0;
  f = fopen((char *)filename, "rb");
  if (!f) return NULL;
  fseek(f, 0, SEEK_END);
  n = ftell(f);
  fseek(f, 0, SEEK_SET);
  if (n < 0) { fclose(f); return NULL; }
  buf = MAlloc((I64)n + 1, NULL);
  if (!buf) { fclose(f); return NULL; }
  if (n > 0 && fread(buf, 1, (size_t)n, f) != (size_t)n) {
    fclose(f);
    Free(buf);
    return NULL;
  }
  buf[n] = 0;
  fclose(f);
  if (_size) *_size = (I64)n;
  return buf;
}

I64 FileWrite(U8 *filename, U8 *fbuf, I64 size) {
  FILE *f = fopen((char *)filename, "wb");
  size_t w;
  if (!f) return -1;
  w = size > 0 ? fwrite(fbuf, 1, (size_t)size, f) : 0;
  fclose(f);
  return (I64)w;
}

static Bool has_ext(const char *name) {
  const char *dot = strrchr(name, '.');
  const char *sep1 = strrchr(name, '/');
  const char *sep2 = strrchr(name, '\\');
  const char *sep = (sep1 > sep2) ? sep1 : sep2;
  if (!dot) return FALSE;
  if (sep && dot < sep) return FALSE;
  return dot != name;   /* ".gitignore" is not an extension */
}

U8 *ExtDft(U8 *name, U8 *dft) {
  if (has_ext((char *)name)) return StrNew(name);
  return MStrPrint((U8 *)"%s.%s", (char *)name, (char *)dft);
}

U8 *ExtChg(U8 *name, U8 *ext) {
  const char *s = (char *)name;
  const char *dot = strrchr(s, '.');
  const char *sep1 = strrchr(s, '/');
  const char *sep2 = strrchr(s, '\\');
  const char *sep = (sep1 > sep2) ? sep1 : sep2;
  size_t keep;
  if (!dot || (sep && dot < sep) || dot == s) return MStrPrint((U8 *)"%s.%s", s, (char *)ext);
  keep = (size_t)(dot - s);
  return MStrPrint((U8 *)"%.*s.%s", (int)keep, s, (char *)ext);
}

U8 *FileNameAbs(U8 *name) {
  char buf[4096];
#if defined(_WIN32)
  if (!_fullpath(buf, (char *)name, sizeof(buf))) return StrNew(name);
#else
  if (!realpath((char *)name, buf)) return StrNew(name);
#endif
  return StrNew((U8 *)buf);
}

Bool DirFile(U8 *name) { return access((char *)name, F_OK) == 0; }

/* ---------------- hash ---------------- */

static U64 hash_str(const char *s) {
  U64 h = 1469598103934665603ULL;
  while (*s) { h ^= (U8)*s++; h *= 1099511628211ULL; }
  return h;
}

CHashTable *HashTableNew(I64 size, CTask *mem_task) {
  I64 n = 8;
  CHashTable *t;
  (void)mem_task;
  if (size > 8) { while (n < size) n <<= 1; }
  t = (CHashTable *)CAlloc((I64)sizeof(CHashTable), NULL);
  if (!t) return NULL;
  t->mask  = n - 1;
  t->table = (CHashGeneric **)CAlloc((I64)sizeof(CHashGeneric *) * n, NULL);
  if (!t->table) { Free((U8 *)t); return NULL; }
  QueInit((U8 *)t);
  return t;
}

CHashGeneric *HashTableAdd(CHashTable *table, U8 *str, I64 type) {
  U64 b;
  CHashGeneric *h;
  if (!table || !str) return NULL;
  h = (CHashGeneric *)CAlloc((I64)sizeof(CHashGeneric), NULL);
  if (!h) return NULL;
  h->str     = StrNew(str);
  h->type    = (U8)type;
  h->use_cnt = 1;
  b = hash_str((char *)str) & (U64)table->mask;
  h->next = table->table[b];
  h->last = NULL;
  if (h->next) h->next->last = h;
  table->table[b] = h;
  return h;
}

CHashGeneric *HashFind(CHashTable *table, U8 *str) {
  CHashGeneric *h;
  if (!table || !str) return NULL;
  h = table->table[hash_str((char *)str) & (U64)table->mask];
  while (h) {
    if (!strcmp((char *)h->str, (char *)str)) return h;
    h = h->next;
  }
  return NULL;
}

void HashDel(CHashGeneric *tmph) {
  if (!tmph) return;
  Free(tmph->str);
  Free((U8 *)tmph);
}

void HashTableDel(CHashTable *table) {
  I64 i;
  CHashGeneric *h, *h1;
  if (!table) return;
  for (i = 0; i <= table->mask; i++) {
    h = table->table[i];
    while (h) { h1 = h->next; HashDel(h); h = h1; }
  }
  Free((U8 *)table->table);
  Free((U8 *)table);
}

I64 HashTypeNum(CHashGeneric *tmph) { return tmph ? (I64)tmph->type : 0; }

/* ---------------- bits and math ---------------- */

I64 Bsf(I64 val) { I64 i; for (i = 0; i < 64; i++) if (val & ((I64)1 << i)) return i; return 64; }
I64 Bsr(I64 val) { I64 i; for (i = 63; i >= 0; i--) if (val & ((I64)1 << i)) return i; return -1; }

I64 Bts(I64 *val, I64 bit) {
  I64 old = (*val >> bit) & 1;
  *val |= (I64)1 << bit;
  return old;
}

I64 Btr(I64 *val, I64 bit) {
  I64 old = (*val >> bit) & 1;
  *val &= ~((I64)1 << bit);
  return old;
}

void SwapI64(I64 *a, I64 *b) { I64 t = *a; *a = *b; *b = t; }

I64 MinI64(I64 a, I64 b) { return a < b ? a : b; }
I64 MaxI64(I64 a, I64 b) { return a > b ? a : b; }
I64 ClampI64(I64 v, I64 lo, I64 hi) { return v < lo ? lo : (v > hi ? hi : v); }

I64 CeilU64(U64 v) {
  U64 i;
  if (!v) return 0;
  i = 1;
  while (i < v) i <<= 1;
  return (I64)i;
}
