/* hcc_main.c -- the standalone HolyC compiler CLI, built on libholyc.
 *
 * No TempleOS kernel, no Adam, no DolDoc. The language only.
 *
 * Commands, unchanged from the single-file compiler this replaced:
 *   hcc run <file.HC>               JIT-compile and execute Main()/top level
 *   hcc interp <file.HC>            run the same program in the interpreter
 *   hcc lex <file.HC>               dump the token stream
 *   hcc jitinfo <file.HC>           report what compiled and what did not
 *   hcc jit <file.HC> <fn> <a> <b>  call a compiled I64 fn(I64,I64)
 *   hcc dump <file.HC> <func>       hex-dump a compiled function
 *
 * Exit codes: 0 on success; 1 for a usage error, an unknown command, a lex,
 * parse or runtime diagnostic, or a JIT lookup failure.
 */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hc_front.h"
#include "hc_interp.h"
#include "hc_jit.h"

/* strtoll under a portable name: _strtoi64 is MSVC-only. */
static I64 to_i64(const char *s) { return (I64)strtoll(s, NULL, 10); }

static void usage(void) {
  fprintf(stderr,
    "hcc -- standalone HolyC compiler (JIT)\n"
    "usage: hcc run <file.HC>\n"
    "       hcc interp <file.HC>\n"
    "       hcc lex <file.HC>\n"
    "       hcc jit <file.HC> <func> <a> <b>\n"
    "       hcc jitinfo <file.HC>\n"
    "       hcc dump <file.HC> <func>\n");
}

static int cmd_lex(HcProgram *p) {
  int i, n = HcTokenCount(p);

  for (i = 0; i < n; i++) {
    const Token *t = HcTokenAt(p, i);
    printf("%4d:%-5d %-8s", i, t->line, HcTokenName(t->kind));
    if (t->kind == T_IDENT || t->kind == T_STR) printf(" %s", t->s);
    else if (t->kind == T_INT) printf(" %lld", (long long)t->i);
    else if (t->kind == T_FLT) printf(" %g", t->f);
    printf("\n");
    if (t->kind == T_EOF) break;
  }
  printf("%d tokens\n", i);
  return 0;
}

/* Find Main, then main, as the original driver did. */
static Fun *entry_point(HcProgram *p) {
  Fun *m = HcFindFun(p, "Main");
  if (!m) m = HcFindFun(p, "main");
  return m;
}

int main(int argc, char **argv) {
  HcProgram *p;
  HcInterp *in;
  const char *cmd;
  char *src;

  if (argc < 3) {
    usage();
    return 1;
  }

  cmd = argv[1];
  p = HcProgramNew();
  HcProgramSetErrorPrefix(p, "hcc");

  src = HcReadFile(p, argv[2]);
  HcLex(p, src, argv[2]);

  if (!strcmp(cmd, "lex")) {
    int rc = cmd_lex(p);
    HcProgramFree(p);
    return rc;
  }

  /* Parsing covers every remaining command. */
  HcParse(p, argv[2], NULL);

  in = HcInterpNew(p);

  if (!strcmp(cmd, "interp")) {
    int rc;
    rc = HcInterpRunProgram(in, p);
    HcInterpFree(in);
    HcProgramFree(p);
    return rc;
  }

  {
    HcJit *jit = HcJitNew(p, 1 << 20);

    HcJitCompile(jit);

    if (!strcmp(cmd, "jitinfo")) {
      HcJitReport(jit);
      HcJitFree(jit);
      HcInterpFree(in);
      HcProgramFree(p);
      return 0;
    }

    if (!strcmp(cmd, "dump")) {
      int rc;
      if (argc < 4) HcError(p, "dump needs a function name");
      if (!HcFindFun(p, argv[3]))
        HcError(p, "dump: function '%s' not found", argv[3]);
      if (!HcJitIsCompiled(jit, argv[3]))
        HcError(p, "dump: '%s' is not JIT-able (see jitinfo)", argv[3]);
      rc = HcJitDump(jit, argv[3]);
      HcJitFree(jit);
      HcInterpFree(in);
      HcProgramFree(p);
      return rc;
    }

    if (!strcmp(cmd, "jit")) {
      I64 a = argc > 4 ? to_i64(argv[4]) : 0;
      I64 b = argc > 5 ? to_i64(argv[5]) : 0;
      Fun *f;
      if (argc < 4) HcError(p, "jit needs a function name");
      f = HcFindFun(p, argv[3]);
      if (!f) HcError(p, "jit: function '%s' not found", argv[3]);
      if (!HcJitIsCompiled(jit, f->name))
        HcError(p, "jit: '%s' is not JIT-able (see hcc jitinfo)", f->name);
      if (f->nparams != 2)
        HcError(p, "jit: '%s' takes %d parameters, not 2", f->name, f->nparams);
      printf("jit %s(%lld,%lld) = %lld  [%lldB at %p]\n",
             f->name, (long long)a, (long long)b,
             (long long)HcJitCall2(jit, f->name, a, b),
             (long long)HcJitSizeOf(jit, f->name),
             HcJitEntryOf(jit, f->name));
      HcJitFree(jit);
      HcInterpFree(in);
      HcProgramFree(p);
      return 0;
    }

    if (!strcmp(cmd, "run")) {
      Fun *m = entry_point(p);

      if (m) {
        /* Compiled code runs Main; anything else falls back, as before. */
        if (HcJitIsCompiled(jit, m->name)) {
          HcJitCall0(jit, m->name);
        } else {
          HcInterpCallFun(in, m, NULL, 0);
        }
        HcJitFree(jit);
        HcInterpFree(in);
        HcProgramFree(p);
        return 0;
      }

      if (p->top) {
        HcInterpExecList(in, p->top);
        HcJitFree(jit);
        HcInterpFree(in);
        HcProgramFree(p);
        return 0;
      }

      HcError(p, "nothing to run: no top-level statements and no Main()");
    }

    HcJitFree(jit);
  }

  HcInterpFree(in);
  HcProgramFree(p);
  fprintf(stderr, "hcc: unknown command '%s' (expected run, lex, jit or jitinfo)\n", cmd);
  return 1;
}
