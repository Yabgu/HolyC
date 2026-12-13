/* hc_interp.c -- the reference interpreter.
 *
 * Semantics are the definition the JIT is held to: integer/float/pointer
 * values, per-call scopes, HolyC's implicit string Print statement, and the
 * builtin set. Errors go through HcError() so the caller decides whether they
 * abort (one-shot CLI) or are caught (REPL).
 *
 * Variables live in real host memory, addressed by an HcType. A pointer value
 * is therefore an actual address, which is what lets `&x`, `p[i]`,
 * `ptr->field`, `(U8 *)p` and a U8 * passed to a runtime builtin mean exactly
 * what they mean in compiled code.
 *
 * State split:
 *   HcProgram -- AST, types, strings, diagnostics (immutable while executing)
 *   HcInterp  -- globals, control state, recursion depth, argv
 */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "hc_interp.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* scopes                                                              */
/* ------------------------------------------------------------------ */

typedef struct HcVar {
  char   *name;
  HcType *type;
  U8     *addr;
} HcVar;

/* Every byte a scope hands out, so teardown is a list walk. `n` is the byte
 * count for heap blocks tracked through the interpreter (0 for scope blocks,
 * which the scope frees wholesale). */
typedef struct HcMem { void *p; I64 n; struct HcMem *next; } HcMem;

typedef struct HcScope {
  HcVar   *v;
  int      n, cap;
  HcMem   *owned;
  struct HcScope *up;
} HcScope;

typedef enum { C_OK = 0, C_RETURN, C_BREAK, C_CONTINUE } HcCtl;

struct HcInterp {
  HcProgram *p;
  HcScope   *globals;    /* owned, freed on reset */
  HcScope   *sc;         /* current scope chain (points into a call) */
  HcCtl      ctl;
  HcVal      ret;
  HcType    *ret_type;   /* declared return type of the running function */
  int        globals_ready;
  int        depth;
  int        max_depth;

  /* argv for Main(argc, argv): one malloc block, freed on reset */
  void  *argv_block;
  I64    argv_bytes;
  int    argc;
  char **argv;

  /* Memory handed out by MAlloc/CAlloc/StrNew/MStrPrint/FileRead, so a
   * dereference can be checked before it happens. */
  HcMem *heap;

  /* optional native-call escape: lets a shell dispatch a callee to compiled
   * code. Returning 0 means "not handled; interpret it". */
  HcNativeCallFn native;
  void          *native_ctx;
};

/* ------------------------------------------------------------------ */
/* values                                                              */
/* ------------------------------------------------------------------ */

HcVal HcValInt(I64 i)    { HcVal v; v.k = V_INT; v.i = i; v.f = (double)i; v.s = NULL; v.type = NULL; return v; }
HcVal HcValFlt(double f) { HcVal v; v.k = V_FLT; v.f = f; v.i = (I64)f;  v.s = NULL; v.type = NULL; return v; }
HcVal HcValStr(char *s)  { HcVal v; v.k = V_STR; v.s = s; v.i = (I64)(U8 *)s; v.f = 0; v.type = NULL; return v; }
HcVal HcValVoid(void)    { HcVal v; v.k = V_VOID; v.i = 0; v.f = 0; v.s = NULL; v.type = NULL; return v; }

HcVal HcValPtr(void *p, HcType *t) {
  HcVal v;
  v.k = V_PTR;
  v.i = (I64)(U8 *)p;
  v.f = 0;
  v.s = (char *)p;
  v.type = t;
  return v;
}

/* A value that points at something, however it came by it. */
static int val_is_ptr(HcVal v) {
  if (v.k == V_PTR || v.k == V_STR) return 1;
  if (v.type && (v.type->k == TY_PTR || v.type->k == TY_ARRAY)) return 1;
  return 0;
}

/* Bytes to step when adding 1 to a pointer of this type. */
static I64 ptr_step(HcType *t) {
  HcType *b = t;
  if (b && b->k == TY_ARRAY) b = b->base;
  if (b && b->k == TY_PTR) b = b->base;
  if (b && b->size > 0) return (I64)b->size;
  return 1;
}

int HcValTruthy(HcVal v) {
  switch (v.k) {
    case V_INT: return v.i != 0;
    case V_FLT: return v.f != 0;
    case V_STR: return v.s != NULL;
    case V_PTR: return v.i != 0;
    default: return 0;
  }
}

I64    HcValToI64(HcVal v) { return v.k == V_FLT ? (I64)v.f : v.i; }
double HcValToF64(HcVal v) { return v.k == V_FLT ? v.f : (double)v.i; }

const char *HcValTypeName(HcVal v) {
  switch (v.k) {
    case V_INT: return "I64";
    case V_FLT: return "F64";
    case V_STR: return "U8*";
    case V_PTR: return v.type ? "ptr" : "U8*";
    default:    return "U0";
  }
}

static HcScope *scope_new(HcProgram *p, HcScope *up) {
  HcScope *s = (HcScope *)calloc(1, sizeof(HcScope));
  if (!s) HcError(p, "out of memory");
  s->up = up;
  return s;
}

static void scope_free(HcScope *s) {
  int i;
  if (!s) return;
  for (i = 0; i < s->n; i++) free(s->v[i].name);
  free(s->v);
  while (s->owned) {
    HcMem *next = s->owned->next;
    free(s->owned->p);
    free(s->owned);
    s->owned = next;
  }
  free(s);
}

/* Byte size of a declared object, at least 1 so an address is unique. */
static I64 type_bytes(HcType *t) {
  if (!t) return 8;
  if (t->k == TY_VOID) return 8;
  return t->size > 0 ? (I64)t->size : 8;
}

static U8 *scope_alloc(HcProgram *p, HcScope *sc, I64 n) {
  HcMem *b = (HcMem *)calloc(1, sizeof(HcMem));
  if (!b) HcError(p, "out of memory");
  b->p = calloc(1, (size_t)(n > 0 ? n : 1));
  if (!b->p) { free(b); HcError(p, "out of memory"); }
  b->n = n > 0 ? n : 1;
  b->next = sc->owned;
  sc->owned = b;
  return (U8 *)b->p;
}

static HcVar *scope_declare(HcProgram *p, HcScope *sc, const char *name,
                            HcType *t) {
  HcVar *var;
  if (sc->n == sc->cap) {
    HcVar *grown;
    sc->cap = sc->cap ? sc->cap * 2 : 16;
    grown = (HcVar *)realloc(sc->v, sizeof(HcVar) * (size_t)sc->cap);
    if (!grown) HcError(p, "out of memory");
    sc->v = grown;
  }
  var = &sc->v[sc->n];
  var->name = (char *)malloc(strlen(name) + 1);
  if (!var->name) HcError(p, "out of memory");
  strcpy(var->name, name);
  var->type = t;
  var->addr = scope_alloc(p, sc, type_bytes(t));
  sc->n++;
  return var;
}

static HcVar *scope_find(HcScope *sc, const char *name) {
  for (; sc; sc = sc->up) {
    int i;
    for (i = sc->n - 1; i >= 0; i--)
      if (!strcmp(sc->v[i].name, name)) return &sc->v[i];
  }
  return NULL;
}

/* ------------------------------------------------------------------ */
/* pointer validation                                                  */
/* ------------------------------------------------------------------ */
/*
 * A pointer is only ever formed from something that exists: a variable in a
 * live scope, a heap block this interpreter handed out, argv, or a string in
 * the program arena. Anything else is a bug in the HolyC program, and the
 * right answer is a diagnostic rather than a segfault. Checking `len` bytes
 * covers `p[i]` and `ptr->field` on the end of an object.
 */

static int range_ok(const void *base, I64 n, const U8 *a, I64 len) {
  const U8 *lo = (const U8 *)base;
  const U8 *hi;
  if (!lo) return 0;
  if (n <= 0) n = 1;
  hi = lo + n;
  if (len < 0) len = 1;
  return a >= lo && a + len <= hi;
}

static int addr_ok(HcInterp *in, const void *addr, I64 len) {
  const U8 *a = (const U8 *)addr;
  HcScope *sc;
  HcMem *m;

  if (!a) return 0;
  if (HcAddrInArena(in->p, a)) return 1;
  if (in->argv_block && range_ok(in->argv_block, in->argv_bytes, a, len)) return 1;

  for (m = in->heap; m; m = m->next)
    if (range_ok(m->p, m->n, a, len)) return 1;

  for (sc = in->sc; sc; sc = sc->up) {
    for (m = sc->owned; m; m = m->next)
      if (range_ok(m->p, m->n, a, len)) return 1;
  }
  return 0;
}

static void heap_track(HcInterp *in, void *p, I64 n) {
  HcMem *m;
  if (!p) return;
  m = (HcMem *)calloc(1, sizeof(HcMem));
  if (!m) return;                 /* tracking is best effort */
  m->p = p;
  m->n = n;
  m->next = in->heap;
  in->heap = m;
}

static void heap_forget(HcInterp *in, void *p) {
  HcMem **link = &in->heap;
  while (*link) {
    if ((*link)->p == p) {
      HcMem *dead = *link;
      *link = dead->next;
      free(dead);
      return;
    }
    link = &(*link)->next;
  }
}

static void heap_clear(HcInterp *in) {
  while (in->heap) {
    HcMem *next = in->heap->next;
    free(in->heap);
    in->heap = next;
  }
}

/* ------------------------------------------------------------------ */
/* typed loads and stores                                              */
/* ------------------------------------------------------------------ */

static HcVal load_typed(U8 *addr, HcType *t) {
  HcVal v;
  if (!addr) return HcValInt(0);

  if (t && t->k == TY_ARRAY) {
    return HcValPtr(addr, t);          /* decays: ptr_step sees the element */
  }
  if (t && t->k == TY_FLT) {
    double d = 0;
    memcpy(&d, addr, sizeof(d));
    v = HcValFlt(d);
    v.type = t;
    return v;
  }
  if (t && t->k == TY_STRUCT) {
    /* A class value has no scalar form, but member access needs its address,
     * so the value carries it in .i. */
    v = HcValInt((I64)addr);
    v.type = t;
    return v;
  }
  if (t && t->k == TY_INT) {
    I64 x = 0;
    switch (t->size) {
      case 1: if (t->sign) { I8 s; memcpy(&s, addr, 1); x = s; }
              else        { U8 u; memcpy(&u, addr, 1); x = u; }
              break;
      case 2: if (t->sign) { I16 s; memcpy(&s, addr, 2); x = s; }
              else        { U16 u; memcpy(&u, addr, 2); x = u; }
              break;
      case 4: if (t->sign) { I32 s; memcpy(&s, addr, 4); x = s; }
              else        { U32 u; memcpy(&u, addr, 4); x = u; }
              break;
      default: memcpy(&x, addr, 8); break;
    }
    v = HcValInt(x);
    v.type = t;
    return v;
  }
  {
    I64 x = 0;
    memcpy(&x, addr, 8);            /* pointer, or an untyped slot */
    v = HcValInt(x);
    v.type = t;
    if (t && t->k == TY_PTR) { v.k = V_PTR; v.s = (char *)(U8 *)x; }
    return v;
  }
}

static void store_typed(U8 *addr, HcType *t, HcVal v) {
  if (!addr) return;
  if (t && t->k == TY_ARRAY) return;      /* arrays are not assignable */
  if (t && t->k == TY_FLT) {
    double d = HcValToF64(v);
    memcpy(addr, &d, sizeof(d));
    return;
  }
  if (t && t->k == TY_STRUCT) return;
  if (t && t->k == TY_INT) {
    I64 x = HcValToI64(v);
    switch (t->size) {
      case 1: { U8 u = (U8)x; memcpy(addr, &u, 1); return; }
      case 2: { U16 u = (U16)x; memcpy(addr, &u, 2); return; }
      case 4: { U32 u = (U32)x; memcpy(addr, &u, 4); return; }
      default: memcpy(addr, &x, 8); return;
    }
  }
  {
    I64 x = HcValToI64(v);
    memcpy(addr, &x, 8);
  }
}

/* Coerce `v` to the shape `t` describes, for a cast or a typed return. */
static HcVal coerce(HcVal v, HcType *t) {
  if (!t) return v;
  if (t->k == TY_PTR) {
    HcVal r = HcValPtr((void *)(U8 *)HcValToI64(v), t);
    if (v.k == V_STR) r.s = v.s;
    return r;
  }
  if (t->k == TY_FLT) {
    HcVal r = HcValFlt(HcValToF64(v));
    r.type = t;
    return r;
  }
  if (t->k == TY_INT) {
    I64 x = HcValToI64(v);
    /* sign- or zero-extend to the target width so (U8)300 == 44 */
    switch (t->size) {
      case 1: x = t->sign ? (I64)(I8)(U8)x : (I64)(U8)x; break;
      case 2: x = t->sign ? (I64)(I16)(U16)x : (I64)(U16)x; break;
      case 4: x = t->sign ? (I64)(I32)(U32)x : (I64)(U32)x; break;
      default: break;
    }
    {
      HcVal r = HcValInt(x);
      r.type = t;
      return r;
    }
  }
  return v;
}

/* ------------------------------------------------------------------ */
/* printing                                                            */
/* ------------------------------------------------------------------ */

typedef struct FmtBuf { char *d; size_t n, cap; } FmtBuf;

static void fmt_put(FmtBuf *b, const char *s, size_t n) {
  if (b->n + n + 1 > b->cap) {
    size_t cap = b->cap ? b->cap : 128;
    char *grown;
    while (cap < b->n + n + 1) cap *= 2;
    grown = (char *)realloc(b->d, cap);
    if (!grown) { free(b->d); b->d = NULL; b->n = b->cap = 0; return; }
    b->d = grown;
    b->cap = cap;
  }
  if (n) memcpy(b->d + b->n, s, n);
  b->n += n;
  b->d[b->n] = 0;
}

static void fmt_putc(FmtBuf *b, char c) { fmt_put(b, &c, 1); }

/* Render `n` values against `fmt`. values[0] carries the format when
 * `first_is_fmt`; the interpreter's Print passes 1, HcFormat passes 0. */
static void format_into(FmtBuf *out, const char *fmt, const HcVal *v, int n,
                        int first) {
  int ai = first;

  while (*fmt) {
    if (*fmt != '%') { fmt_putc(out, *fmt++); continue; }
    if (fmt[1] == '%') { fmt_putc(out, '%'); fmt += 2; continue; }

    {
      char base[32];
      int si = 0;
      const char *start = fmt++;
      while (*fmt && strchr("-+ #0.123456789", *fmt) && si < 24) { fmt++; si++; }
      if (!*fmt) break;
      memcpy(base, start, (size_t)(fmt - start));
      base[fmt - start] = 0;
      {
        char conv = *fmt++;
        char full[48];
        long long iv = (long long)(ai < n ? HcValToI64(v[ai]) : 0);
        double    dv = (ai < n ? HcValToF64(v[ai]) : 0.0);
        char tmp[256];
        switch (conv) {
          case 'd': case 'i': case 'u': case 'x': case 'X':
            snprintf(full, sizeof(full), "%sll%c", base, conv);
            snprintf(tmp, sizeof(tmp), full, iv);
            fmt_put(out, tmp, strlen(tmp));
            ai++;
            break;
          case 'p':
            snprintf(full, sizeof(full), "%sllx", base);
            snprintf(tmp, sizeof(tmp), full, iv);
            fmt_put(out, tmp, strlen(tmp));
            ai++;
            break;
          case 'c':
            fmt_putc(out, (char)iv);
            ai++;
            break;
          case 'f': case 'g': case 'e': case 'E': case 'G':
            snprintf(full, sizeof(full), "%s%c", base, conv);
            snprintf(tmp, sizeof(tmp), full, dv);
            fmt_put(out, tmp, strlen(tmp));
            ai++;
            break;
          case 's': {
            const char *s = (ai < n) ? v[ai].s : NULL;
            if (!s) s = "(null)";
            if (!strchr(base, '.')) {
              /* Honour width but not precision: snprintf with %s would
               * truncate at an embedded NUL, which is the right thing. */
              snprintf(full, sizeof(full), "%s%c", base, 's');
              snprintf(tmp, sizeof(tmp), full, s);
              fmt_put(out, tmp, strlen(tmp));
            } else {
              fmt_put(out, s, strlen(s));
            }
            ai++;
            break;
          }
          default:
            fmt_putc(out, '%');
            fmt_putc(out, conv);
            break;
        }
      }
    }
  }
}

char *HcFormat(const char *fmt, const HcVal *v, int n) {
  FmtBuf b;
  memset(&b, 0, sizeof(b));
  fmt_put(&b, "", 0);
  format_into(&b, fmt ? fmt : "", v, n, 0);
  return b.d ? b.d : NULL;
}

void HcPrintVals(const HcVal *v, int n) {
  FmtBuf b;
  if (n < 1) { printf("\n"); return; }
  if (v[0].k == V_VOID) { printf("\n"); return; }
  if (!v[0].s) { printf("\n"); return; }
  memset(&b, 0, sizeof(b));
  fmt_put(&b, "", 0);
  format_into(&b, v[0].s, v, n, 1);
  if (b.d) fputs(b.d, stdout);
  free(b.d);
}

void HcValPrintLine(HcVal v) {
  switch (v.k) {
    case V_INT:  printf("%lld\n", (long long)v.i); break;
    case V_FLT:  printf("%g\n", v.f); break;
    case V_STR:  printf("%s\n", v.s ? v.s : ""); break;
    case V_PTR:  printf("%llX\n", (unsigned long long)v.i); break;
    default: break;   /* V_VOID prints nothing */
  }
}

/* ------------------------------------------------------------------ */
/* builtins                                                            */
/* ------------------------------------------------------------------ */

static const char *kBuiltins[] = {
  /* existing */
  "Print", "PutChars", "Sin", "Cos", "Tan", "ATan", "Sqrt", "Abs",
  "Floor", "Ceil", "Pow", "StrLen", "ToUpper", "ToI64", "ToF64",
  /* Stage 0: memory, strings, files, process */
  "MAlloc", "CAlloc", "Free", "MemCpy", "MemSet",
  "StrCmp", "StrCpy", "StrNew", "StrPrint", "MStrPrint",
  "FileRead", "FileWrite", "DirFile", "Exit",
  NULL
};

int HcIsBuiltin(const char *name) {
  int i;
  for (i = 0; kBuiltins[i]; i++) if (!strcmp(kBuiltins[i], name)) return 1;
  return 0;
}

static HcVal call_builtin(HcInterp *in, const char *name, Ex *args) {
  HcVal argv[16];
  int argc = 0;
  Ex *a;

  for (a = args; a && argc < 16; a = a->next) argv[argc++] = HcInterpEvalExpr(in, a);

  /* arg helpers */
#define ARG_I(k) ((k) < argc ? HcValToI64(argv[k]) : 0)
#define ARG_P(k) ((k) < argc ? (U8 *)(argv[k].s ? (void *)argv[k].s \
                                              : (void *)(U8 *)HcValToI64(argv[k])) \
                            : (U8 *)0)
#define ARG_S(k) ((k) < argc && argv[k].s ? argv[k].s : (char *)"")

  if (!strcmp(name, "Print")) { HcPrintVals(argv, argc); return HcValVoid(); }
  if (!strcmp(name, "PutChars")) {
    if (argc > 0 && argv[0].s) fputs(argv[0].s, stdout);
    return HcValVoid();
  }
  if (!strcmp(name, "StrLen")) {
    I64 n = (argc > 0 && argv[0].s) ? (I64)strlen(argv[0].s) : 0;
    return HcValInt(n);
  }
  if (!strcmp(name, "ToUpper")) {
    char *s = HcStrDup(in->p, (argc > 0 && argv[0].s) ? argv[0].s : "");
    int i;
    for (i = 0; s[i]; i++) s[i] = (char)toupper((unsigned char)s[i]);
    return HcValStr(s);
  }
  if (!strcmp(name, "ToI64")) {
    /* HolyC: ToI64(U8 *st) parses text; an integer passes through. A pointer
     * into memory carries its target in .s, so either way text is text. */
    if (argc && argv[0].s && argv[0].k != V_INT)
      return HcValInt((I64)strtoll(argv[0].s, NULL, 0));
    return HcValInt(ARG_I(0));
  }
  if (!strcmp(name, "ToF64")) {
    if (argc && argv[0].s && argv[0].k != V_INT)
      return HcValFlt(atof(argv[0].s));
    return HcValFlt(argc ? HcValToF64(argv[0]) : 0.0);
  }
  if (!strcmp(name, "Abs")) {
    if (argc && argv[0].k == V_FLT) return HcValFlt(fabs(argv[0].f));
    return HcValInt((I64)llabs((long long)ARG_I(0)));
  }
  if (!strcmp(name, "Sin"))  return HcValFlt(sin(argc ? HcValToF64(argv[0]) : 0));
  if (!strcmp(name, "Cos"))  return HcValFlt(cos(argc ? HcValToF64(argv[0]) : 0));
  if (!strcmp(name, "Tan"))  return HcValFlt(tan(argc ? HcValToF64(argv[0]) : 0));
  if (!strcmp(name, "ATan")) return HcValFlt(atan(argc ? HcValToF64(argv[0]) : 0));
  if (!strcmp(name, "Sqrt")) return HcValFlt(sqrt(argc ? HcValToF64(argv[0]) : 0));
  if (!strcmp(name, "Floor")) return HcValFlt(floor(argc ? HcValToF64(argv[0]) : 0));
  if (!strcmp(name, "Ceil"))  return HcValFlt(ceil(argc ? HcValToF64(argv[0]) : 0));
  if (!strcmp(name, "Pow"))   return HcValFlt(pow(argc > 0 ? HcValToF64(argv[0]) : 0,
                                                 argc > 1 ? HcValToF64(argv[1]) : 0));

  /* ---- Stage 0 memory ---- */
  if (!strcmp(name, "MAlloc")) { U8 *r = MAlloc(ARG_I(0), NULL); heap_track(in, r, ARG_I(0)); return HcValPtr(r, NULL); }
  if (!strcmp(name, "CAlloc")) { U8 *r = CAlloc(ARG_I(0), NULL); heap_track(in, r, ARG_I(0)); return HcValPtr(r, NULL); }
  if (!strcmp(name, "Free"))   { heap_forget(in, ARG_P(0)); Free(ARG_P(0)); return HcValVoid(); }
  if (!strcmp(name, "MemCpy")) { MemCpy(ARG_P(0), ARG_P(1), ARG_I(2)); return HcValVoid(); }
  if (!strcmp(name, "MemSet")) { MemSet(ARG_P(0), ARG_I(1), ARG_I(2)); return HcValVoid(); }

  /* ---- Stage 0 strings ---- */
  if (!strcmp(name, "StrCmp")) {
    char *s1 = ARG_S(0), *s2 = ARG_S(1);
    return HcValInt((I64)strcmp(s1, s2));
  }
  if (!strcmp(name, "StrCpy")) {
    U8 *dst = ARG_P(0);
    char *src = ARG_S(1);
    if (dst) strcpy((char *)dst, src);
    return HcValPtr(dst, NULL);
  }
  if (!strcmp(name, "StrNew")) {
    char *src = ARG_S(0);
    U8 *r = StrNew((U8 *)src);
    heap_track(in, r, (I64)strlen(src) + 1);
    return HcValPtr(r, NULL);
  }
  if (!strcmp(name, "StrPrint")) {
    /* StrPrint(dst, fmt, ...) */
    U8 *dst = ARG_P(0);
    char *fmt = ARG_S(1);
    char *text;
    if (!dst) return HcValInt(0);
    if (argc > 2) text = HcFormat(fmt, argv + 2, argc - 2);
    else          text = HcStrDup(in->p, fmt);
    if (text) { strcpy((char *)dst, text); free(text); }
    return HcValPtr(dst, NULL);
  }
  if (!strcmp(name, "MStrPrint")) {
    char *fmt = ARG_S(0);
    char *text = (argc > 1) ? HcFormat(fmt, argv + 1, argc - 1)
                            : HcStrDup(in->p, fmt);
    U8 *r = (U8 *)0;
    if (text) {
      I64 n = (I64)strlen(text) + 1;
      r = MAlloc(n, NULL);
      if (r) memcpy(r, text, (size_t)n);
      heap_track(in, r, n);
      free(text);
    }
    return HcValPtr(r, NULL);
  }

  /* ---- Stage 0 files ---- */
  if (!strcmp(name, "FileRead")) {
    char *fname = ARG_S(0);
    I64 size = 0;
    I64 attr = 0;
    U8 *buf = FileRead((U8 *)fname, &size, &attr);
    heap_track(in, buf, size + 1);
    /* 2nd arg: if non-NULL, the caller wants the size written through it. */
    if (argc > 1 && argv[1].i) memcpy((U8 *)argv[1].i, &size, sizeof(size));
    if (argc > 2 && argv[2].i) memcpy((U8 *)argv[2].i, &attr, sizeof(attr));
    return HcValPtr(buf, NULL);
  }
  if (!strcmp(name, "FileWrite")) {
    char *fname = ARG_S(0);
    U8 *buf = ARG_P(1);
    I64 n = ARG_I(2);
    return HcValInt(FileWrite((U8 *)fname, buf, n));
  }
  if (!strcmp(name, "DirFile")) {
    return HcValInt(DirFile((U8 *)ARG_S(0)) ? 1 : 0);
  }

  /* ---- process ---- */
  if (!strcmp(name, "Exit")) {
    int code = (int)ARG_I(0);
    fflush(stdout);
    exit(code);
  }

  HcError(in->p, "unknown builtin '%s'", name);
#undef ARG_I
#undef ARG_P
#undef ARG_S
}

/* ------------------------------------------------------------------ */
/* lifetime                                                            */
/* ------------------------------------------------------------------ */

HcInterp *HcInterpNew(HcProgram *p) {
  HcInterp *in = (HcInterp *)calloc(1, sizeof(HcInterp));
  if (!in) {
    fprintf(stderr, "libholyc: out of memory\n");
    exit(1);
  }
  in->p = p;
  in->max_depth = 2000;
  in->globals = scope_new(p, NULL);
  in->sc = in->globals;
  return in;
}

void HcInterpReset(HcInterp *in) {
  if (!in) return;
  scope_free(in->globals);
  in->globals = scope_new(in->p, NULL);
  in->sc = in->globals;
  in->ctl = C_OK;
  in->ret = HcValVoid();
  in->depth = 0;
  in->globals_ready = 0;
  free(in->argv_block);
  in->argv_block = NULL;
  in->argv_bytes = 0;
  in->argc = 0;
  in->argv = NULL;
}

void HcInterpFree(HcInterp *in) {
  if (!in) return;
  scope_free(in->globals);
  heap_clear(in);
  free(in->argv_block);
  free(in);
}

void HcInterpSetMaxDepth(HcInterp *in, int depth) {
  if (in) in->max_depth = depth > 0 ? depth : 1;
}

void HcInterpSetNativeHook(HcInterp *in, HcNativeCallFn fn, void *ctx) {
  if (!in) return;
  in->native = fn;
  in->native_ctx = ctx;
}

void HcInterpSetArgs(HcInterp *in, int argc, char **argv) {
  size_t bytes;
  char *block;
  char **vec;
  int i, total = 0;

  if (!in) return;
  free(in->argv_block);
  in->argv_block = NULL;
  in->argc = 0;
  in->argv = NULL;
  if (argc <= 0) return;

  for (i = 0; i < argc; i++) total += (int)strlen(argv[i] ? argv[i] : "") + 1;
  bytes = (size_t)(sizeof(char *) * (size_t)(argc + 1) + (size_t)total);
  block = (char *)malloc(bytes);
  if (!block) HcError(in->p, "out of memory");
  vec = (char **)block;
  {
    char *strings = block + sizeof(char *) * (size_t)(argc + 1);
    for (i = 0; i < argc; i++) {
      const char *s = argv[i] ? argv[i] : "";
      size_t n = strlen(s) + 1;
      memcpy(strings, s, n);
      vec[i] = strings;
      strings += n;
    }
  }
  vec[argc] = NULL;
  in->argv_block = block;
  in->argv_bytes = (I64)bytes;
  in->argc = argc;
  in->argv = vec;
}

void HcInterpRecover(HcInterp *in) {
  if (!in) return;
  /* Every scope in the chain is heap-allocated, so unwinding after a longjmp
   * leaves valid pointers behind. Pop to globals and clear control state; the
   * abandoned frames leak, which is the price of a caught error and is
   * bounded by how often a session errs. */
  in->sc = in->globals;
  in->ctl = C_OK;
  in->ret = HcValVoid();
  in->depth = 0;
}

/* ------------------------------------------------------------------ */
/* lvalues                                                             */
/* ------------------------------------------------------------------ */

typedef struct Lval {
  U8     *addr;
  HcType *type;
  int     ok;
} Lval;

static void exec_list(HcInterp *in, St *s);

/* Write an initializer into a live object. A brace list fills an array element
 * by element or a class member by member; anything else is a scalar store. */
static void apply_init(HcInterp *in, U8 *addr, HcType *t, Ex *init) {
  if (!init) return;

  if (init->k == E_INIT) {
    if (t && t->k == TY_ARRAY) {
      HcType *elem = t->base;
      I64 step = (elem && elem->size > 0) ? elem->size : 8;
      I64 i = 0;
      Ex *e;
      for (e = init->args; e && i < t->nelem; e = e->next, i++)
        apply_init(in, addr + i * step, elem, e);
      return;
    }
    if (t && t->k == TY_STRUCT) {
      int i = 0;
      Ex *e;
      for (e = init->args; e && i < t->nfields; e = e->next, i++)
        apply_init(in, addr + t->fields[i].offset, t->fields[i].type, e);
      return;
    }
    /* A scalar declared with braces takes the first element. */
    apply_init(in, addr, t, init->args);
    return;
  }

  store_typed(addr, t, coerce(HcInterpEvalExpr(in, init), t));
}

static Lval lval_of(HcInterp *in, Ex *e) {
  Lval l;
  l.addr = NULL;
  l.type = NULL;
  l.ok = 0;
  if (!e) return l;

  switch (e->k) {
    case E_ID: {
      HcVar *v = scope_find(in->sc, e->s);
      if (!v) HcError(in->p, "line %d: undefined variable '%s'", e->line, e->s);
      l.addr = v->addr;
      l.type = v->type;
      l.ok = 1;
      return l;
    }
    case E_DEREF: {
      HcVal p = HcInterpEvalExpr(in, e->l);
      l.addr = (U8 *)HcValToI64(p);
      l.type = e->type;
      l.ok = l.addr != NULL;
      if (!addr_ok(in, l.addr, l.type ? (l.type->size > 0 ? l.type->size : 8) : 8))
        HcError(in->p, "line %d: dereference of a pointer that is not live memory", e->line);
      return l;
    }
    case E_INDEX: {
      HcVal base = HcInterpEvalExpr(in, e->l);
      HcVal ix = HcInterpEvalExpr(in, e->r);
      I64 step = ptr_step(e->l->type);
      l.addr = (U8 *)HcValToI64(base) + HcValToI64(ix) * step;
      l.type = e->type;
      l.ok = l.addr != NULL;
      if (!addr_ok(in, l.addr, l.type ? (l.type->size > 0 ? l.type->size : 1) : 1))
        HcError(in->p, "line %d: index out of range on a pointer that is not live memory",
                e->line);
      return l;
    }
    case E_MEMBER: {
      HcVal base = HcInterpEvalExpr(in, e->l);
      l.addr = (U8 *)HcValToI64(base) + e->i;
      l.type = e->type;
      l.ok = l.addr != NULL;
      if (!addr_ok(in, l.addr, l.type ? (l.type->size > 0 ? l.type->size : 8) : 8))
        HcError(in->p, "line %d: member access on a value that is not live memory", e->line);
      return l;
    }
    case E_ARROW: {
      HcVal p = HcInterpEvalExpr(in, e->l);
      l.addr = (U8 *)HcValToI64(p) + e->i;
      l.type = e->type;
      l.ok = l.addr != NULL;
      if (!addr_ok(in, l.addr, l.type ? (l.type->size > 0 ? l.type->size : 8) : 8))
        HcError(in->p, "line %d: '->' on a pointer that is not live memory", e->line);
      return l;
    }
    default:
      return l;
  }
}

static HcVal lval_load(HcInterp *in, Lval l) {
  (void)in;
  if (!l.ok) return HcValInt(0);
  if (l.type && l.type->k == TY_ARRAY)
    return HcValPtr(l.addr, l.type);
  if (l.type && l.type->k == TY_STRUCT) {
    HcVal v = HcValInt((I64)l.addr);
    v.type = l.type;
    return v;
  }
  return load_typed(l.addr, l.type);
}

/* ------------------------------------------------------------------ */
/* evaluation                                                          */
/* ------------------------------------------------------------------ */

static HcVal eval_call(HcInterp *in, Ex *e);

HcVal HcInterpCallFun(HcInterp *in, Fun *f, const HcVal *args, int argc) {
  HcScope *local;
  HcScope *saved;
  HcCtl savedctl;
  HcVal res = HcValVoid();
  int i;

  if (!in || !f) return HcValVoid();

  local = scope_new(in->p, in->sc);

  for (i = 0; i < f->nparams; i++) {
    HcVar *v = scope_declare(in->p, local, f->params[i], f->param_types[i]);
    if (i < argc) store_typed(v->addr, v->type, coerce(args[i], f->param_types[i]));
  }

  if (++in->depth > in->max_depth)
    HcError(in->p, "stack depth exceeded (runaway recursion?)");

  saved = in->sc;
  savedctl = in->ctl;
  {
    HcType *saved_ret = in->ret_type;
    in->sc = local;
    in->ctl = C_OK;
    in->ret_type = f->ret;
    if (f->body) exec_list(in, f->body->body);
    in->ret_type = saved_ret;
  }
  if (in->ctl == C_RETURN) res = in->ret;
  in->ctl = savedctl;
  in->sc = saved;

  in->depth--;
  scope_free(local);
  return res;
}

static HcVal eval_binary(HcInterp *in, Ex *e) {
  HcVal a = HcInterpEvalExpr(in, e->l);
  HcVal b = HcInterpEvalExpr(in, e->r);
  int flt = (a.k == V_FLT || b.k == V_FLT);
  int ap = val_is_ptr(a) && a.k != V_INT;
  int bp = val_is_ptr(b) && b.k != V_INT;
  const char *op = e->s;

  if (!strcmp(op, "+")) {
    if (ap && !flt) {
      I64 step = ptr_step(e->l->type);
      return HcValPtr((U8 *)a.i + b.i * step, e->type);
    }
    if (bp && !flt) {
      I64 step = ptr_step(e->r->type);
      return HcValPtr((U8 *)b.i + a.i * step, e->type);
    }
    return flt ? HcValFlt(HcValToF64(a) + HcValToF64(b)) : HcValInt(a.i + b.i);
  }
  if (!strcmp(op, "-")) {
    if (ap && bp && !flt) {
      I64 step = ptr_step(e->l->type);
      return HcValInt((a.i - b.i) / (step ? step : 1));
    }
    if (ap && !flt) {
      I64 step = ptr_step(e->l->type);
      return HcValPtr((U8 *)a.i - b.i * step, e->type);
    }
    return flt ? HcValFlt(HcValToF64(a) - HcValToF64(b)) : HcValInt(a.i - b.i);
  }
  if (!strcmp(op, "*")) return flt ? HcValFlt(HcValToF64(a) * HcValToF64(b)) : HcValInt(a.i * b.i);
  if (!strcmp(op, "/")) {
    if (!flt && b.i == 0) HcError(in->p, "line %d: division by zero", e->line);
    if (flt) return HcValFlt(HcValToF64(a) / HcValToF64(b));
    if (a.type && a.type->k == TY_INT && !a.type->sign) {
      /* unsigned division, as the declared type says */
      U64 x = (U64)a.i, y = (U64)b.i;
      I64 q = (I64)(x / y);
      HcVal r = HcValInt(q);
      r.type = a.type;
      return r;
    }
    return HcValInt(a.i / b.i);
  }
  if (!strcmp(op, "%")) {
    if (b.i == 0) HcError(in->p, "line %d: modulo by zero", e->line);
    return HcValInt(a.i % b.i);
  }
  if (!strcmp(op, "<<"))  return HcValInt(a.i << b.i);
  if (!strcmp(op, ">>"))  return HcValInt(a.i >> b.i);
  if (!strcmp(op, "&"))   return HcValInt(a.i & b.i);
  if (!strcmp(op, "|"))   return HcValInt(a.i | b.i);
  if (!strcmp(op, "^"))   return HcValInt(a.i ^ b.i);
  if (!strcmp(op, "=="))  return HcValInt(a.i == b.i);
  if (!strcmp(op, "!="))  return HcValInt(a.i != b.i);
  if (!strcmp(op, "<")) {
    if (flt) return HcValInt(HcValToF64(a) < HcValToF64(b));
    if (a.type && a.type->k == TY_INT && !a.type->sign) return HcValInt((U64)a.i < (U64)b.i);
    return HcValInt(a.i < b.i);
  }
  if (!strcmp(op, "<=")) {
    if (flt) return HcValInt(HcValToF64(a) <= HcValToF64(b));
    if (a.type && a.type->k == TY_INT && !a.type->sign) return HcValInt((U64)a.i <= (U64)b.i);
    return HcValInt(a.i <= b.i);
  }
  if (!strcmp(op, ">")) {
    if (flt) return HcValInt(HcValToF64(a) > HcValToF64(b));
    if (a.type && a.type->k == TY_INT && !a.type->sign) return HcValInt((U64)a.i > (U64)b.i);
    return HcValInt(a.i > b.i);
  }
  if (!strcmp(op, ">=")) {
    if (flt) return HcValInt(HcValToF64(a) >= HcValToF64(b));
    if (a.type && a.type->k == TY_INT && !a.type->sign) return HcValInt((U64)a.i >= (U64)b.i);
    return HcValInt(a.i >= b.i);
  }
  HcError(in->p, "line %d: unsupported operator '%s'", e->line, op);
}

static HcVal eval_assign(HcInterp *in, Ex *e) {
  Lval l = lval_of(in, e->l);
  HcVal rhs;
  HcVal result;

  if (!l.ok)
    HcError(in->p, "line %d: assignment target is not writable", e->line);
  if (l.type && l.type->k == TY_ARRAY)
    HcError(in->p, "line %d: cannot assign to an array", e->line);

  rhs = HcInterpEvalExpr(in, e->r);

  if (!strcmp(e->s, "=")) {
    result = coerce(rhs, l.type);
    store_typed(l.addr, l.type, result);
    return result;
  }

  {
    HcVal old = load_typed(l.addr, l.type);
    int flt = (old.k == V_FLT || rhs.k == V_FLT);
    HcVal tmp = HcValInt(0);
    I64 step = 1;

    if (val_is_ptr(old) && old.k != V_INT) step = ptr_step(l.type);

    switch (e->s[0]) {
      case '+':
        if (val_is_ptr(old) && !flt) tmp = HcValPtr((U8 *)old.i + rhs.i * step, l.type);
        else if (flt) tmp = HcValFlt(HcValToF64(old) + HcValToF64(rhs));
        else tmp = HcValInt(old.i + rhs.i);
        break;
      case '-':
        if (val_is_ptr(old) && !flt) tmp = HcValPtr((U8 *)old.i - rhs.i * step, l.type);
        else if (flt) tmp = HcValFlt(HcValToF64(old) - HcValToF64(rhs));
        else tmp = HcValInt(old.i - rhs.i);
        break;
      case '*':
        if (flt) tmp = HcValFlt(HcValToF64(old) * HcValToF64(rhs));
        else tmp = HcValInt(old.i * rhs.i);
        break;
      case '/':
        if (flt) tmp = HcValFlt(HcValToF64(old) / HcValToF64(rhs));
        else {
          if (rhs.i == 0) HcError(in->p, "line %d: division by zero", e->line);
          tmp = HcValInt(old.i / rhs.i);
        }
        break;
      default:
        if (rhs.i == 0) HcError(in->p, "line %d: modulo by zero", e->line);
        tmp = HcValInt(old.i % rhs.i);
        break;
    }
    result = coerce(tmp, l.type);
    store_typed(l.addr, l.type, result);
    return result;
  }
}

static HcVal eval_incdec(HcInterp *in, Ex *e) {
  Lval l = lval_of(in, e->l);
  HcVal old, nv;
  int inc = (e->k == E_PREINC || e->k == E_POSTINC) ? 1 : -1;
  I64 step = 1;

  if (!l.ok)
    HcError(in->p, "line %d: ++/-- target is not writable", e->line);

  old = load_typed(l.addr, l.type);
  if (old.k == V_FLT) nv = HcValFlt(old.f + inc);
  else if (val_is_ptr(old) && old.k != V_INT) {
    step = ptr_step(l.type);
    nv = HcValPtr((U8 *)old.i + inc * step, l.type);
  } else nv = HcValInt(old.i + inc);

  store_typed(l.addr, l.type, nv);
  return (e->k == E_PREINC || e->k == E_PREDEC) ? nv : old;
}

HcVal HcInterpEvalExpr(HcInterp *in, Ex *e) {
  if (!in || !e) return HcValVoid();

  switch (e->k) {
    case E_INT:  return HcValInt(e->i);
    case E_FLT:  return HcValFlt(e->f);
    case E_CHAR: return HcValInt(e->i);
    case E_STR:  return HcValStr(e->s);

    case E_ID: {
      HcVar *v = scope_find(in->sc, e->s);
      if (!v) HcError(in->p, "line %d: undefined variable '%s'", e->line, e->s);
      if (v->type && v->type->k == TY_ARRAY)
        return HcValPtr(v->addr, v->type->base);
      return load_typed(v->addr, v->type);
    }

    case E_DEREF: {
      Lval l = lval_of(in, e);      /* validates the address */
      return lval_load(in, l);
    }

    case E_ADDR: {
      Lval l = lval_of(in, e->l);
      if (!l.ok) HcError(in->p, "line %d: cannot take the address of that", e->line);
      return HcValPtr(l.addr, e->type ? e->type : HcTypePtr(in->p, l.type));
    }

    case E_INDEX: {
      Lval l = lval_of(in, e);
      return lval_load(in, l);
    }

    case E_MEMBER:
    case E_ARROW: {
      Lval l = lval_of(in, e);
      return lval_load(in, l);
    }

    case E_CAST:
      return coerce(HcInterpEvalExpr(in, e->l), e->type);

    case E_SIZEOF:
      return HcValInt(e->type ? (I64)e->type->size : 0);

    case E_TERNARY:
      return HcValTruthy(HcInterpEvalExpr(in, e->l))
                 ? HcInterpEvalExpr(in, e->r)
                 : HcInterpEvalExpr(in, e->c);

    case E_ASSIGN:
      return eval_assign(in, e);

    case E_PREINC: case E_PREDEC: case E_POSTINC: case E_POSTDEC:
      return eval_incdec(in, e);

    case E_UN: {
      HcVal a = HcInterpEvalExpr(in, e->l);
      if (e->s[0] == '-') return a.k == V_FLT ? HcValFlt(-a.f) : HcValInt(-a.i);
      if (e->s[0] == '!') return HcValInt(!HcValTruthy(a));
      return HcValInt(~HcValToI64(a));
    }

    case E_BIN: {
      /* short circuit */
      if (e->s[0] == '&' && e->s[1] == '&')
        return HcValInt(HcValTruthy(HcInterpEvalExpr(in, e->l)) &&
                        HcValTruthy(HcInterpEvalExpr(in, e->r)));
      if (e->s[0] == '|' && e->s[1] == '|')
        return HcValInt(HcValTruthy(HcInterpEvalExpr(in, e->l)) ||
                        HcValTruthy(HcInterpEvalExpr(in, e->r)));
      return eval_binary(in, e);
    }

    case E_CALL:
      return eval_call(in, e);

    case E_INIT: {
      /* An initializer list is only meaningful with a destination; an
       * expression context gets its first element, as C's comma would. */
      return e->args ? HcInterpEvalExpr(in, e->args) : HcValInt(0);
    }

    default:
      HcError(in->p, "line %d: cannot evaluate expression", e->line);
  }
}

static HcVal eval_call(HcInterp *in, Ex *e) {
  const char *name = e->l->s;
  HcVal argv[64];
  int argc = 0;
  Ex *a;
  Fun *f;
  HcVal res;

  if (e->l->k != E_ID)
    HcError(in->p, "line %d: only named functions can be called", e->line);

  if (HcIsBuiltin(name)) return call_builtin(in, name, e->args);

  for (a = e->args; a && argc < 64; a = a->next) argv[argc++] = HcInterpEvalExpr(in, a);

  f = HcFindFun(in->p, name);
  if (!f) HcError(in->p, "line %d: undefined function '%s'", e->line, name);

  if (in->native && in->native(in->native_ctx, f, argv, argc, &res)) return res;
  return HcInterpCallFun(in, f, argv, argc);
}

/* ------------------------------------------------------------------ */
/* statements                                                          */
/* ------------------------------------------------------------------ */

static void exec_switch(HcInterp *in, St *s) {
  HcVal sel = HcInterpEvalExpr(in, s->e);
  I64 want = HcValToI64(sel);
  St *cs;
  St *start = NULL;
  St *dflt = NULL;

  for (cs = s->cases; cs; cs = cs->next) {
    if (!cs->e) { dflt = cs; continue; }
    {
      HcVal cv = HcInterpEvalExpr(in, cs->e);
      if (HcValToI64(cv) == want) { start = cs; break; }
    }
  }
  if (!start) start = dflt;

  for (cs = start; cs; cs = cs->next) {
    exec_list(in, cs->body);
    if (in->ctl == C_BREAK) { in->ctl = C_OK; break; }
    if (in->ctl != C_OK) break;
  }
}

static void exec(HcInterp *in, St *s) {
  if (!s || in->ctl != C_OK) return;
  switch (s->k) {
    case S_BLOCK:
      exec_list(in, s->body);
      break;

    case S_DECL: {
      St *d;
      /* The node is the first declarator; `body` chains the rest. */
      for (d = s; d; d = d->body) {
        HcVar *v = scope_declare(in->p, in->sc, d->name, d->type);
        if (d->e) apply_init(in, v->addr, v->type, d->e);
      }
      break;
    }

    case S_EXPR:
      (void)HcInterpEvalExpr(in, s->e);
      break;

    case S_PRINT: {
      HcVal argv[16];
      int argc = 0;
      Ex *a;
      for (a = s->e; a && argc < 16; a = a->next) argv[argc++] = HcInterpEvalExpr(in, a);
      HcPrintVals(argv, argc);
      break;
    }

    case S_IF:
      if (HcValTruthy(HcInterpEvalExpr(in, s->e))) exec(in, s->body);
      else if (s->els) exec(in, s->els);
      break;

    case S_WHILE:
      while (in->ctl == C_OK && HcValTruthy(HcInterpEvalExpr(in, s->e))) {
        exec(in, s->body);
        /* `break` leaves the loop; `continue` re-tests the condition. */
        if (in->ctl == C_BREAK) { in->ctl = C_OK; break; }
        if (in->ctl == C_CONTINUE) in->ctl = C_OK;
      }
      break;

    case S_DO:
      do {
        exec(in, s->body);
        if (in->ctl == C_BREAK) { in->ctl = C_OK; break; }
        if (in->ctl == C_CONTINUE) in->ctl = C_OK;
      } while (in->ctl == C_OK && HcValTruthy(HcInterpEvalExpr(in, s->e)));
      break;

    case S_FOR: {
      HcScope *loop = scope_new(in->p, in->sc);
      in->sc = loop;
      if (s->init) exec(in, s->init);
      while (in->ctl == C_OK && (!s->e || HcValTruthy(HcInterpEvalExpr(in, s->e)))) {
        exec(in, s->body);
        if (in->ctl == C_BREAK) { in->ctl = C_OK; break; }
        if (in->ctl == C_CONTINUE) in->ctl = C_OK;
        if (s->step) (void)HcInterpEvalExpr(in, s->step->e);
      }
      in->sc = loop->up;
      scope_free(loop);
      break;
    }

    case S_SWITCH:
      exec_switch(in, s);
      break;

    case S_CASE:
      break;   /* reached only through S_SWITCH */

    case S_RETURN:
      in->ret = s->e ? coerce(HcInterpEvalExpr(in, s->e), in->ret_type)
                     : HcValVoid();
      in->ctl = C_RETURN;
      break;

    case S_BREAK:    in->ctl = C_BREAK; break;
    case S_CONTINUE: in->ctl = C_CONTINUE; break;
  }
}

void HcInterpExecStmt(HcInterp *in, St *s) { exec(in, s); }

static void exec_list(HcInterp *in, St *s) {
  for (; s && in->ctl == C_OK; s = s->next) exec(in, s);
}

void HcInterpExecList(HcInterp *in, St *s) { exec_list(in, s); }

/* ------------------------------------------------------------------ */
/* driver                                                              */
/* ------------------------------------------------------------------ */

int HcInterpEvalTopLevel(HcInterp *in, St *s) {
  int returned = 0;

  if (!in) return 0;
  in->ctl = C_OK;

  for (; s; s = s->next) {
    if (s->k == S_EXPR) {
      HcVal v = HcInterpEvalExpr(in, s->e);
      if (in->ctl == C_OK) HcValPrintLine(v);
    } else {
      exec(in, s);
    }

    if (in->ctl == C_RETURN) { returned = 1; break; }
    if (in->ctl == C_BREAK || in->ctl == C_CONTINUE) {
      HcCtl stray = in->ctl;
      in->ctl = C_OK;
      HcError(in->p, "line %d: '%s' outside a loop", s->line,
              stray == C_BREAK ? "break" : "continue");
    }
    if (in->ctl != C_OK) break;
  }

  in->ctl = C_OK;
  return returned;
}

HcVal HcInterpGetGlobal(HcInterp *in, const char *name, int *found) {
  HcVar *v;
  if (!in || !name) { if (found) *found = 0; return HcValVoid(); }
  v = scope_find(in->globals, name);
  if (!v) { if (found) *found = 0; return HcValVoid(); }
  if (found) *found = 1;
  return load_typed(v->addr, v->type);
}

void HcInterpInitGlobals(HcInterp *in, HcProgram *p) {
  St *s;
  if (!in || !p || in->globals_ready) return;
  in->globals_ready = 1;
  /* Only declarations run: any other top-level statement belongs to the
   * top-level program, which runs only when there is no Main. */
  for (s = p->top; s; s = s->next)
    if (s->k == S_DECL) exec(in, s);
}

int HcInterpRunProgram(HcInterp *in, HcProgram *p) {
  Fun *m;

  if (!in || !p) return 1;

  /* Globals are defined before the entry point runs, as the host would have
   * done at load time. Doing it here (and not in the caller) is what makes
   * `hcc run`, `hcc interp` and the shell agree on a program with globals.
   * With no Main the top-level statements run as a unit instead, so they are
   * not pre-run. */
  m = HcFindFun(p, "Main");
  if (!m) m = HcFindFun(p, "main");
  if (m) HcInterpInitGlobals(in, p);
  if (m) {
    HcVal args[2];
    int argc = 0;
    in->depth = 1;
    if (m->nparams >= 2) {
      args[0] = HcValInt(in->argc);
      args[1] = HcValPtr(in->argv, HcTypePtr(p, HcTypePtr(p, HcTypePrim(p, "U8"))));
      argc = 2;
    } else if (m->nparams == 1) {
      args[0] = HcValInt(in->argc);
      argc = 1;
    }
    (void)HcInterpCallFun(in, m, args, argc);
    return 0;
  }
  if (p->top) {
    HcInterpExecList(in, p->top);
    return 0;
  }

  HcError(p, "nothing to run: no top-level statements and no Main()");
}
