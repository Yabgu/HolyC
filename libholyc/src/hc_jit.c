/* hc_jit.c -- x86-64 whole-function code generation and execution.
 *
 * This is the original hcc backend, with its file-scope tables (the fixup
 * list, the code table, the per-function JIT state, the arena) folded into
 * HcJit. That makes a compile pass reproducible: HcJitCompile() starts from a
 * clean arena, so a REPL can add a function and recompile without stale call
 * targets pointing into the previous layout.
 *
 * The emitter writes into the arena through Emit, which stops at a capacity
 * bound and raises `over` instead of running past the mapping. A function that
 * does not fit therefore fails to compile (and is interpreted) rather than
 * corrupting memory.
 */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "hc_jit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define R_AX 0
#define R_CX 1
#define R_DX 2
#define R_SP 4
#define R_BP 5
#define R_SI 6
#define R_DI 7
#define R_R8 8
#define R_R9 9

#define MAX_SLOTS   512
#define MAX_LABELS  256
#define MAX_JMPS    1024
#define MAX_LOOPS   32
#define MAX_FIX     4096
#define MAX_CODE    512
#define MAX_STATE   512

typedef struct { U8 *p; I64 n; I64 cap; int over; } Emit;

typedef struct HcCode { Fun *f; U8 *entry; I64 size; } HcCode;
typedef struct HcFix  { I64 at; Fun *callee; } HcFix;
typedef struct HcFunState { Fun *f; U8 state; } HcFunState;

struct HcJit {
  HcProgram *p;
  CJitArena  arena;
  Bool       arena_open;
  int        compiled;

  HcFix      fix[MAX_FIX];
  int        nfix;

  HcCode     code[MAX_CODE];
  int        ncode;

  HcFunState state[MAX_STATE];
  int        nstate;

  /* malloc'd literals baked into emitted code */
  char     **owned;
  int        nowned, capowned;
};

typedef struct JC {
  HcJit *j;
  Emit   e;
  Fun   *f;
  int    nslots;
  char  *names[MAX_SLOTS];
  int    depth, max_depth;
  int    nlabels;
  int    label_off[MAX_LABELS];
  int    jmp_at[MAX_JMPS], jmp_lbl[MAX_JMPS], njmp;
  int    brk[MAX_LOOPS], cont[MAX_LOOPS], nloop;
  int    frame_at;
  int    failed;
} JC;

/* ------------------------------------------------------------------ */
/* owned literals                                                      */
/* ------------------------------------------------------------------ */

static char *jit_strdup(HcJit *j, const char *s) {
  size_t n = strlen(s) + 1;
  char *r = (char *)malloc(n);
  if (!r) HcError(j->p, "out of memory");
  memcpy(r, s, n);
  if (j->nowned == j->capowned) {
    int cap = j->capowned ? j->capowned * 2 : 64;
    char **grown = (char **)realloc(j->owned, sizeof(char *) * (size_t)cap);
    if (!grown) { free(r); HcError(j->p, "out of memory"); }
    j->owned = grown;
    j->capowned = cap;
  }
  j->owned[j->nowned++] = r;
  return r;
}

static char *jit_join2(HcJit *j, const char *a, const char *b) {
  size_t n = strlen(a) + strlen(b) + 1;
  char *r = (char *)malloc(n);
  if (!r) HcError(j->p, "out of memory");
  snprintf(r, n, "%s%s", a, b);
  {
    if (j->nowned == j->capowned) {
      int cap = j->capowned ? j->capowned * 2 : 64;
      char **grown = (char **)realloc(j->owned, sizeof(char *) * (size_t)cap);
      if (!grown) { free(r); HcError(j->p, "out of memory"); }
      j->owned = grown;
      j->capowned = cap;
    }
    j->owned[j->nowned++] = r;
  }
  return r;
}

/* ------------------------------------------------------------------ */
/* emission primitives                                                 */
/* ------------------------------------------------------------------ */

static void em(Emit *e, U8 b) {
  if (e->n >= e->cap) { e->over = 1; return; }
  e->p[e->n++] = b;
}
static void em32(Emit *e, I32 v) { int i; for (i = 0; i < 4; i++) em(e, (U8)((U32)v >> (8 * i))); }
static void em64v(Emit *e, I64 v) { int i; for (i = 0; i < 8; i++) em(e, (U8)((U64)v >> (8 * i))); }

static void em_rex(Emit *e, int w, int r, int b) {
  U8 v = (U8)(0x40 | (w ? 8 : 0) | ((r & 8) ? 4 : 0) | ((b & 8) ? 1 : 0));
  if (v != 0x40) em(e, v);
}

static void mov_r_imm64(Emit *e, int reg, I64 v) {
  em_rex(e, 1, 0, reg);
  em(e, (U8)(0xB8 + (reg & 7)));
  em64v(e, v);
}

/* [rbp - 8*(slot+1)] = reg */
static void mov_mem_r(Emit *e, int slot, int reg) {
  em_rex(e, 1, reg, 0);
  em(e, 0x89);
  em(e, (U8)(0x85 | ((reg & 7) << 3)));
  em32(e, (I32)(-8 * (slot + 1)));
}

/* reg = [rbp - 8*(slot+1)] */
static void mov_r_mem(Emit *e, int reg, int slot) {
  em_rex(e, 1, reg, 0);
  em(e, 0x8B);
  em(e, (U8)(0x85 | ((reg & 7) << 3)));
  em32(e, (I32)(-8 * (slot + 1)));
}

static void mov_mem_imm32(Emit *e, int slot, I32 v) {
  em_rex(e, 1, 0, 0);
  em(e, 0xC7);
  em(e, 0x85);
  em32(e, (I32)(-8 * (slot + 1)));
  em32(e, v);
}

static void jmp_rel32(Emit *e, int *at) { em(e, 0xE9); *at = (int)e->n; em32(e, 0); }
static void jcc_rel32(Emit *e, U8 cc, int *at) { em(e, 0x0F); em(e, (U8)(0x80 | cc)); *at = (int)e->n; em32(e, 0); }
static void patch_rel32(Emit *e, int at, int target) {
  I32 rel = (I32)(target - (at + 4));
  if (e->over || at < 0 || (I64)at + 4 > e->cap) return;
  memcpy(e->p + at, &rel, 4);
}

/* ------------------------------------------------------------------ */
/* host helpers called by emitted code                                 */
/* ------------------------------------------------------------------ */

void hc_put_lit(const char *s) { fputs(s, stdout); }
void hc_put_i64(const char *fmt, long long v) { printf(fmt, v); }
void hc_put_str(const char *fmt, const char *s) { printf(fmt, s ? s : ""); }
void hc_put_char(const char *fmt, long long v) { printf(fmt, (int)v); }

/* ------------------------------------------------------------------ */
/* labels and slots                                                    */
/* ------------------------------------------------------------------ */

static int jc_find(JC *j, const char *n) {
  int i;
  for (i = 0; i < j->nslots; i++)
    if (j->names[i] && !strcmp(j->names[i], n)) return i;
  return -1;
}

static int jc_declare(JC *j, const char *n) {
  if (j->nslots >= MAX_SLOTS) { j->failed = 1; return -1; }
  j->names[j->nslots] = jit_strdup(j->j, n);
  return j->nslots++;
}

static int new_label(JC *j) {
  if (j->nlabels >= MAX_LABELS) { j->failed = 1; return 0; }
  j->label_off[j->nlabels] = -1;
  return j->nlabels++;
}

static void bind_label(JC *j, int L) {
  int i;
  j->label_off[L] = (int)j->e.n;
  for (i = 0; i < j->njmp; i++)
    if (j->jmp_lbl[i] == L && j->jmp_at[i] >= 0) {
      patch_rel32(&j->e, j->jmp_at[i], (int)j->e.n);
      j->jmp_at[i] = -1;
    }
}

static void emit_jmp(JC *j, int L) {
  int at;
  if (j->label_off[L] >= 0) {            /* backward jump: patch now */
    jmp_rel32(&j->e, &at);
    patch_rel32(&j->e, at, j->label_off[L]);
  } else {
    jmp_rel32(&j->e, &at);
    if (j->njmp < MAX_JMPS) { j->jmp_at[j->njmp] = at; j->jmp_lbl[j->njmp] = L; j->njmp++; }
    else j->failed = 1;
  }
}

static void emit_jcc(JC *j, U8 cc, int L) {
  int at;
  jcc_rel32(&j->e, cc, &at);
  if (j->label_off[L] >= 0) patch_rel32(&j->e, at, j->label_off[L]);
  else if (j->njmp < MAX_JMPS) { j->jmp_at[j->njmp] = at; j->jmp_lbl[j->njmp] = L; j->njmp++; }
  else j->failed = 1;
}

static void jc_expr(JC *j, Ex *x);
static void jc_stmt(JC *j, St *s);

/* Fold a case label. A label that is not a compile-time constant has no native
 * form here, so the function falls back to the interpreter rather than
 * guessing. */
static int jc_const(JC *j, Ex *e, I64 *out) {
  if (!e) return 0;
  switch (e->k) {
    case E_INT:
    case E_CHAR:
      *out = e->i;
      return 1;
    case E_UN: {
      I64 v;
      if (!jc_const(j, e->l, &v)) return 0;
      if (e->s[0] == '-') { *out = -v; return 1; }
      if (e->s[0] == '~') { *out = ~v; return 1; }
      if (e->s[0] == '!') { *out = !v; return 1; }
      return 0;
    }
    case E_BIN: {
      I64 a, b;
      if (!jc_const(j, e->l, &a) || !jc_const(j, e->r, &b)) return 0;
      if (!strcmp(e->s, "+")) { *out = a + b; return 1; }
      if (!strcmp(e->s, "-")) { *out = a - b; return 1; }
      if (!strcmp(e->s, "*")) { *out = a * b; return 1; }
      if (!strcmp(e->s, "/") && b) { *out = a / b; return 1; }
      if (!strcmp(e->s, "%") && b) { *out = a % b; return 1; }
      if (!strcmp(e->s, "<<")) { *out = a << b; return 1; }
      if (!strcmp(e->s, ">>")) { *out = a >> b; return 1; }
      if (!strcmp(e->s, "&")) { *out = a & b; return 1; }
      if (!strcmp(e->s, "|")) { *out = a | b; return 1; }
      if (!strcmp(e->s, "^")) { *out = a ^ b; return 1; }
      return 0;
    }
    case E_CAST:
      return jc_const(j, e->l, out);
    default:
      return 0;
  }
}

/* switch: compare the selector against each label once, jump to the matching
 * body, then emit the bodies in source order so fall-through is free. */
static void jc_switch(JC *j, St *s) {
  St *cs;
  int ncase, i = 0, slot, Lend, Ldflt = -1;
  int labels[64];

  ncase = 0;
  for (cs = s->cases; cs; cs = cs->next) ncase++;
  if (ncase > 64 || j->nloop >= MAX_LOOPS) { j->failed = 1; return; }

  Lend = new_label(j);

  /* One slot holds the selector for every comparison. */
  slot = jc_declare(j, "$switch");
  if (slot < 0) return;
  jc_expr(j, s->e);
  mov_mem_r(&j->e, slot, R_AX);

  for (cs = s->cases; cs; cs = cs->next, i++) {
    labels[i] = new_label(j);
    if (!cs->e) { Ldflt = labels[i]; continue; }
    {
      I64 v;
      if (!jc_const(j, cs->e, &v)) { j->failed = 1; return; }
      mov_r_mem(&j->e, R_AX, slot);
      mov_r_imm64(&j->e, R_CX, v);
      em(&j->e, 0x48); em(&j->e, 0x39); em(&j->e, 0xC8);   /* cmp rax,rcx */
      emit_jcc(j, 0x84, labels[i]);                        /* je  */
    }
  }
  emit_jmp(j, Ldflt >= 0 ? Ldflt : Lend);

  /* Bodies, in order: a frame whose break target is the end and whose
   * continue target is the enclosing loop's (or none). */
  {
    int have_cont = j->nloop > 0;
    int cont = have_cont ? j->cont[j->nloop - 1] : -1;
    j->brk[j->nloop] = Lend;
    j->cont[j->nloop] = cont;
    j->nloop++;
    i = 0;
    for (cs = s->cases; cs; cs = cs->next, i++) {
      bind_label(j, labels[i]);
      jc_stmt(j, cs->body);
      if (j->failed) { j->nloop--; return; }
    }
    j->nloop--;
  }
  bind_label(j, Lend);
}

static int argreg(int i) {
#ifdef _WIN32
  static const int r[] = { R_CX, R_DX, R_R8, R_R9 };
#else
  static const int r[] = { R_DI, R_SI, R_DX, R_CX };
#endif
  return r[i & 3];
}

/* emit: call host/runtime function with (const char *fmt, I64 value) */
static void emit_put(JC *j, void *fn, const char *piece) {
  /* value is in rax from the caller; move it to the second argument register */
#ifdef _WIN32
  em_rex(&j->e, 1, 0, R_DX);
  em(&j->e, 0x89); em(&j->e, 0xC2);          /* mov rdx, rax */
#else
  em_rex(&j->e, 1, 0, R_SI);
  em(&j->e, 0x89); em(&j->e, 0xC6);          /* mov rsi, rax */
#endif
  mov_r_imm64(&j->e, argreg(0), (I64)(U8 *)piece);
  mov_r_imm64(&j->e, R_AX, (I64)fn);
  em(&j->e, 0xFF); em(&j->e, 0xD0);          /* call rax */
}

static void emit_put_lit(JC *j, const char *s) {
  mov_r_imm64(&j->e, argreg(0), (I64)(U8 *)s);
  mov_r_imm64(&j->e, R_AX, (I64)(void *)hc_put_lit);
  em(&j->e, 0xFF); em(&j->e, 0xD0);
}

static void jc_print(JC *j, St *s) {
  Ex *first = s->e, *av;
  const char *p;
  char lit[512];
  int ln = 0;

  if (!first || first->k != E_STR) { j->failed = 1; return; }
  av = first->next;
  p = first->s;

  while (*p) {
    if (p[0] == '%' && p[1] == '%') { lit[ln++] = '%'; p += 2; continue; }

    if (*p == '%') {
      const char *start = p;
      char conv;
      char *piece;

      if (ln) { lit[ln] = 0; emit_put_lit(j, jit_strdup(j->j, lit)); ln = 0; }

      p++;
      while (*p && strchr("-+ #0.123456789", *p)) p++;
      if (!*p) break;
      conv = *p++;

      if (!av) { j->failed = 1; return; }
      if (conv == 'f' || conv == 'g' || conv == 'e' || conv == 'E' || conv == 'G' || conv == 'n') {
        j->failed = 1;          /* floats are not in the integer backend */
        return;
      }
      if (conv == 's' && av->k != E_STR) { j->failed = 1; return; }
      if (!strchr("diuxXcs", conv)) { j->failed = 1; return; }

      jc_expr(j, av);
      av = av->next;
      {
        char spec[32];
        size_t n = (size_t)(p - start) - 1;   /* '%' and flags, without the conversion */
        if (n > 24) { j->failed = 1; return; }
        memcpy(spec, start, n);
        spec[n] = 0;
        if (conv == 's') piece = jit_join2(j->j, spec, "s");
        else if (conv == 'c') piece = jit_join2(j->j, spec, "c");
        else piece = jit_join2(j->j, spec, "lld");
      }
      if (conv == 's') emit_put(j, (void *)hc_put_str, piece);
      else if (conv == 'c') emit_put(j, (void *)hc_put_char, piece);
      else emit_put(j, (void *)hc_put_i64, piece);
      continue;
    }

    lit[ln++] = *p++;
    if (ln >= 480) { lit[ln] = 0; emit_put_lit(j, jit_strdup(j->j, lit)); ln = 0; }
  }
  if (ln) { lit[ln] = 0; emit_put_lit(j, jit_strdup(j->j, lit)); }

  if (av) j->failed = 1;   /* more arguments than conversions */
}

static void jc_epilogue(JC *j) {
  em(&j->e, 0x48); em(&j->e, 0x89); em(&j->e, 0xEC);   /* mov rsp,rbp */
  em(&j->e, 0x5D);                                      /* pop rbp     */
  em(&j->e, 0xC3);                                      /* ret         */
}

static void jc_call(JC *j, Ex *x) {
  Fun *g = HcFindFun(j->j->p, x->l->s);
  int nargs = 0, i, base;
  Ex *a;

  if (!g) { j->failed = 1; return; }
  for (a = x->args; a; a = a->next) nargs++;
  if (nargs > 4) { j->failed = 1; return; }

  base = j->nslots + j->depth;
  j->depth += nargs;
  if (j->depth > j->max_depth) j->max_depth = j->depth;

  i = 0;
  for (a = x->args; a; a = a->next) {
    jc_expr(j, a);
    mov_mem_r(&j->e, base + i, R_AX);
    i++;
  }
  j->depth -= nargs;

  for (i = 0; i < nargs; i++) mov_r_mem(&j->e, argreg(i), base + i);

  {
    int at;
    mov_r_imm64(&j->e, R_AX, 0);       /* patched once every entry address is known */
    at = (int)(j->e.n - 8);
    if (j->j->nfix < MAX_FIX) {
      j->j->fix[j->j->nfix].at = at;
      j->j->fix[j->j->nfix].callee = g;
      j->j->nfix++;
    } else j->failed = 1;
  }
  em(&j->e, 0xFF); em(&j->e, 0xD0);    /* call rax */
}

static void jc_expr(JC *j, Ex *x) {
  if (j->failed || !x) { j->failed = 1; return; }

  switch (x->k) {
    case E_INT:
    case E_CHAR:
      mov_r_imm64(&j->e, R_AX, x->i);
      return;

    case E_STR:
      mov_r_imm64(&j->e, R_AX, (I64)(U8 *)x->s);
      return;

    case E_ID: {
      int slot = jc_find(j, x->s);
      if (slot < 0) { j->failed = 1; return; }
      mov_r_mem(&j->e, R_AX, slot);
      return;
    }

    case E_UN:
      jc_expr(j, x->l);
      if (x->s[0] == '-') { em(&j->e, 0x48); em(&j->e, 0xF7); em(&j->e, 0xD8); return; }
      if (x->s[0] == '~') { em(&j->e, 0x48); em(&j->e, 0xF7); em(&j->e, 0xD0); return; }
      em(&j->e, 0x48); em(&j->e, 0x85); em(&j->e, 0xC0);   /* test rax,rax */
      em(&j->e, 0x0F); em(&j->e, 0x94); em(&j->e, 0xC0);   /* sete al      */
      em(&j->e, 0x48); em(&j->e, 0x0F); em(&j->e, 0xB6); em(&j->e, 0xC0);
      return;

    case E_BIN: {
      int sp;
      if (x->s[0] == '&' && x->s[1] == '&') {
        int Lz = new_label(j), Le = new_label(j);
        jc_expr(j, x->l);
        em(&j->e, 0x48); em(&j->e, 0x85); em(&j->e, 0xC0);
        emit_jcc(j, 0x84, Lz);
        jc_expr(j, x->r);
        em(&j->e, 0x48); em(&j->e, 0x85); em(&j->e, 0xC0);
        emit_jcc(j, 0x84, Lz);
        mov_r_imm64(&j->e, R_AX, 1);
        emit_jmp(j, Le);
        bind_label(j, Lz);
        mov_r_imm64(&j->e, R_AX, 0);
        bind_label(j, Le);
        return;
      }
      if (x->s[0] == '|' && x->s[1] == '|') {
        int Lz = new_label(j), Le = new_label(j);
        jc_expr(j, x->l);
        em(&j->e, 0x48); em(&j->e, 0x85); em(&j->e, 0xC0);
        emit_jcc(j, 0x85, Lz);
        jc_expr(j, x->r);
        em(&j->e, 0x48); em(&j->e, 0x85); em(&j->e, 0xC0);
        emit_jcc(j, 0x85, Lz);
        mov_r_imm64(&j->e, R_AX, 0);
        emit_jmp(j, Le);
        bind_label(j, Lz);
        mov_r_imm64(&j->e, R_AX, 1);
        bind_label(j, Le);
        return;
      }

      sp = j->nslots + j->depth;
      j->depth++;
      if (j->depth > j->max_depth) j->max_depth = j->depth;

      jc_expr(j, x->l);
      mov_mem_r(&j->e, sp, R_AX);
      jc_expr(j, x->r);
      j->depth--;
      mov_r_mem(&j->e, R_CX, sp);       /* rcx = left, rax = right */

      if (!strcmp(x->s, "+")) { em(&j->e, 0x48); em(&j->e, 0x01); em(&j->e, 0xC8); return; }
      if (!strcmp(x->s, "-")) { em(&j->e, 0x48); em(&j->e, 0x29); em(&j->e, 0xC1);
                                em(&j->e, 0x48); em(&j->e, 0x89); em(&j->e, 0xC8); return; }
      if (!strcmp(x->s, "*")) { em(&j->e, 0x48); em(&j->e, 0x0F); em(&j->e, 0xAF); em(&j->e, 0xC1); return; }
      if (!strcmp(x->s, "&")) { em(&j->e, 0x48); em(&j->e, 0x21); em(&j->e, 0xC8); return; }
      if (!strcmp(x->s, "|")) { em(&j->e, 0x48); em(&j->e, 0x09); em(&j->e, 0xC8); return; }
      if (!strcmp(x->s, "^")) { em(&j->e, 0x48); em(&j->e, 0x31); em(&j->e, 0xC8); return; }
      if (!strcmp(x->s, "/") || !strcmp(x->s, "%")) {
        em(&j->e, 0x48); em(&j->e, 0x91);                 /* xchg rax,rcx */
        em(&j->e, 0x48); em(&j->e, 0x99);                 /* cqo          */
        em(&j->e, 0x48); em(&j->e, 0xF7); em(&j->e, 0xF9);/* idiv rcx     */
        if (x->s[0] == '%') { em(&j->e, 0x48); em(&j->e, 0x89); em(&j->e, 0xD0); }
        return;
      }
      if (!strcmp(x->s, "<<") || !strcmp(x->s, ">>")) {
        em(&j->e, 0x48); em(&j->e, 0x91);                 /* xchg rax,rcx */
        em(&j->e, 0x48);
        if (x->s[0] == '<') { em(&j->e, 0xD3); em(&j->e, 0xE0); }
        else                { em(&j->e, 0xD3); em(&j->e, 0xF8); }
        return;
      }
      {
        U8 cc;
        if (!strcmp(x->s, "==")) cc = 0x94;
        else if (!strcmp(x->s, "!=")) cc = 0x95;
        else if (!strcmp(x->s, "<"))  cc = 0x9C;
        else if (!strcmp(x->s, "<=")) cc = 0x9E;
        else if (!strcmp(x->s, ">"))  cc = 0x9F;
        else if (!strcmp(x->s, ">=")) cc = 0x9D;
        else { j->failed = 1; return; }
        em(&j->e, 0x48); em(&j->e, 0x39); em(&j->e, 0xC1);   /* cmp rcx,rax */
        em(&j->e, 0x0F); em(&j->e, cc); em(&j->e, 0xC0);     /* setcc al    */
        em(&j->e, 0x48); em(&j->e, 0x0F); em(&j->e, 0xB6); em(&j->e, 0xC0);
        return;
      }
    }

    case E_ASSIGN: {
      int slot;
      if (x->l->k != E_ID) { j->failed = 1; return; }
      slot = jc_find(j, x->l->s);
      if (slot < 0) { j->failed = 1; return; }

      if (!strcmp(x->s, "=")) {
        jc_expr(j, x->r);
        mov_mem_r(&j->e, slot, R_AX);
        return;
      }
      {
        int sp = j->nslots + j->depth;
        j->depth++;
        if (j->depth > j->max_depth) j->max_depth = j->depth;
        mov_r_mem(&j->e, R_AX, slot);
        mov_mem_r(&j->e, sp, R_AX);
        jc_expr(j, x->r);
        j->depth--;
        mov_r_mem(&j->e, R_CX, sp);
        switch (x->s[0]) {
          case '+': em(&j->e, 0x48); em(&j->e, 0x01); em(&j->e, 0xC8); break;
          case '-': em(&j->e, 0x48); em(&j->e, 0x29); em(&j->e, 0xC1);
                    em(&j->e, 0x48); em(&j->e, 0x89); em(&j->e, 0xC8); break;
          case '*': em(&j->e, 0x48); em(&j->e, 0x0F); em(&j->e, 0xAF); em(&j->e, 0xC1); break;
          case '/': em(&j->e, 0x48); em(&j->e, 0x91); em(&j->e, 0x48); em(&j->e, 0x99);
                    em(&j->e, 0x48); em(&j->e, 0xF7); em(&j->e, 0xF9); break;
          case '%': em(&j->e, 0x48); em(&j->e, 0x91); em(&j->e, 0x48); em(&j->e, 0x99);
                    em(&j->e, 0x48); em(&j->e, 0xF7); em(&j->e, 0xF9);
                    em(&j->e, 0x48); em(&j->e, 0x89); em(&j->e, 0xD0); break;
          default: j->failed = 1; return;
        }
        mov_mem_r(&j->e, slot, R_AX);
      }
      return;
    }

    case E_PREINC: case E_PREDEC: case E_POSTINC: case E_POSTDEC: {
      int slot = jc_find(j, x->l->s);
      int inc = (x->k == E_PREINC || x->k == E_POSTINC) ? 1 : -1;
      if (slot < 0) { j->failed = 1; return; }
      mov_r_mem(&j->e, R_AX, slot);
      if (x->k == E_POSTINC || x->k == E_POSTDEC) {
        mov_r_imm64(&j->e, R_CX, inc);
        /* rax stays as the old value; store the incremented one */
        em(&j->e, 0x48); em(&j->e, 0x8D); em(&j->e, 0x04); em(&j->e, 0x08); /* lea rax,[rax+rcx] */
        mov_mem_r(&j->e, slot, R_AX);
        mov_r_imm64(&j->e, R_CX, inc);
        em(&j->e, 0x48); em(&j->e, 0x29); em(&j->e, 0xC8);  /* sub rax,rcx -> old */
      } else {
        mov_r_imm64(&j->e, R_CX, inc);
        em(&j->e, 0x48); em(&j->e, 0x01); em(&j->e, 0xC8);  /* add rax,rcx */
        mov_mem_r(&j->e, slot, R_AX);
      }
      return;
    }

    case E_CALL:
      jc_call(j, x);
      return;

    default:
      j->failed = 1;
      return;
  }
}

static void jc_stmt(JC *j, St *s) {
  for (; s && !j->failed; s = s->next) {
    switch (s->k) {
      case S_BLOCK:
        jc_stmt(j, s->body);
        break;

      case S_DECL: {
        St *d;
        /* The node is the first declarator; `body` chains the rest. */
        for (d = s; d; d = d->body) {
          int slot;
          /* Only integer scalars live in the JIT's I64 slot model. A pointer,
           * array or class local needs real memory, so the whole function
           * goes to the interpreter instead of being miscompiled. */
          if (!d->type || d->type->k != TY_INT) { j->failed = 1; return; }
          slot = jc_declare(j, d->name);
          if (slot < 0) return;
          if (d->e) { jc_expr(j, d->e); mov_mem_r(&j->e, slot, R_AX); }
          else mov_mem_imm32(&j->e, slot, 0);
        }
        break;
      }

      case S_EXPR:
        jc_expr(j, s->e);
        break;

      case S_PRINT:
        jc_print(j, s);
        break;

      case S_IF: {
        int Lelse = new_label(j), Lend = new_label(j);
        jc_expr(j, s->e);
        em(&j->e, 0x48); em(&j->e, 0x85); em(&j->e, 0xC0);
        emit_jcc(j, 0x84, Lelse);
        jc_stmt(j, s->body);
        if (s->els) {
          emit_jmp(j, Lend);
          bind_label(j, Lelse);
          jc_stmt(j, s->els);
        } else {
          bind_label(j, Lelse);
          bind_label(j, Lend);
          continue;
        }
        bind_label(j, Lend);
        break;
      }

      case S_WHILE: {
        int Ltop = new_label(j), Lend = new_label(j);
        bind_label(j, Ltop);
        jc_expr(j, s->e);
        em(&j->e, 0x48); em(&j->e, 0x85); em(&j->e, 0xC0);
        emit_jcc(j, 0x84, Lend);
        j->brk[j->nloop] = Lend;
        j->cont[j->nloop] = Ltop;
        j->nloop++;
        jc_stmt(j, s->body);
        j->nloop--;
        emit_jmp(j, Ltop);
        bind_label(j, Lend);
        break;
      }

      case S_DO: {
        int Ltop = new_label(j), Lend = new_label(j), Lcont = new_label(j);
        bind_label(j, Ltop);
        j->brk[j->nloop] = Lend;
        j->cont[j->nloop] = Lcont;
        j->nloop++;
        jc_stmt(j, s->body);
        j->nloop--;
        bind_label(j, Lcont);
        jc_expr(j, s->e);
        em(&j->e, 0x48); em(&j->e, 0x85); em(&j->e, 0xC0);
        emit_jcc(j, 0x85, Ltop);
        bind_label(j, Lend);
        break;
      }

      case S_FOR: {
        int Ltop = new_label(j), Lend = new_label(j), Lstep = new_label(j);
        if (s->init) jc_stmt(j, s->init);
        bind_label(j, Ltop);
        if (s->e) {
          jc_expr(j, s->e);
          em(&j->e, 0x48); em(&j->e, 0x85); em(&j->e, 0xC0);
          emit_jcc(j, 0x84, Lend);
        }
        j->brk[j->nloop] = Lend;
        j->cont[j->nloop] = Lstep;
        j->nloop++;
        jc_stmt(j, s->body);
        j->nloop--;
        bind_label(j, Lstep);
        if (s->step) jc_expr(j, s->step->e);
        emit_jmp(j, Ltop);
        bind_label(j, Lend);
        break;
      }

      case S_RETURN:
        if (s->e) jc_expr(j, s->e);
        else { em(&j->e, 0x31); em(&j->e, 0xC0); }   /* xor eax,eax */
        jc_epilogue(j);
        break;

      case S_BREAK:
        if (!j->nloop) { j->failed = 1; return; }
        emit_jmp(j, j->brk[j->nloop - 1]);
        break;

      case S_CONTINUE:
        /* A switch frame carries the enclosing loop's continue target (or -1),
         * so `continue` inside a switch reaches the loop it is nested in. */
        if (!j->nloop || j->cont[j->nloop - 1] < 0) { j->failed = 1; return; }
        emit_jmp(j, j->cont[j->nloop - 1]);
        break;

      case S_SWITCH:
        jc_switch(j, s);
        break;

      case S_CASE:
        j->failed = 1;      /* only reachable through S_SWITCH */
        return;

    }
  }
}

/* Compile one function into the arena. Returns TRUE on success. */
static int jc_compile(HcJit *jit, Fun *f, U8 **entry, I64 *size) {
  JC j;
  I64 start = jit->arena.used;
  int i, fix_before = jit->nfix;

  memset(&j, 0, sizeof(j));
  j.j = jit;
  j.f = f;
  j.e.p = jit->arena.base + jit->arena.used;
  j.e.n = 0;
  j.e.cap = jit->arena.size - jit->arena.used;
  if (j.e.cap < 0) j.e.cap = 0;

  /* This backend models every value as one I64. Floats, pointers, classes and
   * arrays have no representation here, so refuse them and let the
   * interpreter run the function: parity is preserved by not guessing. */
  if (f->ret && f->ret->k != TY_INT && f->ret->k != TY_VOID) return FALSE;
  for (i = 0; i < f->nparams; i++)
    if (!f->param_types || !f->param_types[i] || f->param_types[i]->k != TY_INT)
      return FALSE;
  if (f->nparams > 4) return FALSE;

  em(&j.e, 0x55);                                      /* push rbp    */
  em(&j.e, 0x48); em(&j.e, 0x89); em(&j.e, 0xE5);      /* mov rbp,rsp */
  em(&j.e, 0x48); em(&j.e, 0x81); em(&j.e, 0xEC);      /* sub rsp,imm */
  j.frame_at = (int)j.e.n;
  em32(&j.e, 0);

  /* params occupy slots 0..n-1 and arrive in the host's argument registers;
   * argreg() is the same mapping jc_call uses, so calls and entries agree. */
  for (i = 0; i < f->nparams && i < 4; i++) {
    j.names[i] = f->params[i];
    j.nslots = i + 1;
    mov_mem_r(&j.e, i, argreg(i));
  }

  jc_stmt(&j, f->body ? f->body->body : NULL);

  /* implicit return 0 */
  em(&j.e, 0x31); em(&j.e, 0xC0);
  jc_epilogue(&j);

  if (j.failed || j.e.over) { jit->arena.used = start; jit->nfix = fix_before; return FALSE; }
  if (start + j.e.n > jit->arena.size) {
    jit->arena.used = start;
    jit->nfix = fix_before;
    return FALSE;
  }

  {
    I64 slots = (I64)j.nslots + (I64)j.max_depth + 8;
    I64 frame = 32 + 8 * slots;
    I32 fv;
    frame = (frame + 15) & ~(I64)15;
    if (frame > 0x7FFFFFFF) { jit->arena.used = start; jit->nfix = fix_before; return FALSE; }
    fv = (I32)frame;
    memcpy(j.e.p + j.frame_at, &fv, 4);
  }
  jit->arena.used = start + j.e.n;
  *entry = j.e.p;
  *size = j.e.n;

  /* call targets were recorded relative to this function's start */
  for (i = fix_before; i < jit->nfix; i++) jit->fix[i].at += start;
  return TRUE;
}

/* ------------------------------------------------------------------ */
/* JIT-ability: trial compilation, monotone demotion                   */
/* ------------------------------------------------------------------ */

static void state_init(HcJit *jit) {
  jit->nstate = 0;
}

static int state_of(HcJit *jit, Fun *f) {
  int i;
  for (i = 0; i < jit->nstate; i++)
    if (jit->state[i].f == f) return jit->state[i].state;
  return 1;
}

static void state_set(HcJit *jit, Fun *f, U8 v) {
  int i;
  for (i = 0; i < jit->nstate; i++)
    if (jit->state[i].f == f) { jit->state[i].state = v; return; }
  if (jit->nstate < MAX_STATE) {
    jit->state[jit->nstate].f = f;
    jit->state[jit->nstate].state = v;
    jit->nstate++;
  }
}

/* Trial-compile every function, demoting any function that calls a function
 * already known to be non-JIT-able. */
static void classify(HcJit *jit) {
  Fun *f;
  Bool changed;
  int guard = 0;

  state_init(jit);
  for (f = jit->p->funs; f; f = f->next) state_set(jit, f, 1);

  do {
    changed = FALSE;
    for (f = jit->p->funs; f; f = f->next) {
      I64 save, size;
      U8 *entry;
      if (!state_of(jit, f)) continue;
      jit->nfix = 0;
      save = jit->arena.used;
      if (!jc_compile(jit, f, &entry, &size)) {
        jit->arena.used = save;
        state_set(jit, f, 0);
        changed = TRUE;
        continue;
      }
      jit->arena.used = save;
      /* a successful compile still calls callees; demote on any non-JIT callee */
      {
        int i;
        for (i = 0; i < jit->nfix; i++)
          if (!state_of(jit, jit->fix[i].callee)) { state_set(jit, f, 0); changed = TRUE; break; }
      }
    }
    guard++;
  } while (changed && guard < 16);
}

/* Final emission for every JIT-able function, then patch call targets. */
static void build_code(HcJit *jit) {
  Fun *f;
  int i;

  jit->ncode = 0;
  jit->nfix = 0;
  jit->arena.used = 0;

  for (f = jit->p->funs; f; f = f->next) {
    U8 *entry;
    I64 size;
    Fun *shadow;
    int dup = 0;
    if (!state_of(jit, f)) continue;

    /* A redefinition shadows an older body of the same name (HcFindFun returns
     * the newest), so emitting both would only waste arena. */
    for (shadow = jit->p->funs; shadow && shadow != f; shadow = shadow->next)
      if (!strcmp(shadow->name, f->name)) { dup = 1; break; }
    if (dup) continue;

    if (jc_compile(jit, f, &entry, &size)) {
      if (jit->ncode < MAX_CODE) {
        jit->code[jit->ncode].f = f;
        jit->code[jit->ncode].entry = entry;
        jit->code[jit->ncode].size = size;
        jit->ncode++;
      }
    } else {
      HcError(jit->p, "JIT: '%s' passed classification but failed to emit", f->name);
    }
  }

  for (i = 0; i < jit->nfix; i++) {
    int k;
    int resolved = 0;
    for (k = 0; k < jit->ncode; k++)
      if (jit->code[k].f == jit->fix[i].callee) {
        I64 addr = (I64)jit->code[k].entry;
        memcpy(jit->arena.base + jit->fix[i].at, &addr, 8);
        resolved = 1;
        break;
      }
    /* An unresolved call would become `call 0`. Refuse loudly instead. */
    if (!resolved)
      HcError(jit->p, "JIT: call to '%s' has no entry point",
              jit->fix[i].callee->name);
  }
  JitArenaSeal(&jit->arena);
}

/* ------------------------------------------------------------------ */
/* public API                                                          */
/* ------------------------------------------------------------------ */

HcJit *HcJitNew(HcProgram *p, I64 arena_size) {
  HcJit *jit = (HcJit *)calloc(1, sizeof(HcJit));
  if (!jit) {
    fprintf(stderr, "libholyc: out of memory\n");
    exit(1);
  }
  jit->p = p;
  if (arena_size <= 0) arena_size = 1 << 20;
  if (!JitArenaOpen(&jit->arena, arena_size, NULL))
    HcError(p, "JIT: cannot map executable memory");
  jit->arena_open = TRUE;
  return jit;
}

void HcJitReset(HcJit *jit) {
  int i;
  if (!jit) return;
  for (i = 0; i < jit->nowned; i++) free(jit->owned[i]);
  free(jit->owned);
  jit->owned = NULL;
  jit->nowned = 0;
  jit->capowned = 0;

  jit->nfix = 0;
  jit->ncode = 0;
  jit->nstate = 0;
  jit->compiled = 0;
  if (jit->arena_open) {
    jit->arena.used = 0;
    memset(jit->arena.base, 0, (size_t)jit->arena.size);
  }
}

void HcJitFree(HcJit *jit) {
  if (!jit) return;
  HcJitReset(jit);
  if (jit->arena_open) JitArenaClose(&jit->arena);
  free(jit->owned);
  free(jit);
}

void HcJitCompile(HcJit *jit) {
  if (!jit) return;
  HcJitReset(jit);
  classify(jit);
  build_code(jit);
  jit->compiled = 1;
}

int HcJitCount(HcJit *jit) { return jit ? jit->ncode : 0; }

const char *HcJitNameAt(HcJit *jit, int i) {
  if (!jit || i < 0 || i >= jit->ncode) return NULL;
  return jit->code[i].f->name;
}

I64 HcJitSizeAt(HcJit *jit, int i) {
  if (!jit || i < 0 || i >= jit->ncode) return 0;
  return jit->code[i].size;
}

static HcCode *code_of(HcJit *jit, const char *name) {
  int i;
  if (!jit || !name) return NULL;
  for (i = 0; i < jit->ncode; i++)
    if (!strcmp(jit->code[i].f->name, name)) return &jit->code[i];
  return NULL;
}

int HcJitIsCompiled(HcJit *jit, const char *name) {
  return code_of(jit, name) != NULL;
}

void *HcJitEntryOf(HcJit *jit, const char *name) {
  HcCode *c = code_of(jit, name);
  return c ? (void *)c->entry : NULL;
}

I64 HcJitSizeOf(HcJit *jit, const char *name) {
  HcCode *c = code_of(jit, name);
  return c ? c->size : 0;
}

int HcJitStateOf(HcJit *jit, const char *name) {
  Fun *f;
  if (!jit || !name) return HC_FUN_INTERP;
  f = HcFindFun(jit->p, name);
  if (!f) return HC_FUN_INTERP;
  return state_of(jit, f) ? HC_FUN_JIT : HC_FUN_INTERP;
}

I64 HcJitCall0(HcJit *jit, const char *name) {
  void *fn = HcJitEntryOf(jit, name);
  if (!fn) HcError(jit->p, "jit: '%s' is not JIT-able", name);
  return JitCall0(fn);
}

I64 HcJitCall2(HcJit *jit, const char *name, I64 a, I64 b) {
  void *fn = HcJitEntryOf(jit, name);
  if (!fn) HcError(jit->p, "jit: '%s' is not JIT-able", name);
  return JitCall2(fn, a, b);
}

I64 HcJitCallN(HcJit *jit, const char *name, const I64 *args, int nargs) {
  void *fn = HcJitEntryOf(jit, name);
  I64 a[4];
  int i;
  if (!fn) HcError(jit->p, "jit: '%s' is not JIT-able", name);
  if (nargs < 0) nargs = 0;
  if (nargs > 4) nargs = 4;
  for (i = 0; i < 4; i++) a[i] = (i < nargs) ? args[i] : 0;
  return ((I64 (*)(I64, I64, I64, I64))fn)(a[0], a[1], a[2], a[3]);
}

void HcJitReport(HcJit *jit) {
  int i;
  I64 total = 0;
  if (!jit) return;
  printf("jit:");
  for (i = 0; i < jit->ncode; i++) {
    printf(" %s(%lldB)", jit->code[i].f->name, (long long)jit->code[i].size);
    total += jit->code[i].size;
  }
  if (!jit->ncode) printf(" (none)");
  printf("  total %lldB in %lldB arena\n", (long long)total, (long long)jit->arena.size);
  printf("interp:");
  {
    Fun *f;
    int any = 0;
    for (f = jit->p->funs; f; f = f->next)
      if (!state_of(jit, f)) { printf(" %s", f->name); any = 1; }
    if (!any) printf(" (none)");
  }
  printf("\n");
}

int HcJitDump(HcJit *jit, const char *name) {
  HcCode *c = code_of(jit, name);
  I64 i;
  if (!c) return 1;
  printf("%s: %lld bytes at %p\n", c->f->name, (long long)c->size, (void *)c->entry);
  for (i = 0; i < c->size; i++) {
    if (i % 16 == 0) printf("\n%04llX  ", (unsigned long long)i);
    printf("%02X ", c->entry[i]);
  }
  printf("\n");
  return 0;
}
