/* hc_interp.c -- the reference interpreter.
 *
 * Semantics are exactly hcc's historical interpreter: integer/float/string
 * values, per-call scopes, HolyC's implicit string Print statement, and the
 * builtin set. Errors go through HcError() so the caller decides whether they
 * abort (one-shot CLI) or are caught (REPL).
 *
 * State split:
 *   HcProgram -- AST, strings, diagnostics (immutable while executing)
 *   HcInterp  -- globals, control state, recursion depth
 * A scope chain is heap-allocated per call and freed on return, so a long
 * script does not accumulate frames.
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

typedef struct HcVar { char *name; HcVal v; } HcVar;

typedef struct HcScope {
  HcVar *v;
  int    n, cap;
  struct HcScope *up;
} HcScope;

typedef enum { C_OK = 0, C_RETURN, C_BREAK, C_CONTINUE } HcCtl;

struct HcInterp {
  HcProgram *p;
  HcScope   *globals;    /* owned, freed on reset */
  HcScope   *sc;         /* current scope chain (points into a call) */
  HcCtl      ctl;
  HcVal      ret;
  int        depth;
  int        max_depth;

  /* optional native-call escape: lets a shell dispatch a callee to compiled
   * code. Returning 0 means "not handled; interpret it". */
  HcNativeCallFn native;
  void          *native_ctx;
};

/* ------------------------------------------------------------------ */
/* values                                                              */
/* ------------------------------------------------------------------ */

HcVal HcValInt(I64 i)    { HcVal v; v.k = V_INT; v.i = i; v.f = (double)i; v.s = NULL; return v; }
HcVal HcValFlt(double f) { HcVal v; v.k = V_FLT; v.f = f; v.i = (I64)f;  v.s = NULL; return v; }
HcVal HcValStr(char *s)  { HcVal v; v.k = V_STR; v.s = s; v.i = 0; v.f = 0; return v; }
HcVal HcValVoid(void)    { HcVal v; v.k = V_VOID; v.i = 0; v.f = 0; v.s = NULL; return v; }

int HcValTruthy(HcVal v) {
  switch (v.k) {
    case V_INT: return v.i != 0;
    case V_FLT: return v.f != 0;
    case V_STR: return v.s != NULL;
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
    default:    return "U0";
  }
}

/* ------------------------------------------------------------------ */
/* scopes                                                              */
/* ------------------------------------------------------------------ */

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
  free(s);
}

static HcVar *scope_find(HcScope *sc, const char *name) {
  for (; sc; sc = sc->up) {
    int i;
    for (i = sc->n - 1; i >= 0; i--)
      if (!strcmp(sc->v[i].name, name)) return &sc->v[i];
  }
  return NULL;
}

static HcVar *scope_declare(HcProgram *p, HcScope *sc, const char *name) {
  if (sc->n == sc->cap) {
    HcVar *grown;
    sc->cap = sc->cap ? sc->cap * 2 : 16;
    grown = (HcVar *)realloc(sc->v, sizeof(HcVar) * (size_t)sc->cap);
    if (!grown) HcError(p, "out of memory");
    sc->v = grown;
  }
  sc->v[sc->n].name = (char *)malloc(strlen(name) + 1);
  if (!sc->v[sc->n].name) HcError(p, "out of memory");
  strcpy(sc->v[sc->n].name, name);
  sc->v[sc->n].v = HcValInt(0);
  return &sc->v[sc->n++];
}

/* ------------------------------------------------------------------ */
/* printing                                                            */
/* ------------------------------------------------------------------ */

void HcPrintVals(const HcVal *v, int n) {
  const char *fmt;
  int ai = 1;

  if (n < 1 || v[0].k != V_STR) { printf("\n"); return; }
  fmt = v[0].s;

  while (*fmt) {
    if (*fmt != '%') { putchar(*fmt++); continue; }
    if (fmt[1] == '%') { putchar('%'); fmt += 2; continue; }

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
        switch (conv) {
          case 'd': case 'i': case 'u': case 'x': case 'X':
            snprintf(full, sizeof(full), "%sll%c", base, conv);
            printf(full, iv);
            ai++;
            break;
          case 'c':
            snprintf(full, sizeof(full), "%s%c", base, conv);
            printf(full, (int)iv);
            ai++;
            break;
          case 'f': case 'g': case 'e': case 'E': case 'G':
            snprintf(full, sizeof(full), "%s%c", base, conv);
            printf(full, dv);
            ai++;
            break;
          case 's':
            snprintf(full, sizeof(full), "%s%c", base, conv);
            printf(full, (ai < n && v[ai].k == V_STR) ? v[ai].s : "");
            ai++;
            break;
          default:
            putchar('%');
            putchar(conv);
            break;
        }
      }
    }
  }
}

/* ------------------------------------------------------------------ */
/* builtins                                                            */
/* ------------------------------------------------------------------ */

void HcValPrintLine(HcVal v) {
  switch (v.k) {
    case V_INT:  printf("%lld\n", (long long)v.i); break;
    case V_FLT:  printf("%g\n", v.f); break;
    case V_STR:  printf("%s\n", v.s ? v.s : ""); break;
    default: break;   /* V_VOID prints nothing */
  }
}

static const char *kBuiltins[] = {
  "Print", "PutChars", "Sin", "Cos", "Tan", "ATan", "Sqrt", "Abs",
  "Floor", "Ceil", "Pow", "StrLen", "ToUpper", "ToI64", "ToF64", NULL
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

  if (!strcmp(name, "Print")) { HcPrintVals(argv, argc); return HcValVoid(); }
  if (!strcmp(name, "PutChars")) {
    if (argc > 0 && argv[0].k == V_STR) fputs(argv[0].s, stdout);
    return HcValVoid();
  }
  if (!strcmp(name, "StrLen")) {
    return HcValInt((argc > 0 && argv[0].k == V_STR) ? (I64)strlen(argv[0].s) : 0);
  }
  if (!strcmp(name, "ToUpper")) {
    char *s = HcStrDup(in->p, (argc > 0 && argv[0].k == V_STR) ? argv[0].s : "");
    int i;
    for (i = 0; s[i]; i++) s[i] = (char)toupper((unsigned char)s[i]);
    return HcValStr(s);
  }
  if (!strcmp(name, "ToI64")) return HcValInt(argc ? HcValToI64(argv[0]) : 0);
  if (!strcmp(name, "ToF64")) return HcValFlt(argc ? HcValToF64(argv[0]) : 0.0);
  if (!strcmp(name, "Abs")) {
    if (argc && argv[0].k == V_FLT) return HcValFlt(fabs(argv[0].f));
    return HcValInt(argc ? (I64)llabs((long long)argv[0].i) : 0);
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

  HcError(in->p, "unknown builtin '%s'", name);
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
}

void HcInterpFree(HcInterp *in) {
  if (!in) return;
  scope_free(in->globals);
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
/* evaluation                                                          */
/* ------------------------------------------------------------------ */

static void exec_list(HcInterp *in, St *s);

HcVal HcInterpCallFun(HcInterp *in, Fun *f, const HcVal *args, int argc) {
  HcScope *local;
  HcScope *saved;
  HcCtl savedctl;
  HcVal res = HcValVoid();
  int i;

  if (!in || !f) return HcValVoid();

  local = scope_new(in->p, in->sc);

  for (i = 0; i < f->nparams; i++) {
    HcVar *v = scope_declare(in->p, local, f->params[i]);
    v->v = (i < argc) ? args[i] : HcValInt(0);
  }

  if (++in->depth > in->max_depth)
    HcError(in->p, "stack depth exceeded (runaway recursion?)");

  saved = in->sc;
  savedctl = in->ctl;
  in->sc = local;
  in->ctl = C_OK;
  if (f->body) exec_list(in, f->body->body);
  if (in->ctl == C_RETURN) res = in->ret;
  in->ctl = savedctl;
  in->sc = saved;

  in->depth--;
  scope_free(local);
  return res;
}

static void call_user_expr(HcInterp *in, Fun *f, Ex *args, HcVal *out) {
  HcVal argv[64];
  int argc = 0;
  Ex *a;

  for (a = args; a && argc < 64; a = a->next) argv[argc++] = HcInterpEvalExpr(in, a);
  if (in->native && in->native(in->native_ctx, f, argv, argc, out)) return;
  *out = HcInterpCallFun(in, f, argv, argc);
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
      return v->v;
    }

    case E_ASSIGN: {
      HcVal rhs = HcInterpEvalExpr(in, e->r);
      HcVar *v;
      if (e->l->k != E_ID)
        HcError(in->p, "line %d: assignment target is not a variable", e->line);
      v = scope_find(in->sc, e->l->s);
      if (!v)
        HcError(in->p, "line %d: assignment to undefined '%s'", e->line,
                e->l->s ? e->l->s : "?");
      if (e->s[0] == '=' && e->s[1] == 0) {
        v->v = rhs;
      } else {
        HcVal old = v->v;
        HcVal tmp;
        tmp.k = (old.k == V_FLT || rhs.k == V_FLT) ? V_FLT : V_INT;
        switch (e->s[0]) {
          case '+': tmp.f = HcValToF64(old) + HcValToF64(rhs); tmp.i = HcValToI64(old) + HcValToI64(rhs); break;
          case '-': tmp.f = HcValToF64(old) - HcValToF64(rhs); tmp.i = HcValToI64(old) - HcValToI64(rhs); break;
          case '*': tmp.f = HcValToF64(old) * HcValToF64(rhs); tmp.i = HcValToI64(old) * HcValToI64(rhs); break;
          case '/':
            if (old.k != V_FLT && rhs.k != V_FLT && rhs.i == 0)
              HcError(in->p, "line %d: division by zero", e->line);
            tmp.f = HcValToF64(old) / HcValToF64(rhs); tmp.i = HcValToI64(old) / HcValToI64(rhs); break;
          default:
            if (HcValToI64(rhs) == 0)
              HcError(in->p, "line %d: modulo by zero", e->line);
            tmp.f = (double)(HcValToI64(old) % HcValToI64(rhs));
            tmp.i = HcValToI64(old) % HcValToI64(rhs);
            break;
        }
        tmp.s = NULL;
        v->v = tmp;
      }
      return v->v;
    }

    case E_PREINC: case E_PREDEC: case E_POSTINC: case E_POSTDEC: {
      HcVar *v;
      HcVal old;
      int inc = (e->k == E_PREINC || e->k == E_POSTINC) ? 1 : -1;
      if (e->l->k != E_ID)
        HcError(in->p, "line %d: ++/-- target is not a variable", e->line);
      v = scope_find(in->sc, e->l->s);
      if (!v)
        HcError(in->p, "line %d: ++/-- on undefined '%s'", e->line,
                e->l->s ? e->l->s : "?");
      old = v->v;
      if (old.k == V_FLT) v->v.f += inc; else v->v.i += inc;
      return (e->k == E_PREINC || e->k == E_PREDEC) ? v->v : old;
    }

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

      {
        HcVal a = HcInterpEvalExpr(in, e->l);
        HcVal b = HcInterpEvalExpr(in, e->r);
        int flt = (a.k == V_FLT || b.k == V_FLT);

        if (!strcmp(e->s, "+")) return flt ? HcValFlt(HcValToF64(a) + HcValToF64(b)) : HcValInt(a.i + b.i);
        if (!strcmp(e->s, "-")) return flt ? HcValFlt(HcValToF64(a) - HcValToF64(b)) : HcValInt(a.i - b.i);
        if (!strcmp(e->s, "*")) return flt ? HcValFlt(HcValToF64(a) * HcValToF64(b)) : HcValInt(a.i * b.i);
        if (!strcmp(e->s, "/")) {
          if (!flt && b.i == 0) HcError(in->p, "line %d: division by zero", e->line);
          return flt ? HcValFlt(HcValToF64(a) / HcValToF64(b)) : HcValInt(a.i / b.i);
        }
        if (!strcmp(e->s, "%")) {
          if (b.i == 0) HcError(in->p, "line %d: modulo by zero", e->line);
          return HcValInt(a.i % b.i);
        }
        if (!strcmp(e->s, "<<"))  return HcValInt(a.i << b.i);
        if (!strcmp(e->s, ">>"))  return HcValInt(a.i >> b.i);
        if (!strcmp(e->s, "&"))   return HcValInt(a.i & b.i);
        if (!strcmp(e->s, "|"))   return HcValInt(a.i | b.i);
        if (!strcmp(e->s, "^"))   return HcValInt(a.i ^ b.i);
        if (!strcmp(e->s, "=="))  return HcValInt(flt ? HcValToF64(a) == HcValToF64(b) : a.i == b.i);
        if (!strcmp(e->s, "!="))  return HcValInt(flt ? HcValToF64(a) != HcValToF64(b) : a.i != b.i);
        if (!strcmp(e->s, "<"))   return HcValInt(flt ? HcValToF64(a) < HcValToF64(b) : a.i < b.i);
        if (!strcmp(e->s, "<="))  return HcValInt(flt ? HcValToF64(a) <= HcValToF64(b) : a.i <= b.i);
        if (!strcmp(e->s, ">"))   return HcValInt(flt ? HcValToF64(a) > HcValToF64(b) : a.i > b.i);
        if (!strcmp(e->s, ">="))  return HcValInt(flt ? HcValToF64(a) >= HcValToF64(b) : a.i >= b.i);
        HcError(in->p, "line %d: unsupported operator '%s'", e->line, e->s);
      }
    }

    case E_CALL: {
      const char *name = e->l->s;
      Fun *f;
      HcVal res = HcValVoid();
      if (HcIsBuiltin(name)) return call_builtin(in, name, e->args);
      f = HcFindFun(in->p, name);
      if (!f) HcError(in->p, "line %d: undefined function '%s'", e->line, name);
      /* A call is an expression: the callee's `return` value is the result,
       * which is what makes "Mix(7,3)=%d\n", Mix(7,3); work. */
      call_user_expr(in, f, e->args, &res);
      return res;
    }

    default:
      HcError(in->p, "line %d: cannot evaluate expression", e->line);
  }
}

/* Function calls as expressions yield the callee's return value (V_VOID for a
 * U0 function with no `return`), matching hcc. */

static void exec(HcInterp *in, St *s) {
  if (!s || in->ctl != C_OK) return;
  switch (s->k) {
    case S_BLOCK:
      exec_list(in, s->body);
      break;

    case S_DECL: {
      St *d;
      for (d = s->body; d; d = d->body) {
        HcVar *v = scope_declare(in->p, in->sc, d->name);
        if (d->e) v->v = HcInterpEvalExpr(in, d->e);
        else if (d->type && !strcmp(d->type, "F64")) v->v = HcValFlt(0.0);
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
        if (in->ctl == C_BREAK) in->ctl = C_OK;
        else if (in->ctl == C_CONTINUE) in->ctl = C_OK;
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

    case S_RETURN:
      in->ret = s->e ? HcInterpEvalExpr(in, s->e) : HcValVoid();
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
  return v->v;
}

int HcInterpRunProgram(HcInterp *in, HcProgram *p) {
  Fun *m;

  if (!in || !p) return 1;

  m = HcFindFun(p, "Main");
  if (!m) m = HcFindFun(p, "main");
  if (m) {
    in->depth = 1;
    (void)HcInterpCallFun(in, m, NULL, 0);
    return 0;
  }
  if (p->top) {
    HcInterpExecList(in, p->top);
    return 0;
  }

  HcError(p, "nothing to run: no top-level statements and no Main()");
}
