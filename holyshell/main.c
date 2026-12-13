/* main.c -- HolyShell: an interactive REPL and script runner on libholyc.
 *
 *   holyshell                    interactive session (prompt only on a TTY)
 *   holyshell <file.HC>          run a script
 *   holyshell --jit <file.HC>    force the JIT (the default)
 *   holyshell --interp <file.HC> force the interpreter
 *
 * The default is hcc's `run`: compile every function, execute Main() from
 * machine code when it compiled, and interpret whatever did not.
 *
 * REPL sessions accumulate: function definitions and globals from earlier
 * lines stay available, so a session builds a program interactively, exactly
 * as a HolyC shell should. After every line that adds a function, the program
 * is recompiled, and calls made by interpreted top-level statements are
 * dispatched to compiled code through libholyc's native-call hook. That is why
 * :mode jit|interp changes what a call to Fib actually does.
 *
 * Input is read line by line with brace-aware continuation, and prompts are
 * written only when stdin is a terminal, so piping a session in works.
 */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

/* isatty/fileno are POSIX, and this file is compiled as strict C99 (no GNU
 * extensions), so ask for the POSIX declarations explicitly on non-Windows. */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hc_front.h"
#include "hc_interp.h"
#include "hc_jit.h"

#ifdef _WIN32
#  include <io.h>
#  define shell_isatty(f) _isatty(_fileno(f))
#else
#  include <unistd.h>
#  define shell_isatty(f) isatty(fileno(f))
#endif

typedef enum { MODE_JIT = 0, MODE_INTERP } ShellMode;

typedef struct Shell {
  HcProgram *p;
  HcInterp  *in;
  HcJit     *jit;
  ShellMode  mode;
  int        interactive;   /* reading a terminal: prompt and greet */
  int        jit_ready;     /* jit reflects the current program */
} Shell;

/* ------------------------------------------------------------------ */
/* line input                                                          */
/* ------------------------------------------------------------------ */

/* Read one line, without its newline. Returns NULL at end of input. */
static char *read_line(FILE *f) {
  size_t cap = 128, n = 0;
  char *buf = (char *)malloc(cap);
  int c;

  if (!buf) return NULL;
  for (;;) {
    c = fgetc(f);
    if (c == EOF) break;
    if (c == '\n') break;
    if (c == '\r') continue;
    if (n + 2 > cap) {
      char *grown = (char *)realloc(buf, cap * 2);
      if (!grown) { free(buf); return NULL; }
      buf = grown;
      cap *= 2;
    }
    buf[n++] = (char)c;
  }
  if (c == EOF && n == 0) { free(buf); return NULL; }
  buf[n] = 0;
  return buf;
}

static char *str_append(char *buf, size_t *len, size_t *cap, const char *s) {
  size_t add = strlen(s);
  if (*len + add + 2 > *cap) {
    size_t want = *cap ? *cap : 256;
    char *grown;
    while (want < *len + add + 2) want *= 2;
    grown = (char *)realloc(buf, want);
    if (!grown) { free(buf); return NULL; }
    buf = grown;
    *cap = want;
  }
  if (*len) buf[(*len)++] = '\n';
  memcpy(buf + *len, s, add + 1);
  *len += add;
  return buf;
}

/* ------------------------------------------------------------------ */
/* dispatch                                                            */
/* ------------------------------------------------------------------ */

static int is_void_return(Fun *f) {
  return HcTypeIsVoid(f->ret);
}

/* Native-call hook: hand a call to compiled code when the mode and the
 * compiled status both allow it. Declining (return 0) means "interpret it". */
static int shell_native(void *ctx, Fun *f, const HcVal *args, int argc, HcVal *out) {
  Shell *sh = (Shell *)ctx;
  I64 iv[4];
  int i;

  if (sh->mode != MODE_JIT || !sh->jit_ready) return 0;
  if (!HcJitIsCompiled(sh->jit, f->name)) return 0;
  if (argc > 4) return 0;

  for (i = 0; i < argc; i++) {
    switch (args[i].k) {
      case V_INT: iv[i] = args[i].i; break;
      case V_FLT: iv[i] = (I64)args[i].f; break;
      case V_STR: iv[i] = (I64)(U8 *)args[i].s; break;
      default: return 0;
    }
  }

  {
    I64 r = HcJitCallN(sh->jit, f->name, iv, argc);
    *out = is_void_return(f) ? HcValVoid() : HcValInt(r);
  }
  return 1;
}

/* Recompile the accumulated program so `:mode jit` and later calls see every
 * definition entered so far. */
static void shell_recompile(Shell *sh) {
  HcJitCompile(sh->jit);
  sh->jit_ready = 1;
}

/* ------------------------------------------------------------------ */
/* REPL                                                                */
/* ------------------------------------------------------------------ */

static void repl_help(void) {
  printf(
    "holyshell -- HolyC interactive shell\n"
    "  enter HolyC statements or function definitions; '{' continues a block\n"
    "  :help, :h            this text\n"
    "  :quit, :q            leave\n"
    "  :mode jit|interp     show or set execution mode (default jit)\n"
    "  :funs                list defined functions and how they run\n"
    "  :reset               forget all definitions and globals\n");
}

static void repl_funs(Shell *sh) {
  Fun *f;
  int any = 0;
  for (f = sh->p->funs; f; f = f->next) {
    Fun *newer;
    int shadowed = 0;
    for (newer = sh->p->funs; newer && newer != f; newer = newer->next)
      if (!strcmp(newer->name, f->name)) { shadowed = 1; break; }
    if (shadowed) continue;
    printf("%-24s %s\n", f->name,
           HcJitIsCompiled(sh->jit, f->name) ? "jit" : "interp");
    any = 1;
  }
  if (!any) printf("(no functions defined)\n");
}

static void repl_reset(Shell *sh) {
  HcJitReset(sh->jit);
  sh->jit_ready = 0;
  HcInterpReset(sh->in);
  HcProgramReset(sh->p);
  if (sh->mode == MODE_JIT) shell_recompile(sh);
}

/* Handle a ":command". Returns 1 normally, 0 to quit. */
static int repl_command(Shell *sh, const char *line) {
  const char *cmd = line + 1;

  if (!strcmp(cmd, "help") || !strcmp(cmd, "h") || !strcmp(cmd, "?")) {
    repl_help();
  } else if (!strcmp(cmd, "quit") || !strcmp(cmd, "q") || !strcmp(cmd, "exit")) {
    return 0;
  } else if (!strncmp(cmd, "mode", 4) && (cmd[4] == 0 || cmd[4] == ' ')) {
    const char *arg = cmd + 4;
    while (*arg == ' ') arg++;
    if (!*arg) {
      printf("mode: %s\n", sh->mode == MODE_JIT ? "jit" : "interp");
    } else if (!strcmp(arg, "jit")) {
      sh->mode = MODE_JIT;
      shell_recompile(sh);
      printf("mode: jit\n");
    } else if (!strcmp(arg, "interp")) {
      sh->mode = MODE_INTERP;
      printf("mode: interp\n");
    } else {
      printf("mode: expected 'jit' or 'interp', got '%s'\n", arg);
    }
  } else if (!strcmp(cmd, "funs")) {
    repl_funs(sh);
  } else if (!strcmp(cmd, "reset")) {
    repl_reset(sh);
    printf("reset\n");
  } else {
    printf("unknown command ':%s' (try :help)\n", cmd);
  }
  return 1;
}

/* Parse and run one complete snippet.
 *
 * Returns FEED_OK on success, FEED_ERROR when the snippet is wrong (the caller
 * drops it), and FEED_MORE when the snippet simply has not ended yet - which is
 * how a function signature on its own line waits for its body. In the last case
 * nothing is kept: the next call re-parses the whole accumulated text. */
typedef enum { FEED_OK = 0, FEED_ERROR = 1, FEED_MORE = 2 } FeedResult;

static FeedResult repl_snippet(Shell *sh, const char *src) {
  HcProgram *p = sh->p;
  Fun *funs_before = p->funs;
  St **tail_before = p->top_tail;
  St *first_top = NULL;
  int at_eof;

  if (HC_TRY(p) == 0) {
    HcLoad(p, src, "<repl>", &first_top);
    HcErrorLeave(p);
  } else {
    at_eof = p->err_at_eof;
    HcErrorLeave(p);
    /* Undo whatever the failed parse appended, so re-parsing the longer text
     * starts from a clean program. */
    p->funs = funs_before;
    p->top_tail = tail_before;
    *tail_before = NULL;
    if (at_eof) return FEED_MORE;
    printf("error: %s\n", p->err_msg);
    return FEED_ERROR;
  }

  if (sh->mode == MODE_JIT) shell_recompile(sh);

  if (first_top) {
    HcInterp *in = sh->in;
    if (HC_TRY(p) == 0) {
      HcInterpEvalTopLevel(in, first_top);
      HcErrorLeave(p);
    } else {
      HcErrorLeave(p);
      HcInterpRecover(in);
      printf("runtime error: %s\n", p->err_msg);
      return FEED_ERROR;
    }
  }
  return FEED_OK;
}

static int repl(Shell *sh) {
  char *buf = NULL;
  size_t len = 0, cap = 0;
  int quit = 0;

  if (sh->interactive) {
    printf("holyshell -- HolyC interactive shell (%s). :help for commands.\n",
           sh->mode == MODE_JIT ? "JIT" : "interp");
  }

  while (!quit) {
    char *line;
    int depth;

    if (sh->interactive) {
      fputs(len ? "... " : "hc> ", stdout);
      fflush(stdout);
    }

    line = read_line(stdin);
    if (!line) break;                                  /* end of input */

    if (!len) {
      const char *t = line;
      while (*t == ' ' || *t == '\t') t++;
      if (*t == ':') {
        if (!repl_command(sh, t)) { free(line); quit = 1; break; }
        free(line);
        continue;
      }
      if (*t == 0) { free(line); continue; }
    }

    buf = str_append(buf, &len, &cap, line);
    free(line);
    if (!buf) break;

    depth = HcBraceDepth(buf);
    if (depth > 0) continue;                           /* block still open */

    {
      const char *t = buf;
      while (*t == ' ' || *t == '\t') t++;
      if (*t == 0) { len = 0; if (buf) buf[0] = 0; continue; }
    }

    if (repl_snippet(sh, buf) == FEED_MORE) continue;   /* wait for the rest */
    len = 0;
    if (buf) buf[0] = 0;
  }

  free(buf);
  return 0;
}

/* ------------------------------------------------------------------ */
/* script mode                                                          */
/* ------------------------------------------------------------------ */

static int run_script(Shell *sh, const char *path, int argc, char **argv) {
  HcProgram *p = sh->p;
  char *src = HcReadFile(p, path);
  Fun *m;

  HcLoad(p, src, path, NULL);
  HcInterpSetArgs(sh->in, argc, argv);

  if (sh->mode == MODE_JIT) shell_recompile(sh);

  m = HcFindFun(p, "Main");
  if (!m) m = HcFindFun(p, "main");

  if (m) {
    /* Globals exist before the entry point runs, in both modes. */
    HcInterpInitGlobals(sh->in, p);
    /* A compiled entry point takes (I64, I64) at most, so Main(argc, argv)
     * is interpreted: argv is a real char ** the emitted code cannot build. */
    if (sh->mode == MODE_JIT && m->nparams == 0 &&
        HcJitIsCompiled(sh->jit, m->name)) {
      HcJitCall0(sh->jit, m->name);
    } else {
      /* Anything else is interpreted, including Main(argc, argv): argv is a
       * real vector that only the host can build. */
      HcInterpRunProgram(sh->in, p);
    }
    return 0;
  }

  if (p->top) {
    HcInterpExecList(sh->in, p->top);
    return 0;
  }

  HcError(p, "nothing to run: no top-level statements and no Main()");
}

/* ------------------------------------------------------------------ */
/* driver                                                              */
/* ------------------------------------------------------------------ */

static void usage(FILE *f) {
  fprintf(f,
    "holyshell -- interactive HolyC REPL and script runner (libholyc)\n"
    "usage: holyshell [--jit|--interp] [file.HC]\n"
    "  with no file, reads a session from stdin (a terminal or a pipe)\n"
    "  --jit      compile functions and run Main from machine code (default)\n"
    "  --interp   run everything in the reference interpreter\n"
    "  -h, --help show this text\n");
}

/* A JIT arena is opened even in interpreter mode: the shell can switch to jit
 * at any time and opening one later would need a re-entry path. Returns 0 on
 * success, 1 after reporting why the arena could not be mapped. */
static int shell_open(Shell *sh) {
  HcProgram *p = sh->p;

  if (HC_TRY(p) == 0) {
    sh->jit = HcJitNew(p, 1 << 20);
    HcErrorLeave(p);
    return 0;
  }
  HcErrorLeave(p);
  fprintf(stderr, "holyshell: %s\n", p->err_msg);
  return 1;
}

/* Run a script or a session. The setjmp region lives here rather than in main
 * so that no local in main is live across a longjmp (which GCC rightly warns
 * about: such locals may be clobbered). */
static int shell_session(Shell *sh, const char *file, int argc, char **argv) {
  HcProgram *p = sh->p;

  if (HC_TRY(p) == 0) {
    int rc;
    if (file) rc = run_script(sh, file, argc, argv);
    else { repl(sh); rc = 0; }
    HcErrorLeave(p);
    return rc;
  }

  HcErrorLeave(p);
  fprintf(stderr, "holyshell: %s\n", p->err_msg);
  HcInterpRecover(sh->in);
  return 1;
}

int main(int argc, char **argv) {
  ShellMode mode = MODE_JIT;
  const char *file = NULL;
  int file_index = -1;
  Shell sh;
  int file_argc = 0;
  char **file_argv = NULL;
  int i, rc;

  for (i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--jit") || !strcmp(argv[i], "-j")) {
      mode = MODE_JIT;
    } else if (!strcmp(argv[i], "--interp") || !strcmp(argv[i], "-i")) {
      mode = MODE_INTERP;
    } else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
      usage(stdout);
      return 0;
    } else if (argv[i][0] == '-' && !file) {
      fprintf(stderr, "holyshell: unknown option '%s'\n", argv[i]);
      usage(stderr);
      return 1;
    } else if (!file) {
      file = argv[i];
      file_index = i;
    }
    /* Anything after the script name is a program argument, not ours. */
  }

  /* The script, then everything after it: argv[0] is the script name, so a
   * program that wants its first user argument reads argv[1]. */
  if (file) {
    file_argc = argc - file_index;
    file_argv = argv + file_index;
  }

  memset(&sh, 0, sizeof(sh));
  sh.mode = mode;
  sh.interactive = shell_isatty(stdin);
  sh.p = HcProgramNew();
  HcProgramSetErrorPrefix(sh.p, "holyshell");
  sh.in = HcInterpNew(sh.p);
  HcInterpSetNativeHook(sh.in, shell_native, &sh);

  rc = shell_open(&sh);
  if (rc == 0) {
    rc = shell_session(&sh, file, file_argc, file_argv);
    HcJitFree(sh.jit);
  }

  HcInterpFree(sh.in);
  HcProgramFree(sh.p);
  return rc;
}
