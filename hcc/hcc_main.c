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
    "usage: hcc run <file.HC> [args...]\n"
    "       hcc interp <file.HC> [args...]\n"
    "       hcc lex <file.HC>\n"
    "       hcc jit <file.HC> <func> <a> <b>\n"
    "       hcc jitinfo <file.HC>\n"
    "       hcc dump <file.HC> <func>\n"
    "  arguments after the file go to Main(argc, argv) as argv[1..],\n"
    "  with the file name as argv[0]\n");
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

/* Run the entry point, honouring its arity: Main(), Main(argc) or
 * Main(argc, argv). The interpreter already holds the program's own argument
 * vector (see HcInterpSetArgs), so the arity is all this needs to know. */
static void run_main(HcInterp *in, HcProgram *p, Fun *m) {
  if (m && m->nparams == 0) {
    (void)HcInterpCallFun(in, m, NULL, 0);
    return;
  }
  (void)HcInterpRunProgram(in, p);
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

  /* Everything after the file name belongs to the program, with the file name
   * itself as argv[0] so Main(argc, argv) sees a conventional vector. */
  HcInterpSetArgs(in, argc - 2, argv + 2);

  if (!strcmp(cmd, "interp")) {
    int rc;
    Fun *m = entry_point(p);
    rc = HcInterpRunProgram(in, p);
    (void)m;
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
        /* Top-level globals are defined before anything runs, whichever
         * engine runs the entry point: a compiled Main that touches a global
         * is demoted by the JIT, so the interpreter's copy is the only one. */
        HcInterpInitGlobals(in, p);
        /* Compiled code takes no arguments here: a Main that wants argc/argv
         * is interpreted, because building its argument vector is the host's
         * job. That keeps `run` and `interp` in agreement. */
        if (m->nparams == 0 && HcJitIsCompiled(jit, m->name)) {
          HcJitCall0(jit, m->name);
        } else {
          run_main(in, p, m);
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
